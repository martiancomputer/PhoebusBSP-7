/* logging.c -- readable and NDJSON progress output.
 *
 * Modes:
 *   normal : LISTEN line, per-transfer summary lines, errors
 *   quiet  : errors and per-transfer summary lines only
 *   verbose: adds diagnostics (negotiation, retries, drops, ...)
 *   json   : newline-delimited JSON events only; strict fixed schema with
 *            every key present in every line (null when not applicable)
 *
 * Errors always go to stderr in text mode; everything else to stdout.
 * No line is printed per DATA block unless verbose, and per-block lines
 * are rate-limited by the caller (session.c).
 */
#include "tftp.h"

#include <stdio.h>
#include <string.h>

static int cfg_quiet;
static int cfg_verbose;
static int cfg_json;

void tftp_log_configure(int quiet, int verbose, int json)
{
    cfg_quiet = quiet;
    cfg_verbose = verbose;
    cfg_json = json;
}

static void vprint(FILE *out, const char *fmt, va_list ap)
{
    (void)vfprintf(out, fmt, ap);
    (void)fputc('\n', out);
    (void)fflush(out);
}

void tftp_log_error(const char *fmt, ...)
{
    va_list ap;
    if (cfg_json) {
        char msg[512];
        va_start(ap, fmt);
        (void)vsnprintf(msg, sizeof(msg), fmt, ap);
        va_end(ap);
        tftp_log_json("error", NULL, NULL, NULL, msg, 0, 0, 0, 0, 0, 0, 0,
                      0.0);
        return;
    }
    va_start(ap, fmt);
    vprint(stderr, fmt, ap);
    va_end(ap);
}

void tftp_log_info(const char *fmt, ...)
{
    va_list ap;
    if (cfg_json || cfg_quiet) {
        return;
    }
    va_start(ap, fmt);
    vprint(stdout, fmt, ap);
    va_end(ap);
}

void tftp_log_verbose(const char *fmt, ...)
{
    va_list ap;
    if (cfg_json || !cfg_verbose) {
        return;
    }
    va_start(ap, fmt);
    vprint(stdout, fmt, ap);
    va_end(ap);
}

void tftp_log_summary(const char *fmt, ...)
{
    va_list ap;
    if (cfg_json) {
        return; /* summaries are emitted as JSON events */
    }
    va_start(ap, fmt);
    vprint(stdout, fmt, ap);
    va_end(ap);
}

/* ---- NDJSON ---- */

static void json_escape(const char *s, char *out, size_t cap)
{
    size_t o = 0;
    size_t i;
    size_t n = strlen(s);
    for (i = 0; i < n && o + 7u < cap; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case (unsigned char)'"':
            out[o++] = '\\';
            out[o++] = '"';
            break;
        case (unsigned char)'\\':
            out[o++] = '\\';
            out[o++] = '\\';
            break;
        case (unsigned char)'\n':
            out[o++] = '\\';
            out[o++] = 'n';
            break;
        case (unsigned char)'\r':
            out[o++] = '\\';
            out[o++] = 'r';
            break;
        case (unsigned char)'\t':
            out[o++] = '\\';
            out[o++] = 't';
            break;
        default:
            if (c < 0x20u) {
                (void)snprintf(out + o, 8u, "\\u%04x", (unsigned)c);
                o += 6u;
            } else {
                out[o++] = (char)c;
            }
            break;
        }
    }
    out[o] = '\0';
}

/* Append helper that clamps the write position so out-of-range indexing
 * is impossible even with long user-controlled strings. */
static void jappend(char *buf, size_t cap, size_t *pos, const char *fmt, ...)
{
    va_list ap;
    int n;
    size_t room;
    if (*pos >= cap) {
        return; /* buffer exhausted; keep clamped */
    }
    room = cap - *pos;
    va_start(ap, fmt);
    n = vsnprintf(buf + *pos, room, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if ((size_t)n >= room) {
        *pos = cap - 1u; /* truncated */
    } else {
        *pos += (size_t)n;
    }
}

void tftp_log_json(const char *event, const char *client, const char *file,
                   const char *direction, const char *detail, int has_size,
                   uint64_t size, int has_retries, uint64_t retries,
                   int has_duration_ms, uint64_t duration_ms, int has_bps,
                   double bps)
{
    char timebuf[40];
    char e_client[512];
    char e_file[1024];
    char e_detail[512];
    char ev[64];
    char buf[2600];
    size_t pos = 0;

    if (!cfg_json) {
        return;
    }
    platform_format_iso8601(platform_wall_ms(), timebuf, sizeof(timebuf));
    json_escape(event, ev, sizeof(ev));

    jappend(buf, sizeof(buf), &pos,
            "{\"time\":\"%s\",\"event\":\"%s\",\"client\":", timebuf, ev);
    if (client != NULL) {
        json_escape(client, e_client, sizeof(e_client));
        jappend(buf, sizeof(buf), &pos, "\"%s\"", e_client);
    } else {
        jappend(buf, sizeof(buf), &pos, "null");
    }
    jappend(buf, sizeof(buf), &pos, ",\"file\":");
    if (file != NULL) {
        json_escape(file, e_file, sizeof(e_file));
        jappend(buf, sizeof(buf), &pos, "\"%s\"", e_file);
    } else {
        jappend(buf, sizeof(buf), &pos, "null");
    }
    jappend(buf, sizeof(buf), &pos, ",\"direction\":");
    if (direction != NULL) {
        jappend(buf, sizeof(buf), &pos, "\"%s\"", direction);
    } else {
        jappend(buf, sizeof(buf), &pos, "null");
    }
    jappend(buf, sizeof(buf), &pos, ",\"detail\":");
    if (detail != NULL) {
        json_escape(detail, e_detail, sizeof(e_detail));
        jappend(buf, sizeof(buf), &pos, "\"%s\"", e_detail);
    } else {
        jappend(buf, sizeof(buf), &pos, "null");
    }
    jappend(buf, sizeof(buf), &pos, ",\"size\":");
    if (has_size) {
        jappend(buf, sizeof(buf), &pos, "%llu", (unsigned long long)size);
    } else {
        jappend(buf, sizeof(buf), &pos, "null");
    }
    jappend(buf, sizeof(buf), &pos, ",\"retries\":");
    if (has_retries) {
        jappend(buf, sizeof(buf), &pos, "%llu", (unsigned long long)retries);
    } else {
        jappend(buf, sizeof(buf), &pos, "null");
    }
    jappend(buf, sizeof(buf), &pos, ",\"duration_ms\":");
    if (has_duration_ms) {
        jappend(buf, sizeof(buf), &pos, "%llu",
                (unsigned long long)duration_ms);
    } else {
        jappend(buf, sizeof(buf), &pos, "null");
    }
    jappend(buf, sizeof(buf), &pos, ",\"throughput_bps\":");
    if (has_bps) {
        jappend(buf, sizeof(buf), &pos, "%.2f", bps);
    } else {
        jappend(buf, sizeof(buf), &pos, "null");
    }
    jappend(buf, sizeof(buf), &pos, "}\n");
    (void)fputs(buf, stdout);
    (void)fflush(stdout);
}

void tftp_format_client(const struct sockaddr_storage *addr, char *buf,
                        size_t cap)
{
    char ip[TFTP_PATH_MAX];
    (void)platform_addr_str(addr, ip, sizeof(ip));
    if (addr->ss_family == AF_INET6) {
        (void)snprintf(buf, cap, "[%s]:%u", ip,
                       (unsigned)platform_addr_port(addr));
    } else {
        (void)snprintf(buf, cap, "%s:%u", ip,
                       (unsigned)platform_addr_port(addr));
    }
}
