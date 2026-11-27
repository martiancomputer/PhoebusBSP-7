/* platform.h -- portable platform abstraction for tftp-server.
 *
 * Everything that touches the OS (sockets, poll, clocks, files) goes through
 * this interface. POSIX and Win32 implementations live in src/platform.c and
 * must behave identically: the same wire behavior on every host OS.
 *
 * Error convention unless stated otherwise: 0 on success, -1 on failure.
 * Blocking calls translate EAGAIN/WSAEWOULDBLOCK-style conditions to a
 * distinct return value instead of leaking errno variants.
 */
#ifndef TFTP_PLATFORM_H
#define TFTP_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601 /* WSAPoll needs Vista+; XP is out of scope */
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
/* select()-based fallback capacity (see platform_poll). */
#ifndef FD_SETSIZE
#define FD_SETSIZE 1024
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

typedef SOCKET tftp_socket_t;
#define TFTP_INVALID_SOCKET (INVALID_SOCKET)

typedef HANDLE tftp_file_t; /* file or directory handle */
#define TFTP_INVALID_FILE (INVALID_HANDLE_VALUE)
#define TFTP_INVALID_DIR (INVALID_HANDLE_VALUE)

typedef int tftp_socklen_t;
#else /* POSIX */
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

typedef int tftp_socket_t;
#define TFTP_INVALID_SOCKET (-1)

typedef int tftp_file_t;
typedef int tftp_dir_t;
#define TFTP_INVALID_FILE (-1)
#define TFTP_INVALID_DIR (-1)

typedef socklen_t tftp_socklen_t;
#endif

/* poll(2)-shaped readiness abstraction. Values match POSIX poll(2) and
 * WSAPOLLFD so both backends share one set of bits. */
#define TFTP_POLLIN 0x0001
#define TFTP_POLLOUT 0x0004
#define TFTP_POLLERR 0x0008
#define TFTP_POLLHUP 0x0010
#define TFTP_POLLNVAL 0x0020

typedef struct {
    tftp_socket_t fd;
    short events;
    short revents;
} tftp_pollfd_t;

/* ---- lifecycle ---- */
int platform_init(void);     /* WSAStartup on Windows; no-op on POSIX */
void platform_cleanup(void); /* WSACleanup on Windows; no-op on POSIX */

/* ---- time ---- */
uint64_t platform_now_ms(void);  /* monotonic, never goes back */
uint64_t platform_wall_ms(void); /* Unix epoch milliseconds */
void platform_sleep_us(uint32_t us);
/* "2026-11-16T12:34:56.789Z" into buf (NUL-terminated, best effort). */
void platform_format_iso8601(uint64_t wall_ms, char *buf, size_t cap);

uint32_t platform_getpid(void);
/* Not cryptographically secure; used only for unique temporary file names. */
uint32_t platform_rand32(void);

/* ---- sockets ---- */
/* UDP socket for the given AF_INET / AF_INET6. Nonblocking-friendly; does
 * not set O_NONBLOCK itself. Returns TFTP_INVALID_SOCKET on failure. */
tftp_socket_t platform_socket_udp(int family);
int platform_socket_bind(tftp_socket_t s, const struct sockaddr_storage *ss,
                         tftp_socklen_t len);
int platform_socket_local(tftp_socket_t s, struct sockaddr_storage *out,
                          tftp_socklen_t *outlen);
int platform_socket_set_nonblock(tftp_socket_t s);
/* Request destination-address ancillary data (IP_PKTINFO / IP_RECVDSTADDR /
 * IPV6_PKTINFO family options). Best effort: returns 0 even when the OS
 * lacks the option; callers must tolerate missing dst information. */
void platform_socket_set_pktinfo(tftp_socket_t s, int family);
void platform_socket_close(tftp_socket_t s);

/* > 0: bytes sent. 0: transient congestion (EAGAIN / WSAEWOULDBLOCK /
 * WSAENOBUFS). -1: permanent error. A short datagram send counts as -1. */
int platform_sendto(tftp_socket_t s, const void *buf, size_t len,
                    const struct sockaddr_storage *to, tftp_socklen_t tolen);
/* > 0: bytes read. 0: would block. -1: error.
 * `dst` (optional) receives the packet's local destination address when the
 * OS reported it; left untouched / AF_UNSPEC otherwise. */
int platform_recvfrom(tftp_socket_t s, void *buf, size_t cap,
                      struct sockaddr_storage *from, tftp_socklen_t *fromlen,
                      struct sockaddr_storage *dst);
/* Returns number of ready fds, 0 on timeout, -1 on error (EBADF/EINVAL). */
int platform_poll(tftp_pollfd_t *fds, size_t n, int timeout_ms);

/* ---- addresses ---- */
/* Parses "1.2.3.4", "::", "2001:db8::1", "fe80::1%eth0" (name or numeric
 * scope). Port in the result is 0. 0 on success, -1 on invalid input. */
int platform_parse_ip(const char *text, struct sockaddr_storage *out);
/* IPv4-mapped IPv6 -> plain IPv4, in place. */
void platform_addr_normalize(struct sockaddr_storage *ss);
/* Address only (no port, no brackets) into buf; returns buf. */
const char *platform_addr_str(const struct sockaddr_storage *ss, char *buf,
                              size_t cap);
uint16_t platform_addr_port(const struct sockaddr_storage *ss);
/* IP-part equality (family + address bytes + v6 scope). */
int platform_addr_ip_equal(const struct sockaddr_storage *a,
                           const struct sockaddr_storage *b);
/* Full identity including port (transfer IDs). */
int platform_addr_equal(const struct sockaddr_storage *a,
                        const struct sockaddr_storage *b);
/* prefix in bits (<=32 v4, <=128 v6); families must match after normalize. */
int platform_cidr_contains(const struct sockaddr_storage *net, int prefix,
                           const struct sockaddr_storage *addr);

/* ---- files ---- */
int platform_file_valid(tftp_file_t f);
void platform_file_close(tftp_file_t f);
/* Positioned read. 0 on success (*got == 0 means EOF), -1 on error.
 * May return short counts; callers loop. */
int platform_pread(tftp_file_t f, uint8_t *buf, size_t len, uint64_t off,
                   size_t *got);
/* Positioned write of exactly len bytes. 0 on success, -1 on error. */
int platform_pwrite(tftp_file_t f, const uint8_t *buf, size_t len,
                    uint64_t off);
int platform_fsync(tftp_file_t f);

#endif /* TFTP_PLATFORM_H */
