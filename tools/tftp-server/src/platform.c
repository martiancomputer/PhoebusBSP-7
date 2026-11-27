/* platform.c -- POSIX and Win32 implementations of the platform.h contract.
 *
 * Both backends must expose identical behavior: the same return-value
 * conventions, the same address handling, the same clock semantics.
 * Platform-specific code lives only here.
 */
/* struct in6_pktinfo (IPV6_RECVPKTINFO) is GNU-gated on glibc; this file is the
 * designated platform-isolation unit, so it may lift the gate for that one API.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif
#include "platform.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <iphlpapi.h> /* if_nametoindex */
#else
#include <fcntl.h>
#include <net/if.h>
#include <poll.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#endif

/* ------------------------------------------------------------------ */
/* shared small helpers                                               */
/* ------------------------------------------------------------------ */

static uint32_t g_rand_state = 2463534242u;

static void rand_seed(void)
{
    uint32_t pid = platform_getpid();
    uint32_t wall = (uint32_t)(platform_wall_ms() & 0xFFFFFFFFu);
    uint32_t mono = (uint32_t)(platform_now_ms() & 0xFFFFFFFFu);
    g_rand_state = wall ^ (mono * 2654435761u) ^ (pid * 40503u) ^ 0x9E3779B9u;
    if (g_rand_state == 0u) {
        g_rand_state = 1u;
    }
}

uint32_t platform_rand32(void)
{
    /* LCG; uniqueness and non-correlation are all that matters here. */
    g_rand_state = g_rand_state * 1664525u + 1013904223u;
    return g_rand_state;
}

#if defined(_WIN32)
/* ================================================================== */
/* Win32 backend                                                      */
/* ================================================================== */

int platform_init(void)
{
    WSADATA wsa;
    rand_seed();
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        return -1;
    }
    return 0;
}

void platform_cleanup(void)
{
    WSACleanup();
}

uint32_t platform_getpid(void)
{
    return (uint32_t)GetCurrentProcessId();
}

uint64_t platform_now_ms(void)
{
    static LARGE_INTEGER freq;
    static int have_freq;
    LARGE_INTEGER c;
    if (!have_freq) {
        if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0) {
            freq.QuadPart = 10000000i64; /* sane fallback */
        }
        have_freq = 1;
    }
    if (!QueryPerformanceCounter(&c)) {
        return 0u;
    }
    {
        uint64_t whole = (uint64_t)(c.QuadPart / freq.QuadPart);
        uint64_t rem = (uint64_t)(c.QuadPart % freq.QuadPart);
        return whole * 1000u + (rem * 1000u) / (uint64_t)freq.QuadPart;
    }
}

uint64_t platform_wall_ms(void)
{
    FILETIME ft;
    ULARGE_INTEGER u;
    GetSystemTimeAsFileTime(&ft);
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    if (u.QuadPart < 116444736000000000ULL) {
        return 0u;
    }
    return (u.QuadPart - 116444736000000000ULL) / 10000u;
}

void platform_sleep_us(uint32_t us)
{
    if (us == 0u) {
        return;
    }
    Sleep((DWORD)((us + 999u) / 1000u));
}

void platform_format_iso8601(uint64_t wall_ms, char *buf, size_t cap)
{
    ULARGE_INTEGER u;
    FILETIME ft;
    SYSTEMTIME st;
    if (cap < 24u) {
        if (cap > 0u) {
            buf[0] = '\0';
        }
        return;
    }
    u.QuadPart = wall_ms * 10000u + 116444736000000000ULL;
    ft.dwLowDateTime = u.LowPart;
    ft.dwHighDateTime = u.HighPart;
    if (!FileTimeToSystemTime(&ft, &st)) {
        buf[0] = '\0';
        return;
    }
    (void)snprintf(buf, cap, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
                   (unsigned)st.wYear, (unsigned)st.wMonth,
                   (unsigned)st.wDay, (unsigned)st.wHour,
                   (unsigned)st.wMinute, (unsigned)st.wSecond,
                   (unsigned)st.wMilliseconds);
}

tftp_socket_t platform_socket_udp(int family)
{
    SOCKET s = socket(family, SOCK_DGRAM, IPPROTO_UDP);
    BOOL exclusive = TRUE;
    if (s == INVALID_SOCKET) {
        return TFTP_INVALID_SOCKET;
    }
    /* Prevent another process from silently binding the same port. */
    (void)setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (char *)&exclusive,
                     (int)sizeof(exclusive));
    return (tftp_socket_t)s;
}

int platform_socket_bind(tftp_socket_t s, const struct sockaddr_storage *ss,
                         tftp_socklen_t len)
{
    if (bind(s, (const struct sockaddr *)ss, (int)len) != 0) {
        return -1;
    }
    return 0;
}

int platform_socket_local(tftp_socket_t s, struct sockaddr_storage *out,
                          tftp_socklen_t *outlen)
{
    *outlen = (tftp_socklen_t)sizeof(*out);
    if (getsockname(s, (struct sockaddr *)out, outlen) != 0) {
        return -1;
    }
    return 0;
}

int platform_socket_set_nonblock(tftp_socket_t s)
{
    u_long mode = 1;
    if (ioctlsocket(s, FIONBIO, &mode) != 0) {
        return -1;
    }
    return 0;
}

void platform_socket_set_pktinfo(tftp_socket_t s, int family)
{
    (void)s;
    (void)family; /* destination capture is handled via the bound address */
}

void platform_socket_close(tftp_socket_t s)
{
    (void)closesocket(s);
}

int platform_sendto(tftp_socket_t s, const void *buf, size_t len,
                    const struct sockaddr_storage *to, tftp_socklen_t tolen)
{
    for (;;) {
        int n = sendto(s, (const char *)buf, (int)len, 0,
                       (const struct sockaddr *)to, (int)tolen);
        if (n == (int)len) {
            return (int)len;
        }
        {
            int e = WSAGetLastError();
            if (e == WSAEINTR) {
                continue;
            }
            if (e == WSAEWOULDBLOCK || e == WSAEINPROGRESS ||
                e == WSAENOBUFS) {
                return 0;
            }
        }
        return -1;
    }
}

int platform_recvfrom(tftp_socket_t s, void *buf, size_t cap,
                      struct sockaddr_storage *from, tftp_socklen_t *fromlen,
                      struct sockaddr_storage *dst)
{
    for (;;) {
        int n = recvfrom(s, (char *)buf, (int)cap, 0,
                         (struct sockaddr *)from, fromlen);
        if (n >= 0) {
            /* Windows raises WSAECONNRESET on a UDP socket when a previous
             * send triggered an ICMP port-unreachable; that surfaces here
             * on the next call as an error, but the port is still usable.
             * Treat it as "nothing to read" so the session survives. */
            (void)dst;
            return n;
        }
        {
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK || e == WSAEINPROGRESS) {
                return 0;
            }
            if (e == WSAECONNRESET || e == WSAENETRESET ||
                e == WSAECONNABORTED) {
                return 0;
            }
            if (e == WSAEINTR) {
                continue;
            }
        }
        return -1;
    }
}

int platform_poll(tftp_pollfd_t *fds, size_t n, int timeout_ms)
{
#if defined(WSAPoll)
    WSAPOLLFD *p = (WSAPOLLFD *)malloc(n * sizeof(WSAPOLLFD));
    size_t i;
    int ret;
    if (p == NULL) {
        return -1;
    }
    for (i = 0; i < n; i++) {
        p[i].fd = fds[i].fd;
        p[i].events = (short)fds[i].events;
        p[i].revents = 0;
    }
    ret = WSAPoll(p, (ULONG)n, timeout_ms);
    for (i = 0; i < n; i++) {
        fds[i].revents = (short)p[i].revents;
    }
    free(p);
    if (ret == SOCKET_ERROR) {
        int e = WSAGetLastError();
        if (e == WSAEINTR || e == WSAEINPROGRESS) {
            return 0; /* treat interrupt as a timeout tick */
        }
        return -1;
    }
    return ret;
#else
    /* Reliable fallback for targets without WSAPoll. FD_SETSIZE is raised
     * (see platform.h) so a single select() covers max_clients. */
    fd_set rset;
    fd_set eset;
    struct timeval tv;
    struct timeval *tvp = &tv;
    unsigned i;
    int ret;
    FD_ZERO(&rset);
    FD_ZERO(&eset);
    {
        SOCKET maxfd = 0;
        for (i = 0; i < n; i++) {
            if (fds[i].fd == TFTP_INVALID_SOCKET) {
                continue;
            }
            if ((fds[i].events & TFTP_POLLIN) != 0) {
                FD_SET(fds[i].fd, &rset);
            }
            FD_SET(fds[i].fd, &eset);
            if (fds[i].fd > maxfd) {
                maxfd = fds[i].fd;
            }
        }
        (void)maxfd;
    }
    if (timeout_ms < 0) {
        tvp = NULL;
    } else {
        tv.tv_sec = (long)(timeout_ms / 1000);
        tv.tv_usec = (long)((timeout_ms % 1000) * 1000);
    }
    ret = select(0, &rset, NULL, &eset, tvp);
    if (ret == SOCKET_ERROR) {
        if (WSAGetLastError() == WSAEINTR) {
            return 0;
        }
        return -1;
    }
    for (i = 0; i < n; i++) {
        fds[i].revents = 0;
        if (fds[i].fd == TFTP_INVALID_SOCKET) {
            continue;
        }
        if (FD_ISSET(fds[i].fd, &rset)) {
            fds[i].revents |= (short)TFTP_POLLIN;
        }
        if (FD_ISSET(fds[i].fd, &eset)) {
            fds[i].revents |= (short)TFTP_POLLERR;
        }
    }
    return ret;
#endif
}

/* ---- addresses ---- */

int platform_parse_ip(const char *text, struct sockaddr_storage *out)
{
    struct in_addr a4;
    char tmp[96];
    const char *pct;
    size_t n;

    memset(out, 0, sizeof(*out));
    if (text == NULL || text[0] == '\0') {
        return -1;
    }
    if (inet_pton(AF_INET, text, &a4) == 1) {
        struct sockaddr_in *v4 = (struct sockaddr_in *)out;
        v4->sin_family = AF_INET;
        v4->sin_addr = a4;
        v4->sin_port = 0;
        return 0;
    }

    /* IPv6, optionally "addr%scope" where scope is an interface name or an
     * interface index. */
    n = strlen(text);
    if (n >= sizeof(tmp)) {
        return -1;
    }
    memcpy(tmp, text, n + 1);
    pct = strchr(tmp, '%');
    if (pct != NULL) {
        unsigned idx;
        tmp[pct - tmp] = '\0';
        idx = (unsigned)strtoul(pct + 1, NULL, 10);
        {
            char *end = NULL;
            (void)strtoul(pct + 1, &end, 10);
            if (end == NULL || *end != '\0' || pct[1] == '\0') {
                /* not a pure number: try an interface name */
                idx = if_nametoindex(pct + 1);
                if (idx == 0) {
                    return -1;
                }
            }
        }
        {
            struct sockaddr_in6 *v6 = (struct sockaddr_in6 *)out;
            if (inet_pton(AF_INET6, tmp, &v6->sin6_addr) != 1) {
                return -1;
            }
            v6->sin6_family = AF_INET6;
            v6->sin6_port = 0;
            v6->sin6_scope_id = idx;
            return 0;
        }
    }
    {
        struct sockaddr_in6 *v6 = (struct sockaddr_in6 *)out;
        if (inet_pton(AF_INET6, tmp, &v6->sin6_addr) == 1) {
            v6->sin6_family = AF_INET6;
            v6->sin6_port = 0;
            v6->sin6_scope_id = 0;
            return 0;
        }
    }
    return -1;
}

void platform_addr_normalize(struct sockaddr_storage *ss)
{
    if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)ss;
        if (IN6_IS_ADDR_V4MAPPED(&v6->sin6_addr)) {
            struct sockaddr_in v4;
            memset(&v4, 0, sizeof(v4));
            v4.sin_family = AF_INET;
            memcpy(&v4.sin_addr.s_addr, v6->sin6_addr.s6_addr + 12, 4);
            v4.sin_port = v6->sin6_port;
            memcpy(ss, &v4, sizeof(v4));
        }
    }
}

const char *platform_addr_str(const struct sockaddr_storage *ss, char *buf,
                              size_t cap)
{
    char tmp[INET6_ADDRSTRLEN];
    tmp[0] = '\0';
    buf[0] = '\0';
    if (ss->ss_family == AF_INET) {
        const struct sockaddr_in *v4 = (const struct sockaddr_in *)ss;
        if (inet_ntop(AF_INET, &v4->sin_addr, tmp, (socklen_t)sizeof(tmp)) ==
            NULL) {
            (void)snprintf(buf, cap, "?.?.?.?");
            return buf;
        }
        (void)snprintf(buf, cap, "%s", tmp);
    } else if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)ss;
        if (inet_ntop(AF_INET6, &v6->sin6_addr, tmp,
                      (socklen_t)sizeof(tmp)) == NULL) {
            (void)snprintf(buf, cap, "?::?");
            return buf;
        }
        if (v6->sin6_scope_id != 0) {
            (void)snprintf(buf, cap, "%s%%%u", tmp,
                           (unsigned)v6->sin6_scope_id);
        } else {
            (void)snprintf(buf, cap, "%s", tmp);
        }
    } else {
        (void)snprintf(buf, cap, "unknown");
    }
    return buf;
}

uint16_t platform_addr_port(const struct sockaddr_storage *ss)
{
    if (ss->ss_family == AF_INET) {
        const struct sockaddr_in *v4 = (const struct sockaddr_in *)ss;
        return ntohs(v4->sin_port);
    }
    if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)ss;
        return ntohs(v6->sin6_port);
    }
    return 0;
}

int platform_addr_ip_equal(const struct sockaddr_storage *a,
                           const struct sockaddr_storage *b)
{
    struct sockaddr_storage na = *a;
    struct sockaddr_storage nb = *b;
    platform_addr_normalize(&na);
    platform_addr_normalize(&nb);
    if (na.ss_family != nb.ss_family) {
        return 0;
    }
    if (na.ss_family == AF_INET) {
        const struct sockaddr_in *x = (const struct sockaddr_in *)&na;
        const struct sockaddr_in *y = (const struct sockaddr_in *)&nb;
        return x->sin_addr.s_addr == y->sin_addr.s_addr;
    }
    if (na.ss_family == AF_INET6) {
        const struct sockaddr_in6 *x = (const struct sockaddr_in6 *)&na;
        const struct sockaddr_in6 *y = (const struct sockaddr_in6 *)&nb;
        return memcmp(&x->sin6_addr, &y->sin6_addr, 16) == 0 &&
               x->sin6_scope_id == y->sin6_scope_id;
    }
    return 0;
}

int platform_addr_equal(const struct sockaddr_storage *a,
                        const struct sockaddr_storage *b)
{
    return platform_addr_ip_equal(a, b) &&
           platform_addr_port(a) == platform_addr_port(b);
}

int platform_cidr_contains(const struct sockaddr_storage *net, int prefix,
                           const struct sockaddr_storage *addr)
{
    struct sockaddr_storage n = *net;
    struct sockaddr_storage a = *addr;
    const unsigned char *nb;
    const unsigned char *ab;
    int nbytes;
    int i;

    platform_addr_normalize(&n);
    platform_addr_normalize(&a);
    if (n.ss_family != a.ss_family) {
        return 0;
    }
    if (n.ss_family == AF_INET) {
        nb = (const unsigned char *)&((const struct sockaddr_in *)&n)->sin_addr;
        ab = (const unsigned char *)&((const struct sockaddr_in *)&a)->sin_addr;
        nbytes = 4;
        if (prefix < 0 || prefix > 32) {
            return 0;
        }
    } else if (n.ss_family == AF_INET6) {
        nb = (const unsigned char *)&((const struct sockaddr_in6 *)&n)->sin6_addr;
        ab = (const unsigned char *)&((const struct sockaddr_in6 *)&a)->sin6_addr;
        nbytes = 16;
        if (prefix < 0 || prefix > 128) {
            return 0;
        }
    } else {
        return 0;
    }
    for (i = 0; i < nbytes; i++) {
        int shift = prefix - i * 8;
        unsigned mask;
        if (shift <= 0) {
            break;
        }
        if (shift >= 8) {
            mask = 0xFFu;
        } else {
            mask = (0xFFu << (8 - shift)) & 0xFFu;
        }
        if ((nb[i] & mask) != (ab[i] & mask)) {
            return 0;
        }
    }
    return 1;
}

/* ---- files ---- */

int platform_file_valid(tftp_file_t f)
{
    return f != INVALID_HANDLE_VALUE && f != NULL;
}

void platform_file_close(tftp_file_t f)
{
    if (platform_file_valid(f)) {
        (void)CloseHandle(f);
    }
}

int platform_pread(tftp_file_t f, uint8_t *buf, size_t len, uint64_t off,
                   size_t *got)
{
    size_t done = 0;
    *got = 0;
    if (len == 0u) {
        return 0;
    }
    while (done < len) {
        OVERLAPPED ov;
        DWORD nread = 0;
        memset(&ov, 0, sizeof(ov));
        ov.Offset = (DWORD)((off + done) & 0xFFFFFFFFu);
        ov.OffsetHigh = (DWORD)((off + done) >> 32);
        if (!ReadFile(f, buf + done, (DWORD)(len - done), &nread, &ov)) {
            DWORD e = GetLastError();
            if (e == ERROR_HANDLE_EOF) {
                break; /* positioned EOF: done */
            }
            if (e == ERROR_IO_PENDING) {
                /* Synchronous handle: should not occur; treat as error. */
                return -1;
            }
            return -1;
        }
        if (nread == 0u) {
            break;
        }
        done += (size_t)nread;
    }
    *got = done;
    return 0;
}

int platform_pwrite(tftp_file_t f, const uint8_t *buf, size_t len,
                    uint64_t off)
{
    size_t done = 0;
    while (done < len) {
        OVERLAPPED ov;
        DWORD written = 0;
        memset(&ov, 0, sizeof(ov));
        ov.Offset = (DWORD)((off + done) & 0xFFFFFFFFu);
        ov.OffsetHigh = (DWORD)((off + done) >> 32);
        if (!WriteFile(f, buf + done, (DWORD)(len - done), &written, &ov)) {
            return -1;
        }
        if (written == 0u) {
            return -1;
        }
        done += (size_t)written;
    }
    return 0;
}

int platform_fsync(tftp_file_t f)
{
    if (!FlushFileBuffers(f)) {
        return -1;
    }
    return 0;
}

#else /* POSIX backend */
/* ================================================================== */

int platform_init(void)
{
    rand_seed();
    return 0;
}

void platform_cleanup(void)
{
}

uint32_t platform_getpid(void)
{
    return (uint32_t)getpid();
}

uint64_t platform_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        struct timeval tv;
        if (gettimeofday(&tv, NULL) != 0) {
            return 0u;
        }
        return (uint64_t)tv.tv_sec * 1000u + (uint64_t)tv.tv_usec / 1000u;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

uint64_t platform_wall_ms(void)
{
    struct timeval tv;
    if (gettimeofday(&tv, NULL) != 0) {
        return 0u;
    }
    return (uint64_t)tv.tv_sec * 1000u + (uint64_t)tv.tv_usec / 1000u;
}

void platform_sleep_us(uint32_t us)
{
    struct timespec req;
    struct timespec rem;
    if (us == 0u) {
        return;
    }
    req.tv_sec = (time_t)(us / 1000000u);
    req.tv_nsec = (long)(us % 1000000u) * 1000L;
    while (nanosleep(&req, &rem) != 0) {
        if (errno == EINTR) {
            req = rem;
            continue;
        }
        break;
    }
}

void platform_format_iso8601(uint64_t wall_ms, char *buf, size_t cap)
{
    time_t secs = (time_t)(wall_ms / 1000u);
    unsigned ms = (unsigned)(wall_ms % 1000u);
    struct tm tmv;
    if (cap < 24u) {
        if (cap > 0u) {
            buf[0] = '\0';
        }
        return;
    }
    if (gmtime_r(&secs, &tmv) == NULL) {
        buf[0] = '\0';
        return;
    }
    (void)snprintf(buf, cap, "%04d-%02d-%02dT%02d:%02d:%02d.%03uZ",
                   tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                   tmv.tm_hour, tmv.tm_min, tmv.tm_sec, ms);
}

tftp_socket_t platform_socket_udp(int family)
{
    int s = socket(family, SOCK_DGRAM, 0);
    int one = 1;
    if (s < 0) {
        return TFTP_INVALID_SOCKET;
    }
    (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    return (tftp_socket_t)s;
}

int platform_socket_bind(tftp_socket_t s, const struct sockaddr_storage *ss,
                         tftp_socklen_t len)
{
    if (bind(s, (const struct sockaddr *)ss, len) != 0) {
        return -1;
    }
    return 0;
}

int platform_socket_local(tftp_socket_t s, struct sockaddr_storage *out,
                          tftp_socklen_t *outlen)
{
    *outlen = (tftp_socklen_t)sizeof(*out);
    if (getsockname(s, (struct sockaddr *)out, outlen) != 0) {
        return -1;
    }
    return 0;
}

int platform_socket_set_nonblock(tftp_socket_t s)
{
    int flags = fcntl(s, F_GETFL, 0);
    if (flags < 0) {
        return -1;
    }
    if (fcntl(s, F_SETFL, flags | O_NONBLOCK) != 0) {
        return -1;
    }
    return 0;
}

void platform_socket_set_pktinfo(tftp_socket_t s, int family)
{
    int one = 1;
    if (family == AF_INET) {
#if defined(IP_PKTINFO)
        (void)setsockopt(s, IPPROTO_IP, IP_PKTINFO, &one, sizeof(one));
#elif defined(IP_RECVDSTADDR)
        (void)setsockopt(s, IPPROTO_IP, IP_RECVDSTADDR, &one, sizeof(one));
#else
        (void)s;
#endif
    } else if (family == AF_INET6) {
#if defined(IPV6_RECVPKTINFO)
        (void)setsockopt(s, IPPROTO_IPV6, IPV6_RECVPKTINFO, &one, sizeof(one));
#elif defined(IPV6_PKTINFO)
        (void)setsockopt(s, IPPROTO_IPV6, IPV6_PKTINFO, &one, sizeof(one));
#endif
    }
}

void platform_socket_close(tftp_socket_t s)
{
    (void)close(s);
}

int platform_sendto(tftp_socket_t s, const void *buf, size_t len,
                    const struct sockaddr_storage *to, tftp_socklen_t tolen)
{
    for (;;) {
        ssize_t n = sendto(s, buf, len, 0, (const struct sockaddr *)to, tolen);
        if (n == (ssize_t)len) {
            return (int)len;
        }
        if (n >= 0) {
            /* A UDP datagram is sent whole or not at all. */
            return -1;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOBUFS) {
            return 0;
        }
        return -1;
    }
}

int platform_recvfrom(tftp_socket_t s, void *buf, size_t cap,
                      struct sockaddr_storage *from, tftp_socklen_t *fromlen,
                      struct sockaddr_storage *dst)
{
    for (;;) {
        struct iovec iov;
        struct msghdr msg;
#if defined(IP_PKTINFO) || defined(IP_RECVDSTADDR) || \
    defined(IPV6_PKTINFO) || defined(IPV6_RECVPKTINFO)
        unsigned char cmsgbuf[96];
#else
        unsigned char cmsgbuf[1];
#endif
        ssize_t n;

        iov.iov_base = buf;
        iov.iov_len = cap;
        memset(&msg, 0, sizeof(msg));
        msg.msg_name = (void *)from;
        msg.msg_namelen = *fromlen;
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = cmsgbuf;
        msg.msg_controllen = sizeof(cmsgbuf);

        n = recvmsg(s, &msg, 0);
        if (n >= 0) {
            struct cmsghdr *cmsg;
            *fromlen = msg.msg_namelen;
            if (dst != NULL) {
                dst->ss_family = AF_UNSPEC;
            }
            for (cmsg = CMSG_FIRSTHDR(&msg); cmsg != NULL;
                 cmsg = CMSG_NXTHDR(&msg, cmsg)) {
#if defined(IP_PKTINFO)
                if (cmsg->cmsg_level == IPPROTO_IP &&
                    cmsg->cmsg_type == IP_PKTINFO &&
                    cmsg->cmsg_len >= CMSG_LEN(sizeof(struct in_pktinfo))) {
                    struct in_pktinfo *pi =
                        (struct in_pktinfo *)(void *)CMSG_DATA(cmsg);
                    struct sockaddr_in *v4 = (struct sockaddr_in *)dst;
                    memset(v4, 0, sizeof(*v4));
                    v4->sin_family = AF_INET;
                    v4->sin_addr = pi->ipi_addr;
                    continue;
                }
#elif defined(IP_RECVDSTADDR)
                if (cmsg->cmsg_level == IPPROTO_IP &&
                    cmsg->cmsg_type == IP_RECVDSTADDR &&
                    cmsg->cmsg_len >= CMSG_LEN(sizeof(struct in_addr))) {
                    struct in_addr *a =
                        (struct in_addr *)(void *)CMSG_DATA(cmsg);
                    struct sockaddr_in *v4 = (struct sockaddr_in *)dst;
                    memset(v4, 0, sizeof(*v4));
                    v4->sin_family = AF_INET;
                    v4->sin_addr = *a;
                    continue;
                }
#endif
                if (cmsg->cmsg_level == IPPROTO_IPV6 &&
                    cmsg->cmsg_len >= CMSG_LEN(sizeof(struct in6_pktinfo))) {
#if defined(IPV6_RECVPKTINFO)
                    if (cmsg->cmsg_type == IPV6_RECVPKTINFO ||
                        cmsg->cmsg_type == IPV6_PKTINFO)
#elif defined(IPV6_PKTINFO)
                    if (cmsg->cmsg_type == IPV6_PKTINFO)
#endif
                    {
                        struct in6_pktinfo *pi =
                            (struct in6_pktinfo *)(void *)CMSG_DATA(cmsg);
                        struct sockaddr_in6 *v6 = (struct sockaddr_in6 *)dst;
                        memset(v6, 0, sizeof(*v6));
                        v6->sin6_family = AF_INET6;
                        v6->sin6_addr = pi->ipi6_addr;
                        v6->sin6_scope_id = pi->ipi6_ifindex;
                        continue;
                    }
                }
            }
            return (int)n;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;
        }
        return -1;
    }
}

int platform_poll(tftp_pollfd_t *fds, size_t n, int timeout_ms)
{
    struct pollfd *p = (struct pollfd *)malloc(n * sizeof(struct pollfd));
    size_t i;
    int ret;
    if (p == NULL) {
        return -1;
    }
    for (i = 0; i < n; i++) {
        p[i].fd = (int)fds[i].fd;
        p[i].events = fds[i].events;
        p[i].revents = 0;
    }
    ret = poll(p, (nfds_t)n, timeout_ms);
    for (i = 0; i < n; i++) {
        fds[i].revents = p[i].revents;
    }
    free(p);
    if (ret < 0 && errno == EINTR) {
        return 0; /* interrupt acts as a timeout tick; keeps shutdown snappy */
    }
    return ret;
}

/* ---- addresses ---- */

int platform_parse_ip(const char *text, struct sockaddr_storage *out)
{
    struct in_addr a4;
    char tmp[96];
    const char *pct;
    size_t n;

    memset(out, 0, sizeof(*out));
    if (text == NULL || text[0] == '\0') {
        return -1;
    }
    if (inet_pton(AF_INET, text, &a4) == 1) {
        struct sockaddr_in *v4 = (struct sockaddr_in *)out;
        v4->sin_family = AF_INET;
        v4->sin_addr = a4;
        v4->sin_port = 0;
        return 0;
    }

    n = strlen(text);
    if (n >= sizeof(tmp)) {
        return -1;
    }
    memcpy(tmp, text, n + 1);
    pct = strchr(tmp, '%');
    if (pct != NULL) {
        unsigned idx = 0;
        struct sockaddr_in6 *v6 = (struct sockaddr_in6 *)out;
        tmp[pct - tmp] = '\0';
        if (pct[1] != '\0') {
            char *end = NULL;
            unsigned long v = strtoul(pct + 1, &end, 10);
            if (end != NULL && *end == '\0') {
                idx = (unsigned)v;
            } else {
                idx = (unsigned)if_nametoindex(pct + 1);
            }
        }
        if (idx == 0u) {
            return -1;
        }
        if (inet_pton(AF_INET6, tmp, &v6->sin6_addr) != 1) {
            return -1;
        }
        v6->sin6_family = AF_INET6;
        v6->sin6_port = 0;
        v6->sin6_scope_id = idx;
        return 0;
    }
    {
        struct sockaddr_in6 *v6 = (struct sockaddr_in6 *)out;
        if (inet_pton(AF_INET6, tmp, &v6->sin6_addr) == 1) {
            v6->sin6_family = AF_INET6;
            v6->sin6_port = 0;
            v6->sin6_scope_id = 0;
            return 0;
        }
    }
    return -1;
}

void platform_addr_normalize(struct sockaddr_storage *ss)
{
    if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)ss;
        if (IN6_IS_ADDR_V4MAPPED(&v6->sin6_addr)) {
            struct sockaddr_in v4;
            memset(&v4, 0, sizeof(v4));
            v4.sin_family = AF_INET;
            memcpy(&v4.sin_addr.s_addr, v6->sin6_addr.s6_addr + 12, 4);
            v4.sin_port = v6->sin6_port;
            memcpy(ss, &v4, sizeof(v4));
        }
    }
}

const char *platform_addr_str(const struct sockaddr_storage *ss, char *buf,
                              size_t cap)
{
    char tmp[INET6_ADDRSTRLEN];
    tmp[0] = '\0';
    buf[0] = '\0';
    if (ss->ss_family == AF_INET) {
        const struct sockaddr_in *v4 = (const struct sockaddr_in *)ss;
        if (inet_ntop(AF_INET, &v4->sin_addr, tmp, (socklen_t)sizeof(tmp)) ==
            NULL) {
            (void)snprintf(buf, cap, "?.?.?.?");
            return buf;
        }
        (void)snprintf(buf, cap, "%s", tmp);
    } else if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)ss;
        if (inet_ntop(AF_INET6, &v6->sin6_addr, tmp,
                      (socklen_t)sizeof(tmp)) == NULL) {
            (void)snprintf(buf, cap, "?::?");
            return buf;
        }
        if (v6->sin6_scope_id != 0) {
            (void)snprintf(buf, cap, "%s%%%u", tmp,
                           (unsigned)v6->sin6_scope_id);
        } else {
            (void)snprintf(buf, cap, "%s", tmp);
        }
    } else {
        (void)snprintf(buf, cap, "unknown");
    }
    return buf;
}

uint16_t platform_addr_port(const struct sockaddr_storage *ss)
{
    if (ss->ss_family == AF_INET) {
        const struct sockaddr_in *v4 = (const struct sockaddr_in *)ss;
        return ntohs(v4->sin_port);
    }
    if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)ss;
        return ntohs(v6->sin6_port);
    }
    return 0;
}

int platform_addr_ip_equal(const struct sockaddr_storage *a,
                           const struct sockaddr_storage *b)
{
    struct sockaddr_storage na = *a;
    struct sockaddr_storage nb = *b;
    platform_addr_normalize(&na);
    platform_addr_normalize(&nb);
    if (na.ss_family != nb.ss_family) {
        return 0;
    }
    if (na.ss_family == AF_INET) {
        const struct sockaddr_in *x = (const struct sockaddr_in *)&na;
        const struct sockaddr_in *y = (const struct sockaddr_in *)&nb;
        return x->sin_addr.s_addr == y->sin_addr.s_addr;
    }
    if (na.ss_family == AF_INET6) {
        const struct sockaddr_in6 *x = (const struct sockaddr_in6 *)&na;
        const struct sockaddr_in6 *y = (const struct sockaddr_in6 *)&nb;
        return memcmp(&x->sin6_addr, &y->sin6_addr, 16) == 0 &&
               x->sin6_scope_id == y->sin6_scope_id;
    }
    return 0;
}

int platform_addr_equal(const struct sockaddr_storage *a,
                        const struct sockaddr_storage *b)
{
    return platform_addr_ip_equal(a, b) &&
           platform_addr_port(a) == platform_addr_port(b);
}

int platform_cidr_contains(const struct sockaddr_storage *net, int prefix,
                           const struct sockaddr_storage *addr)
{
    struct sockaddr_storage n = *net;
    struct sockaddr_storage a = *addr;
    const unsigned char *nb;
    const unsigned char *ab;
    int nbytes;
    int i;

    platform_addr_normalize(&n);
    platform_addr_normalize(&a);
    if (n.ss_family != a.ss_family) {
        return 0;
    }
    if (n.ss_family == AF_INET) {
        nb = (const unsigned char *)&((const struct sockaddr_in *)&n)->sin_addr;
        ab = (const unsigned char *)&((const struct sockaddr_in *)&a)->sin_addr;
        nbytes = 4;
        if (prefix < 0 || prefix > 32) {
            return 0;
        }
    } else if (n.ss_family == AF_INET6) {
        nb = (const unsigned char *)&((const struct sockaddr_in6 *)&n)->sin6_addr;
        ab = (const unsigned char *)&((const struct sockaddr_in6 *)&a)->sin6_addr;
        nbytes = 16;
        if (prefix < 0 || prefix > 128) {
            return 0;
        }
    } else {
        return 0;
    }
    for (i = 0; i < nbytes; i++) {
        int shift = prefix - i * 8;
        unsigned mask;
        if (shift <= 0) {
            break;
        }
        if (shift >= 8) {
            mask = 0xFFu;
        } else {
            mask = (0xFFu << (8 - shift)) & 0xFFu;
        }
        if ((nb[i] & mask) != (ab[i] & mask)) {
            return 0;
        }
    }
    return 1;
}

/* ---- files ---- */

int platform_file_valid(tftp_file_t f)
{
    return f >= 0;
}

void platform_file_close(tftp_file_t f)
{
    if (f >= 0) {
        (void)close(f);
    }
}

int platform_pread(tftp_file_t f, uint8_t *buf, size_t len, uint64_t off,
                   size_t *got)
{
    size_t done = 0;
    *got = 0;
    while (done < len) {
        ssize_t n = pread(f, buf + done, len - done, (off_t)(off + done));
        if (n > 0) {
            done += (size_t)n;
            continue;
        }
        if (n == 0) {
            break; /* EOF */
        }
        if (errno == EINTR) {
            continue;
        }
        return -1;
    }
    *got = done;
    return 0;
}

int platform_pwrite(tftp_file_t f, const uint8_t *buf, size_t len,
                    uint64_t off)
{
    size_t done = 0;
    while (done < len) {
        ssize_t n = pwrite(f, buf + done, len - done, (off_t)(off + done));
        if (n > 0) {
            done += (size_t)n;
            continue;
        }
        if (errno == EINTR) {
            continue;
        }
        return -1;
    }
    return 0;
}

int platform_fsync(tftp_file_t f)
{
    if (fsync(f) != 0) {
        return -1;
    }
    return 0;
}

#endif /* POSIX */
