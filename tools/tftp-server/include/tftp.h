/* tftp.h -- public and internal API for tftp-server.
 *
 * Wire layer (RFC 1350/2347/2348/2349/7440), confined filesystem access,
 * session state machine, and logging all share this header so the unit
 * tests can reach the internals without platform glue.
 */
#ifndef TFTP_H
#define TFTP_H

#include "platform.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#define TFTP_VERSION_STRING "tftp-server 1.0.0"

/* ---- wire constants (RFC 1350 + options) ---- */
#define TFTP_OP_RRQ 1
#define TFTP_OP_WRQ 2
#define TFTP_OP_DATA 3
#define TFTP_OP_ACK 4
#define TFTP_OP_ERROR 5
#define TFTP_OP_OACK 6

#define TFTP_ERROR_UNDEF 0
#define TFTP_ERROR_NOT_FOUND 1
#define TFTP_ERROR_ACCESS 2
#define TFTP_ERROR_DISK_FULL 3
#define TFTP_ERROR_ILLEGAL 4
#define TFTP_ERROR_UNKNOWN_TID 5
#define TFTP_ERROR_EXISTS 6
#define TFTP_ERROR_NO_USER 7
#define TFTP_ERROR_OPTION_REJECT 8

#define TFTP_DEFAULT_BLKSIZE 512u
#define TFTP_MIN_BLKSIZE 8u      /* RFC 2348 lower bound */
#define TFTP_MAX_BLKSIZE_WIRE 65464u /* RFC 2348 upper bound */
#define TFTP_MIN_WINDOW 1u
#define TFTP_MAX_WINDOW_WIRE 65535u /* RFC 7440 upper bound */
#define TFTP_MIN_TIMEOUT 1u     /* seconds, RFC 2349 */
#define TFTP_MAX_TIMEOUT 255u

/* Server-side hard limits (may negotiate below a client's request). */
#define TFTP_WINDOW_HARD_MAX 16384u
/* Keeps sequence-delta math unambiguous (delta must stay < 32768). */
#define TFTP_RING_CAP_BYTES (8u * 1024u * 1024u)
#define TFTP_MAX_SESSIONS_ABS 1024u
#define TFTP_MAX_SESSIONS_PER_CLIENT 4u
#define TFTP_FILENAME_MAX 500u
#define TFTP_MAX_REQUEST_PACKET 1024u
#define TFTP_PATH_MAX 1024u
#define TFTP_MAX_ACL 64u
#define TFTP_TEMP_NAME_MAX 64u

/* ---- request parsing ---- */

typedef enum {
    TFTP_MODE_OCTET = 0,
    TFTP_MODE_NETASCII
} tftp_mode_t;

typedef enum {
    TFTP_PARSE_OK = 0,
    TFTP_PARSE_TRUNCATED,     /* structurally malformed request */
    TFTP_PARSE_BAD_MODE,      /* unknown/unsupported mode */
    TFTP_PARSE_BAD_OPTION,    /* malformed option pair */
    TFTP_PARSE_DUP_OPTION,    /* duplicate known option */
    TFTP_PARSE_BAD_VALUE,     /* numeric value outside RFC range */
    TFTP_PARSE_TOO_LONG       /* filename beyond TFTP_FILENAME_MAX */
} tftp_parse_status_t;

typedef struct {
    int opcode; /* TFTP_OP_RRQ or TFTP_OP_WRQ */
    char filename[TFTP_FILENAME_MAX + 1];
    tftp_mode_t mode;
    int have_blksize;
    uint32_t blksize; /* raw client request, already range-validated */
    int have_timeout;
    uint32_t timeout; /* seconds */
    int have_window;
    uint32_t window;
    int have_tsize;
    uint64_t tsize;
} tftp_request_t;

typedef struct {
    int have_blksize;
    uint32_t blksize;
    int have_timeout;
    uint32_t timeout;
    int have_window;
    uint32_t window;
    int have_tsize;
    uint64_t tsize;
} tftp_oack_opts_t;

/* Parses an RRQ/WRQ. Strict: requires well-formed NUL-terminated fields to
 * the end of the packet, rejects duplicate known options, rejects option
 * values outside RFC ranges, ignores unknown options entirely. */
tftp_parse_status_t tftp_parse_request(const uint8_t *buf, size_t len,
                                       tftp_request_t *req);

/* Serializers: return packet length, or 0 when it would overflow cap. */
size_t tftp_build_oack(uint8_t *out, size_t cap, const tftp_oack_opts_t *o);
size_t tftp_build_data(uint8_t *out, size_t cap, uint16_t block,
                       const uint8_t *payload, size_t n);
size_t tftp_build_ack(uint8_t *out, size_t cap, uint16_t block);
size_t tftp_build_error(uint8_t *out, size_t cap, uint16_t code,
                        const char *msg);

/* Parsers for DATA/ACK/ERROR (opcode must already be checked).
 * Return 0 on success, -1 on malformed input. */
int tftp_parse_data(const uint8_t *buf, size_t len, uint16_t *block,
                    const uint8_t **payload, size_t *n);
int tftp_parse_ack(const uint8_t *buf, size_t len, uint16_t *block);
int tftp_parse_error(const uint8_t *buf, size_t len, uint16_t *code,
                     char *msg, size_t msgcap);

/* 64-bit logical block number -> 16-bit wire number (mod 65536). */
uint16_t tftp_wire_block(uint64_t logical);
/* (later - earlier) mod 65536, in [0, 65535]. */
uint16_t tftp_seq_delta(uint16_t later, uint16_t earlier);
/* Number of DATA blocks needed to send a file of `size` bytes with block
 * size `blksize` (an exact multiple requires a trailing empty block, and a
 * zero-byte file is a single empty block). */
uint64_t tftp_total_blocks(uint64_t size, uint32_t blksize);

const char *tftp_error_text(uint16_t code);
const char *tftp_parse_status_text(tftp_parse_status_t s);

/* UTF-8 validation (used to reject malformed encodings in filenames). */
int tftp_utf8_valid(const char *s, size_t len);

/* ---- netascii conversion (RFC 1350 mode) ---- */

/* Encode length of n raw bytes: LF -> CR LF, CR -> CR NUL, else 1:1.
 * Stateless: every source byte maps independently, so chunk boundaries
 * never corrupt the stream. */
size_t tftp_netascii_encoded_len(const uint8_t *src, size_t n);

typedef struct {
    uint8_t pend[2]; /* queued output bytes not yet emitted */
    int npend;
    /* After each call: number of input bytes NOT yet processed (output cap
     * was exhausted mid-chunk). Callers advance their raw offset by
     * (chunk_len - nleft) and re-feed the unconsumed tail. */
    size_t nleft;
} tftp_netascii_enc_t;
/* Converts raw bytes into the netascii stream, emitting at most cap bytes
 * into out and keeping at most one queued byte for the next call. A CR/LF
 * pair may be split across calls (receivers carry state across packets, so
 * this is safe and lets packet boundaries fall anywhere). Never drops input:
 * unprocessed input is reported via st->nleft. Returns bytes written to out. */
size_t tftp_netascii_encode(tftp_netascii_enc_t *st, const uint8_t *src,
                            size_t n, uint8_t *out, size_t cap);

typedef struct {
    int pending_cr; /* saw CR; next byte decides LF/NUL/pass-through */
} tftp_netascii_dec_t;
/* Reverse conversion: CR LF -> LF, CR NUL -> CR, stray CR -> CR.
 * Output never exceeds input by more than one byte (carry resolution). */
size_t tftp_netascii_decode(tftp_netascii_dec_t *st, const uint8_t *src,
                            size_t n, uint8_t *out, size_t cap);
/* Flush a trailing lone CR at end of file. Returns bytes emitted (0 or 1). */
size_t tftp_netascii_decode_flush(tftp_netascii_dec_t *st, uint8_t *out,
                                  size_t cap);

/* ---- filesystem: confined roots ---- */

typedef struct tftp_root tftp_root_t;

typedef enum {
    FS_OK = 0,
    FS_NOT_FOUND, /* -> TFTP error 1 */
    FS_ACCESS,    /* -> TFTP error 2 */
    FS_ISDIR,     /* -> TFTP error 1 */
    FS_NOTREG,    /* not a regular file (device/fifo/socket) -> error 1 */
    FS_TRAVERSAL, /* symlink/junction/.. escape -> TFTP error 2 */
    FS_BAD_PATH,  /* malformed name (controls, encoding) -> TFTP error 2 */
    FS_EXISTS,    /* -> TFTP error 6 */
    FS_TOO_BIG,   /* -> TFTP error 3 */
    FS_NO_SPACE,  /* -> TFTP error 3 */
    FS_IO         /* -> TFTP error 4 */
} fs_status_t;

/* Opens and validates a serving root. Returns 0 on success. */
int fs_root_open(const char *path, tftp_root_t **out, char *err, size_t errcap);
void fs_root_close(tftp_root_t *root);

/* Opens rel (a root-relative path) for reading. Only regular files. */
fs_status_t fs_open_read(tftp_root_t *root, const char *rel, tftp_file_t *out,
                         uint64_t *size);

typedef struct {
    tftp_file_t file;      /* uniquely named temporary file */
    tftp_dir_t parent;     /* directory that holds it (kept open) */
    char tmpname[TFTP_TEMP_NAME_MAX];
#ifdef _WIN32
    /* Full paths retained for the native publish step. */
    wchar_t tmp_full[520];
    wchar_t dst_full[520];
#endif
} tftp_write_open_t;

/* Creates a unique temporary file for an upload into the directory that
 * would hold `rel`. Exclusive creation; never touches `rel` itself. */
fs_status_t fs_open_write(tftp_root_t *root, const char *rel,
                          tftp_write_open_t *out);
/* Atomically publishes the temp file at `rel`. Never replaces an existing
 * destination: returns FS_EXISTS if the name is already taken. */
fs_status_t fs_publish(tftp_write_open_t *w, const char *rel);
/* Deletes the temp file and releases handles. Safe to call twice. */
void fs_discard(tftp_write_open_t *w);

fs_status_t fs_size_check(uint64_t size, uint64_t max);

/* ---- logging ---- */

typedef enum {
    TFTP_LOG_ERROR = 0,
    TFTP_LOG_INFO,
    TFTP_LOG_VERBOSE
} tftp_log_level_t;

void tftp_log_configure(int quiet, int verbose, int json);
void tftp_log_error(const char *fmt, ...);
void tftp_log_info(const char *fmt, ...);
void tftp_log_verbose(const char *fmt, ...);
/* Per-transfer summary lines (RRQ/WRQ/DONE/FAILED): shown in quiet mode. */
void tftp_log_summary(const char *fmt, ...);

/* Newline-delimited JSON event; strict fixed schema, every key present in
 * every line (JSON null where not applicable). */
void tftp_log_json(const char *event, const char *client, const char *file,
                   const char *direction, const char *detail, int has_size,
                   uint64_t size, int has_retries, uint64_t retries,
                   int has_duration_ms, uint64_t duration_ms, int has_bps,
                   double bps);

/* "1.2.3.4:1234" / "[::1]:1234" into buf. */
void tftp_format_client(const struct sockaddr_storage *addr, char *buf,
                        size_t cap);

/* ---- server / sessions ---- */

typedef struct {
    int family; /* AF_INET / AF_INET6 */
    struct sockaddr_storage net;
    int prefix;
} tftp_acl_t;

typedef struct {
    char root[TFTP_PATH_MAX];
    char write_root[TFTP_PATH_MAX];
    char bind[TFTP_PATH_MAX];
    uint16_t port;
    uint32_t max_blksize;  /* negotiation ceiling */
    uint32_t max_window;   /* negotiation ceiling */
    uint32_t timeout;      /* seconds, default retransmission timer */
    uint32_t retries;      /* per stalled window/phase */
    uint32_t max_clients;  /* concurrent transfer cap */
    uint64_t max_file_size;
    int allow_write;
    uint32_t pacing_us;
    int quiet;
    int verbose;
    int json;
    size_t acl_count;
    const tftp_acl_t *acl; /* borrowed; caller keeps it alive */
} tftp_server_config_t;

typedef enum {
    TFTP_SESSION_REQUEST = 0, /* being constructed (exposed for tests) */
    TFTP_SESSION_OACK_WAIT,
    TFTP_SESSION_SEND_WINDOW,
    TFTP_SESSION_WAIT_ACK,
    TFTP_SESSION_RECV_WINDOW,
    TFTP_SESSION_FINAL_LINGER,
    TFTP_SESSION_DONE,
    TFTP_SESSION_FAILED
} tftp_session_state_t;

typedef struct tftp_server tftp_server_t;
typedef struct tftp_session tftp_session_t;

/* Validates config + opens roots. NULL on failure (reason in err). */
tftp_server_t *tftp_server_new(const tftp_server_config_t *cfg, char *err,
                               size_t errcap);
/* Creates + binds the request listener. 0 on success. */
int tftp_server_bind(tftp_server_t *srv, char *err, size_t errcap);
/* Runs the event loop until *stop becomes nonzero or a fatal error occurs.
 * Returns 0 on clean shutdown. */
int tftp_server_run(tftp_server_t *srv, const volatile int *stop);
void tftp_server_free(tftp_server_t *srv);

/* One event-loop iteration: drain ready sockets, fire due timers.
 * Exposed so tests can drive the loop deterministically. */
void tftp_server_pump(tftp_server_t *srv, int timeout_ms);

/* Exposed for tests: feed one datagram to the request listener.
 * `dst` (may be NULL) is the local address the packet was sent to. */
void tftp_server_handle_request(tftp_server_t *srv, const uint8_t *buf,
                                size_t len, const struct sockaddr_storage *from,
                                const struct sockaddr_storage *dst);

size_t tftp_server_session_count(const tftp_server_t *srv);
tftp_session_t *tftp_server_session_at(tftp_server_t *srv, size_t index);

tftp_session_state_t tftp_session_state(const tftp_session_t *s);
tftp_socket_t tftp_session_socket(const tftp_session_t *s);
uint32_t tftp_session_blksize(const tftp_session_t *s);
uint32_t tftp_session_window(const tftp_session_t *s);
int tftp_session_is_write(const tftp_session_t *s);
const char *tftp_session_filename(const tftp_session_t *s);
const struct sockaddr_storage *tftp_session_client(const tftp_session_t *s);

#endif /* TFTP_H */
