/* main.c -- command line, lifecycle, and signal handling.
 *
 * Every invalid or contradictory argument exits nonzero before binding.
 * The server binds exactly the requested address and port; it never picks
 * a different port silently. Nothing here touches host networking,
 * firewalls, or firmware.
 */
#include "tftp.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

#if defined(_WIN32)
static BOOL WINAPI on_console_event(DWORD ev)
{
    (void)ev;
    g_stop = 1;
    return TRUE;
}
#endif

static void usage(FILE *out)
{
    (void)fprintf(out,
"tftp-server 1.0.0 -- portable TFTP server (RFC 1350, 2347, 2348, 2349, "
"7440)\n"
"\n"
"Usage:\n"
"  tftp-server --root DIR [options]\n"
"\n"
"Options:\n"
"  --root DIR            serving root for downloads (required; must exist)\n"
"  --write-root DIR      upload root (mandatory when --allow-write is set)\n"
"  --bind ADDR           address to bind (default 127.0.0.1; an explicit\n"
"                        wildcard such as 0.0.0.0 or :: is allowed)\n"
"  --port N              UDP listening port (default 69; privileged on\n"
"                        some operating systems)\n"
"  --max-blksize N       negotiation ceiling, default 1468 (IPv4) or 1452\n"
"                        (IPv6); never exceeds the client's request\n"
"  --max-window N        windowsize ceiling (default 32; never exceeds the\n"
"                        client's request)\n"
"  --timeout N           retransmission timer in seconds when the client\n"
"                        did not negotiate one (default 3)\n"
"  --retries N           retransmissions per stalled window/phase\n"
"                        (default 6)\n"
"  --max-clients N       concurrent transfer cap (default 16)\n"
"  --max-file-size N     read/upload size cap (default 4G; accepts suffixes\n"
"                        K, M, G)\n"
"  --allow-client CIDR   repeatable source-network allowlist (default:\n"
"                        unrestricted)\n"
"  --allow-write         enable WRQ uploads (the server is read-only\n"
"                        without it)\n"
"  --pacing-us N         optional inter-packet pacing inside windows\n"
"                        (default 0 = disabled)\n"
"  --quiet               errors and session summaries only\n"
"  --verbose             negotiation, retries, and diagnostics\n"
"  --json-log            newline-delimited JSON events (fixed schema)\n"
"  --help                show this text\n"
"  --version             print the version\n"
"\n"
"Examples:\n"
"  tftp-server --root ./images --bind 192.168.7.2 --port 69\n"
"  tftp-server --root ./images --bind 0.0.0.0 --port 1069\n"
"  tftp-server --root ./images --bind :: --port 69\n"
"  tftp-server --root ./images --bind 192.168.7.2 --max-window 32 \\\n"
"      --max-blksize 1468\n"
"  tftp-server --root ./images --allow-write --write-root ./dumps \\\n"
"      --allow-client 192.168.7.0/24\n");
}

static int parse_size_suffix(const char *s, uint64_t *out)
{
    char *end = NULL;
    unsigned long long v;
    uint64_t mult = 1u;
    size_t n;

    if (s == NULL || s[0] == '\0') {
        return -1;
    }
    v = strtoull(s, &end, 10);
    if (end == s) {
        return -1; /* no digits */
    }
    while (*end == ' ' || *end == '\t') {
        end++;
    }
    n = strlen(end);
    if (n == 0u) {
        *out = (uint64_t)v;
        return 0;
    }
    /* case-insensitive suffix: K, KIB, KB, M, MIB, MB, G, GIB, GB */
    {
        char l[4];
        size_t i;
        if (n > 3u) {
            return -1;
        }
        for (i = 0; i < n; i++) {
            char c = end[i];
            l[i] = (char)((c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c);
        }
        l[n] = '\0';
        if (l[0] == 'k') {
            mult = 1024u;
        } else if (l[0] == 'm') {
            mult = 1024u * 1024u;
        } else if (l[0] == 'g') {
            mult = 1024u * 1024u * 1024u;
        } else {
            return -1;
        }
        if (n == 2u && !(l[1] == 'b')) {
            return -1;
        }
        if (n == 3u && !(l[1] == 'i' && l[2] == 'b')) {
            return -1;
        }
    }
    if (v > UINT64_MAX / mult) {
        return -1; /* overflow */
    }
    *out = (uint64_t)v * mult;
    return 0;
}

static int parse_u32(const char *s, uint32_t *out, uint32_t lo, uint32_t hi)
{
    char *end = NULL;
    unsigned long long v;
    if (s == NULL || s[0] == '\0') {
        return -1;
    }
    v = strtoull(s, &end, 10);
    if (end == s || *end != '\0') {
        return -1;
    }
    if (v < (unsigned long long)lo || v > (unsigned long long)hi) {
        return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

static int parse_u16(const char *s, uint16_t *out)
{
    uint32_t v;
    if (parse_u32(s, &v, 0u, 65535u) != 0) {
        return -1;
    }
    *out = (uint16_t)v;
    return 0;
}

static const char *next_value(int argc, char **argv, int *i,
                              const char *flag)
{
    if (*i + 1 >= argc) {
        (void)fprintf(stderr, "tftp-server: %s requires a value\n", flag);
        return NULL;
    }
    (*i)++;
    return argv[*i];
}

/* "--opt value" and "--opt=value" both work. */
static const char *flag_value(int argc, char **argv, int *i,
                              const char *inline_value)
{
    if (inline_value != NULL) {
        return inline_value;
    }
    return next_value(argc, argv, i, argv[*i]);
}

static int parse_acl(const char *text, tftp_acl_t *out)
{
    char buf[160];
    char *slash;
    const char *addrpart;
    const char *prefixpart = NULL;
    uint32_t prefix = 0;

    if (strlen(text) >= sizeof(buf)) {
        return -1;
    }
    strcpy(buf, text);
    slash = strchr(buf, '/');
    if (slash != NULL) {
        *slash = '\0';
        prefixpart = slash + 1;
    }
    addrpart = buf;
    if (platform_parse_ip(addrpart, &out->net) != 0) {
        return -1;
    }
    platform_addr_normalize(&out->net);
    out->family = out->net.ss_family;
    if (prefixpart == NULL) {
        out->prefix = (out->family == AF_INET6) ? 128 : 32;
        return 0;
    }
    if (parse_u32(prefixpart, &prefix, 0u,
                  (uint32_t)((out->family == AF_INET6) ? 128u : 32u)) != 0) {
        return -1;
    }
    out->prefix = (int)prefix;
    return 0;
}

int main(int argc, char **argv)
{
    tftp_server_config_t cfg;
    tftp_acl_t acl_entries[TFTP_MAX_ACL];
    size_t acl_count = 0;
    const char *root = NULL;
    const char *write_root = NULL;
    const char *bind = NULL;
    const char *port_s = NULL;
    const char *maxblk_s = NULL;
    const char *maxwin_s = NULL;
    const char *timeout_s = NULL;
    const char *retries_s = NULL;
    const char *maxcli_s = NULL;
    const char *maxsize_s = NULL;
    const char *pacing_s = NULL;
    int allow_write = 0;
    int quiet = 0;
    int verbose = 0;
    int json = 0;
    int i;
    int help = 0;
    int version = 0;
    tftp_server_t *srv;
    char err[512];
    struct sockaddr_storage bind_probe;

    memset(&cfg, 0, sizeof(cfg));
    memset(&bind_probe, 0, sizeof(bind_probe));

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *inline_val = NULL;
        const char *eq = strchr(a, '=');
        char name[64];
        size_t nlen;

        if (a[0] != '-' || a[1] != '-') {
            (void)fprintf(stderr, "tftp-server: unexpected argument '%s'\n",
                          a);
            return 2;
        }
        /* split "--name=value" */
        nlen = strlen(a);
        if (eq != NULL) {
            size_t namelen = (size_t)(eq - a);
            if (namelen == 0u || namelen >= sizeof(name)) {
                (void)fprintf(stderr, "tftp-server: invalid option '%s'\n",
                              a);
                return 2;
            }
            memcpy(name, a, namelen);
            name[namelen] = '\0';
            inline_val = eq + 1;
        } else {
            if (nlen >= sizeof(name)) {
                (void)fprintf(stderr, "tftp-server: invalid option '%s'\n",
                              a);
                return 2;
            }
            strcpy(name, a);
        }

#define ARG_IS(x) (strcmp(name, (x)) == 0)
        if (ARG_IS("--help") || ARG_IS("-h")) {
            help = 1;
            continue;
        }
        if (ARG_IS("--version")) {
            version = 1;
            continue;
        }
        if (ARG_IS("--root")) {
            root = flag_value(argc, argv, &i, inline_val);
            if (root == NULL) {
                return 2;
            }
            continue;
        }
        if (ARG_IS("--write-root")) {
            write_root = flag_value(argc, argv, &i, inline_val);
            if (write_root == NULL) {
                return 2;
            }
            continue;
        }
        if (ARG_IS("--bind")) {
            bind = flag_value(argc, argv, &i, inline_val);
            if (bind == NULL) {
                return 2;
            }
            continue;
        }
        if (ARG_IS("--port")) {
            port_s = flag_value(argc, argv, &i, inline_val);
            if (port_s == NULL) {
                return 2;
            }
            continue;
        }
        if (ARG_IS("--max-blksize")) {
            maxblk_s = flag_value(argc, argv, &i, inline_val);
            if (maxblk_s == NULL) {
                return 2;
            }
            continue;
        }
        if (ARG_IS("--max-window")) {
            maxwin_s = flag_value(argc, argv, &i, inline_val);
            if (maxwin_s == NULL) {
                return 2;
            }
            continue;
        }
        if (ARG_IS("--timeout")) {
            timeout_s = flag_value(argc, argv, &i, inline_val);
            if (timeout_s == NULL) {
                return 2;
            }
            continue;
        }
        if (ARG_IS("--retries")) {
            retries_s = flag_value(argc, argv, &i, inline_val);
            if (retries_s == NULL) {
                return 2;
            }
            continue;
        }
        if (ARG_IS("--max-clients")) {
            maxcli_s = flag_value(argc, argv, &i, inline_val);
            if (maxcli_s == NULL) {
                return 2;
            }
            continue;
        }
        if (ARG_IS("--max-file-size")) {
            maxsize_s = flag_value(argc, argv, &i, inline_val);
            if (maxsize_s == NULL) {
                return 2;
            }
            continue;
        }
        if (ARG_IS("--pacing-us")) {
            pacing_s = flag_value(argc, argv, &i, inline_val);
            if (pacing_s == NULL) {
                return 2;
            }
            continue;
        }
        if (ARG_IS("--allow-client")) {
            const char *v = flag_value(argc, argv, &i, inline_val);
            if (v == NULL) {
                return 2;
            }
            if (acl_count >= TFTP_MAX_ACL) {
                (void)fprintf(stderr,
                              "tftp-server: too many --allow-client entries "
                              "(max %u)\n",
                              (unsigned)TFTP_MAX_ACL);
                return 2;
            }
            if (parse_acl(v, &acl_entries[acl_count]) != 0) {
                (void)fprintf(stderr,
                              "tftp-server: invalid CIDR '%s'\n", v);
                return 2;
            }
            acl_count++;
            continue;
        }
        if (ARG_IS("--allow-write")) {
            allow_write = 1;
            continue;
        }
        if (ARG_IS("--quiet") || ARG_IS("-q")) {
            quiet = 1;
            continue;
        }
        if (ARG_IS("--verbose") || ARG_IS("-v")) {
            verbose = 1;
            continue;
        }
        if (ARG_IS("--json-log")) {
            json = 1;
            continue;
        }
        (void)fprintf(stderr, "tftp-server: unknown option '%s'\n", name);
        return 2;
    }
#undef ARG_IS

    if (help) {
        usage(stdout);
        return 0;
    }
    if (version) {
        (void)printf("%s\n", TFTP_VERSION_STRING);
        return 0;
    }
    if (root == NULL) {
        (void)fprintf(stderr,
                      "tftp-server: --root DIR is required "
                      "(see --help)\n");
        return 2;
    }
    if (allow_write && write_root == NULL) {
        (void)fprintf(stderr,
                      "tftp-server: --write-root DIR is required when "
                      "--allow-write is given\n");
        return 2;
    }
    if (quiet && verbose) {
        (void)fprintf(stderr,
                      "tftp-server: --quiet and --verbose are mutually "
                      "exclusive\n");
        return 2;
    }

    /* defaults, with the IPv6-safe blocksize ceiling chosen by family */
    {
        const char *effective_bind = (bind != NULL) ? bind : "127.0.0.1";
        uint32_t default_maxblk = 1468u;
        if (platform_parse_ip(effective_bind, &bind_probe) != 0) {
            (void)fprintf(stderr,
                          "tftp-server: invalid bind address '%s'\n",
                          effective_bind);
            return 2;
        }
        if (bind_probe.ss_family == AF_INET6) {
            default_maxblk = 1452u;
        }
        (void)snprintf(cfg.bind, sizeof(cfg.bind), "%s", effective_bind);
        cfg.max_blksize = default_maxblk;
    }
    cfg.port = 69u;
    cfg.max_window = 32u;
    cfg.timeout = 3u;
    cfg.retries = 6u;
    cfg.max_clients = 16u;
    cfg.max_file_size = UINT64_C(4) * 1024u * 1024u * 1024u;
    cfg.pacing_us = 0u;

    if (port_s != NULL && parse_u16(port_s, &cfg.port) != 0) {
        (void)fprintf(stderr, "tftp-server: invalid --port '%s'\n", port_s);
        return 2;
    }
    if (cfg.port == 0u) {
        (void)fprintf(stderr, "tftp-server: --port must be 1..65535\n");
        return 2;
    }
    if (maxblk_s != NULL &&
        parse_u32(maxblk_s, &cfg.max_blksize, TFTP_MIN_BLKSIZE,
                  TFTP_MAX_BLKSIZE_WIRE) != 0) {
        (void)fprintf(stderr,
                      "tftp-server: --max-blksize must be %u..%u\n",
                      (unsigned)TFTP_MIN_BLKSIZE,
                      (unsigned)TFTP_MAX_BLKSIZE_WIRE);
        return 2;
    }
    if (maxwin_s != NULL) {
        uint32_t v;
        if (parse_u32(maxwin_s, &v, 1u, TFTP_WINDOW_HARD_MAX) != 0) {
            (void)fprintf(stderr,
                          "tftp-server: --max-window must be 1..%u\n",
                          (unsigned)TFTP_WINDOW_HARD_MAX);
            return 2;
        }
        cfg.max_window = v;
    }
    if (timeout_s != NULL &&
        parse_u32(timeout_s, &cfg.timeout, TFTP_MIN_TIMEOUT,
                  TFTP_MAX_TIMEOUT) != 0) {
        (void)fprintf(stderr,
                      "tftp-server: --timeout must be %u..%u seconds\n",
                      (unsigned)TFTP_MIN_TIMEOUT, (unsigned)TFTP_MAX_TIMEOUT);
        return 2;
    }
    if (retries_s != NULL &&
        parse_u32(retries_s, &cfg.retries, 0u, 255u) != 0) {
        (void)fprintf(stderr, "tftp-server: --retries must be 0..255\n");
        return 2;
    }
    if (maxcli_s != NULL) {
        uint32_t v;
        if (parse_u32(maxcli_s, &v, 1u, TFTP_MAX_SESSIONS_ABS) != 0) {
            (void)fprintf(stderr,
                          "tftp-server: --max-clients must be 1..%u\n",
                          (unsigned)TFTP_MAX_SESSIONS_ABS);
            return 2;
        }
        cfg.max_clients = v;
    }
    if (maxsize_s != NULL) {
        uint64_t v;
        if (parse_size_suffix(maxsize_s, &v) != 0) {
            (void)fprintf(stderr,
                          "tftp-server: invalid --max-file-size '%s'\n",
                          maxsize_s);
            return 2;
        }
        if (v == 0u) {
            (void)fprintf(stderr,
                          "tftp-server: --max-file-size must be at least 1\n");
            return 2;
        }
        cfg.max_file_size = v;
    }
    if (pacing_s != NULL &&
        parse_u32(pacing_s, &cfg.pacing_us, 0u, 1000000u) != 0) {
        (void)fprintf(stderr, "tftp-server: --pacing-us must be 0..1000000\n");
        return 2;
    }

    (void)snprintf(cfg.root, sizeof(cfg.root), "%s", root);
    if (write_root != NULL) {
        (void)snprintf(cfg.write_root, sizeof(cfg.write_root), "%s",
                       write_root);
    }
    cfg.allow_write = allow_write;
    cfg.quiet = quiet;
    cfg.verbose = verbose;
    cfg.json = json;
    cfg.acl_count = acl_count;
    cfg.acl = (acl_count > 0u) ? acl_entries : NULL;

    if (platform_init() != 0) {
        (void)fprintf(stderr, "tftp-server: cannot initialize networking\n");
        return 1;
    }
    tftp_log_configure(quiet, verbose, json);

    srv = tftp_server_new(&cfg, err, sizeof(err));
    if (srv == NULL) {
        (void)fprintf(stderr, "tftp-server: %s\n", err);
        platform_cleanup();
        return 2;
    }
    if (tftp_server_bind(srv, err, sizeof(err)) != 0) {
        (void)fprintf(stderr, "tftp-server: %s\n", err);
        tftp_server_free(srv);
        platform_cleanup();
        return 1;
    }
    if (acl_count == 0u && !quiet && !json) {
        if (strcmp(cfg.bind, "0.0.0.0") == 0 ||
            strcmp(cfg.bind, "::") == 0) {
            (void)fprintf(stderr,
                          "tftp-server: warning: bound to a wildcard "
                          "address without --allow-client; TFTP has no "
                          "authentication, bind to a lab/LAN address or "
                          "restrict clients\n");
        }
    }

#if defined(_WIN32)
    (void)signal(SIGINT, on_signal);
    (void)signal(SIGTERM, on_signal);
    (void)SetConsoleCtrlHandler(on_console_event, TRUE);
#else
    {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_signal;
        (void)sigaction(SIGINT, &sa, NULL);
        (void)sigaction(SIGTERM, &sa, NULL);
        (void)signal(SIGPIPE, SIG_IGN);
    }
#endif

    if (tftp_server_run(srv, (const volatile int *)&g_stop) != 0) {
        (void)fprintf(stderr, "tftp-server: server loop failed\n");
        tftp_server_free(srv);
        platform_cleanup();
        return 1;
    }
    if (!quiet && !json) {
        /* shutdown summary; per-transfer lines were already printed */
        (void)fflush(stdout);
    }
    tftp_server_free(srv);
    platform_cleanup();
    return 0;
}
