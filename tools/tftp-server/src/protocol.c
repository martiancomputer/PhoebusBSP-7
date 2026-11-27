/* protocol.c -- RFC 1350/2347/2348/2349/7440 packet parsing, serialization,
 * option negotiation helpers, and netascii conversion.
 *
 * All decoding is length-delimited and overflow-checked; nothing here can
 * read out of bounds or loop without progress regardless of input.
 */
#include "tftp.h"

#include <stdio.h>
#include <string.h>

/* ---- small helpers ---- */

static int ascii_ieq(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        char ca = *a;
        char cb = *b;
        if (ca >= 'A' && ca <= 'Z') {
            ca = (char)(ca - 'A' + 'a');
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = (char)(cb - 'A' + 'a');
        }
        if (ca != cb) {
            return 0;
        }
        a++;
        b++;
    }
    return *a == *b;
}

/* Parses a decimal digit string of exact length n into *out.
 * Returns 0 on success, -1 on non-digit or 64-bit overflow. */
static int parse_u64_digits(const uint8_t *s, size_t n, uint64_t *out)
{
    uint64_t v = 0;
    size_t i;
    if (n == 0u) {
        return -1;
    }
    for (i = 0; i < n; i++) {
        uint8_t c = s[i];
        if (c < (uint8_t)'0' || c > (uint8_t)'9') {
            return -1;
        }
        if (v > (UINT64_MAX - (uint64_t)(c - (uint8_t)'0')) / 10u) {
            return -1; /* overflow */
        }
        v = v * 10u + (uint64_t)(c - (uint8_t)'0');
    }
    *out = v;
    return 0;
}

/* Fetches the next NUL-terminated field starting at *pos. Returns a pointer
 * to the field and its length; advances *pos past the NUL. NULL when the
 * packet ends before a terminator (malformed). */
static const uint8_t *next_field(const uint8_t *buf, size_t len, size_t *pos,
                                 size_t *flen)
{
    size_t start = *pos;
    size_t i = start;
    while (i < len && buf[i] != 0u) {
        i++;
    }
    if (i >= len) {
        return NULL; /* ran off the packet: no terminator */
    }
    *flen = i - start;
    *pos = i + 1;
    return buf + start;
}

static tftp_parse_status_t add_option(tftp_request_t *req, const char *name,
                                      const uint8_t *value, size_t vlen)
{
    uint64_t v = 0;

    if (ascii_ieq(name, "blksize")) {
        if (req->have_blksize) {
            return TFTP_PARSE_DUP_OPTION;
        }
        if (parse_u64_digits(value, vlen, &v) != 0 || v < TFTP_MIN_BLKSIZE ||
            v > TFTP_MAX_BLKSIZE_WIRE) {
            return TFTP_PARSE_BAD_VALUE;
        }
        req->have_blksize = 1;
        req->blksize = (uint32_t)v;
    } else if (ascii_ieq(name, "timeout")) {
        if (req->have_timeout) {
            return TFTP_PARSE_DUP_OPTION;
        }
        if (parse_u64_digits(value, vlen, &v) != 0 ||
            v < (uint64_t)TFTP_MIN_TIMEOUT || v > (uint64_t)TFTP_MAX_TIMEOUT) {
            return TFTP_PARSE_BAD_VALUE;
        }
        req->have_timeout = 1;
        req->timeout = (uint32_t)v;
    } else if (ascii_ieq(name, "windowsize")) {
        if (req->have_window) {
            return TFTP_PARSE_DUP_OPTION;
        }
        if (parse_u64_digits(value, vlen, &v) != 0 ||
            v < (uint64_t)TFTP_MIN_WINDOW ||
            v > (uint64_t)TFTP_MAX_WINDOW_WIRE) {
            return TFTP_PARSE_BAD_VALUE;
        }
        req->have_window = 1;
        req->window = (uint32_t)v;
    } else if (ascii_ieq(name, "tsize")) {
        if (req->have_tsize) {
            return TFTP_PARSE_DUP_OPTION;
        }
        if (parse_u64_digits(value, vlen, &v) != 0) {
            return TFTP_PARSE_BAD_VALUE;
        }
        req->have_tsize = 1;
        req->tsize = v;
    }
    /* Unknown options are ignored (never reflected in OACK). */
    return TFTP_PARSE_OK;
}

tftp_parse_status_t tftp_parse_request(const uint8_t *buf, size_t len,
                                       tftp_request_t *req)
{
    size_t pos;
    const uint8_t *field;
    size_t flen;
    uint16_t op;

    memset(req, 0, sizeof(*req));
    if (buf == NULL || len < 4u) {
        return TFTP_PARSE_TRUNCATED;
    }
    op = (uint16_t)(((uint16_t)buf[0] << 8) | (uint16_t)buf[1]);
    if (op != TFTP_OP_RRQ && op != TFTP_OP_WRQ) {
        return TFTP_PARSE_TRUNCATED;
    }
    req->opcode = (int)op;
    pos = 2u;

    /* filename */
    field = next_field(buf, len, &pos, &flen);
    if (field == NULL || flen == 0u) {
        return TFTP_PARSE_TRUNCATED;
    }
    if (flen > TFTP_FILENAME_MAX) {
        return TFTP_PARSE_TOO_LONG;
    }
    memcpy(req->filename, field, flen);
    req->filename[flen] = '\0';

    /* mode */
    field = next_field(buf, len, &pos, &flen);
    if (field == NULL || flen == 0u) {
        return TFTP_PARSE_TRUNCATED;
    }
    {
        char mode[16];
        if (flen >= sizeof(mode)) {
            return TFTP_PARSE_BAD_MODE;
        }
        memcpy(mode, field, flen);
        mode[flen] = '\0';
        if (ascii_ieq(mode, "octet")) {
            req->mode = TFTP_MODE_OCTET;
        } else if (ascii_ieq(mode, "netascii")) {
            req->mode = TFTP_MODE_NETASCII;
        } else {
            return TFTP_PARSE_BAD_MODE; /* includes obsolete "mail" */
        }
    }

    /* option pairs, each exactly two NUL-terminated fields */
    while (pos < len) {
        char name[32];
        field = next_field(buf, len, &pos, &flen);
        if (field == NULL || flen == 0u || flen >= sizeof(name)) {
            return TFTP_PARSE_BAD_OPTION;
        }
        memcpy(name, field, flen);
        name[flen] = '\0';

        field = next_field(buf, len, &pos, &flen);
        if (field == NULL || flen == 0u) {
            return TFTP_PARSE_BAD_OPTION;
        }
        {
            tftp_parse_status_t st = add_option(req, name, field, flen);
            if (st != TFTP_PARSE_OK) {
                return st;
            }
        }
    }
    return TFTP_PARSE_OK;
}

/* ---- serializers ---- */

static size_t put_field(uint8_t *out, size_t cap, size_t pos,
                        const char *s)
{
    size_t n = strlen(s);
    size_t i;
    if (pos + n + 1u > cap) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        out[pos + i] = (uint8_t)s[i];
    }
    out[pos + n] = 0;
    return pos + n + 1u;
}

static size_t put_u64_field(uint8_t *out, size_t cap, size_t pos, uint64_t v)
{
    char tmp[24];
    (void)snprintf(tmp, sizeof(tmp), "%llu", (unsigned long long)v);
    return put_field(out, cap, pos, tmp);
}

size_t tftp_build_oack(uint8_t *out, size_t cap, const tftp_oack_opts_t *o)
{
    size_t pos;
    if (cap < 2u) {
        return 0;
    }
    out[0] = 0;
    out[1] = (uint8_t)TFTP_OP_OACK;
    pos = 2u;
    if (o->have_blksize) {
        char tmp[16];
        (void)snprintf(tmp, sizeof(tmp), "%u", (unsigned)o->blksize);
        pos = put_field(out, cap, pos, "blksize");
        if (pos == 0u) {
            return 0;
        }
        pos = put_field(out, cap, pos, tmp);
        if (pos == 0u) {
            return 0;
        }
    }
    if (o->have_timeout) {
        char tmp[16];
        (void)snprintf(tmp, sizeof(tmp), "%u", (unsigned)o->timeout);
        pos = put_field(out, cap, pos, "timeout");
        if (pos == 0u) {
            return 0;
        }
        pos = put_field(out, cap, pos, tmp);
        if (pos == 0u) {
            return 0;
        }
    }
    if (o->have_window) {
        char tmp[16];
        (void)snprintf(tmp, sizeof(tmp), "%u", (unsigned)o->window);
        pos = put_field(out, cap, pos, "windowsize");
        if (pos == 0u) {
            return 0;
        }
        pos = put_field(out, cap, pos, tmp);
        if (pos == 0u) {
            return 0;
        }
    }
    if (o->have_tsize) {
        pos = put_field(out, cap, pos, "tsize");
        if (pos == 0u) {
            return 0;
        }
        pos = put_u64_field(out, cap, pos, o->tsize);
        if (pos == 0u) {
            return 0;
        }
    }
    return pos;
}

size_t tftp_build_data(uint8_t *out, size_t cap, uint16_t block,
                       const uint8_t *payload, size_t n)
{
    if (cap < n + 4u) {
        return 0;
    }
    out[0] = 0;
    out[1] = (uint8_t)TFTP_OP_DATA;
    out[2] = (uint8_t)(block >> 8);
    out[3] = (uint8_t)(block & 0xFFu);
    if (n > 0u) {
        memcpy(out + 4, payload, n);
    }
    return n + 4u;
}

size_t tftp_build_ack(uint8_t *out, size_t cap, uint16_t block)
{
    if (cap < 4u) {
        return 0;
    }
    out[0] = 0;
    out[1] = (uint8_t)TFTP_OP_ACK;
    out[2] = (uint8_t)(block >> 8);
    out[3] = (uint8_t)(block & 0xFFu);
    return 4u;
}

size_t tftp_build_error(uint8_t *out, size_t cap, uint16_t code,
                        const char *msg)
{
    size_t pos;
    if (cap < 5u) {
        return 0;
    }
    out[0] = 0;
    out[1] = (uint8_t)TFTP_OP_ERROR;
    out[2] = (uint8_t)(code >> 8);
    out[3] = (uint8_t)(code & 0xFFu);
    pos = 4u;
    {
        size_t n = strlen(msg);
        size_t i;
        if (n > 255u) {
            n = 255u;
        }
        if (pos + n + 1u > cap) {
            n = cap - pos - 1u; /* truncate message, keep terminator */
        }
        for (i = 0; i < n; i++) {
            uint8_t c = (uint8_t)msg[i];
            out[pos + i] = (c < 32u || c > 126u) ? (uint8_t)'?' : c;
        }
        pos += n;
        out[pos] = 0;
        pos += 1u;
    }
    return pos;
}

/* ---- parsers for transfer-phase packets ---- */

int tftp_parse_data(const uint8_t *buf, size_t len, uint16_t *block,
                    const uint8_t **payload, size_t *n)
{
    uint16_t op;
    if (len < 4u) {
        return -1;
    }
    op = (uint16_t)(((uint16_t)buf[0] << 8) | (uint16_t)buf[1]);
    if (op != TFTP_OP_DATA) {
        return -1;
    }
    *block = (uint16_t)(((uint16_t)buf[2] << 8) | (uint16_t)buf[3]);
    *payload = buf + 4;
    *n = len - 4u;
    return 0;
}

int tftp_parse_ack(const uint8_t *buf, size_t len, uint16_t *block)
{
    uint16_t op;
    if (len != 4u) {
        return -1;
    }
    op = (uint16_t)(((uint16_t)buf[0] << 8) | (uint16_t)buf[1]);
    if (op != TFTP_OP_ACK) {
        return -1;
    }
    *block = (uint16_t)(((uint16_t)buf[2] << 8) | (uint16_t)buf[3]);
    return 0;
}

int tftp_parse_error(const uint8_t *buf, size_t len, uint16_t *code, char *msg,
                     size_t msgcap)
{
    uint16_t op;
    size_t i;
    size_t m = 0;
    if (len < 5u) {
        return -1;
    }
    op = (uint16_t)(((uint16_t)buf[0] << 8) | (uint16_t)buf[1]);
    if (op != TFTP_OP_ERROR) {
        return -1;
    }
    *code = (uint16_t)(((uint16_t)buf[2] << 8) | (uint16_t)buf[3]);
    for (i = 4u; i < len && m + 1u < msgcap; i++) {
        uint8_t c = buf[i];
        if (c == 0u) {
            break;
        }
        msg[m] = (char)((c < 32u || c > 126u) ? (uint8_t)'?' : c);
        m++;
    }
    msg[m] = '\0';
    return 0;
}

/* ---- block arithmetic ---- */

uint16_t tftp_wire_block(uint64_t logical)
{
    return (uint16_t)(logical & 0xFFFFu);
}

uint16_t tftp_seq_delta(uint16_t later, uint16_t earlier)
{
    return (uint16_t)(((unsigned)later - (unsigned)earlier) & 0xFFFFu);
}

uint64_t tftp_total_blocks(uint64_t size, uint32_t blksize)
{
    if (size == 0u) {
        return 1u; /* single empty DATA block */
    }
    /* Any nonzero size: full blocks plus the terminating short/empty one. */
    return size / (uint64_t)blksize + 1u;
}

const char *tftp_error_text(uint16_t code)
{
    switch (code) {
    case TFTP_ERROR_NOT_FOUND:
        return "File not found";
    case TFTP_ERROR_ACCESS:
        return "Access violation";
    case TFTP_ERROR_DISK_FULL:
        return "Disk full or allocation exceeded";
    case TFTP_ERROR_ILLEGAL:
        return "Illegal TFTP operation";
    case TFTP_ERROR_UNKNOWN_TID:
        return "Unknown transfer ID";
    case TFTP_ERROR_EXISTS:
        return "File already exists";
    case TFTP_ERROR_NO_USER:
        return "No such user";
    case TFTP_ERROR_OPTION_REJECT:
        return "Option rejected";
    default:
        return "Not defined, see error message (if any)";
    }
}

const char *tftp_parse_status_text(tftp_parse_status_t s)
{
    switch (s) {
    case TFTP_PARSE_OK:
        return "ok";
    case TFTP_PARSE_TRUNCATED:
        return "malformed request";
    case TFTP_PARSE_BAD_MODE:
        return "unsupported mode";
    case TFTP_PARSE_BAD_OPTION:
        return "malformed option";
    case TFTP_PARSE_DUP_OPTION:
        return "duplicate option";
    case TFTP_PARSE_BAD_VALUE:
        return "option value out of range";
    case TFTP_PARSE_TOO_LONG:
        return "filename too long";
    default:
        return "malformed request";
    }
}

/* ---- UTF-8 validation ---- */

int tftp_utf8_valid(const char *s, size_t len)
{
    size_t i = 0;
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80u) {
            i++;
            continue;
        }
        if (c >= 0xC2u && c <= 0xDFu) { /* 2 bytes */
            if (i + 1u >= len ||
                ((unsigned char)s[i + 1u] & 0xC0u) != 0x80u) {
                return 0;
            }
            i += 2u;
        } else if (c >= 0xE0u && c <= 0xEFu) { /* 3 bytes */
            unsigned char c1 = (i + 1u < len) ? (unsigned char)s[i + 1u] : 0u;
            unsigned char c2 = (i + 2u < len) ? (unsigned char)s[i + 2u] : 0u;
            if (c == 0xE0u && c1 < 0xA0u) {
                return 0; /* overlong */
            }
            if (c == 0xEDu && c1 >= 0xA0u) {
                return 0; /* surrogate */
            }
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) {
                return 0;
            }
            i += 3u;
        } else if (c >= 0xF0u && c <= 0xF4u) { /* 4 bytes */
            unsigned char c1 = (i + 1u < len) ? (unsigned char)s[i + 1u] : 0u;
            unsigned char c2 = (i + 2u < len) ? (unsigned char)s[i + 2u] : 0u;
            unsigned char c3 = (i + 3u < len) ? (unsigned char)s[i + 3u] : 0u;
            if (c == 0xF0u && c1 < 0x90u) {
                return 0; /* overlong */
            }
            if (c == 0xF4u && c1 >= 0x90u) {
                return 0; /* beyond U+10FFFF */
            }
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u ||
                (c3 & 0xC0u) != 0x80u) {
                return 0;
            }
            i += 4u;
        } else {
            return 0; /* continuation, overlong lead, or C0/C1/F5..FF */
        }
    }
    return 1;
}

/* ---- netascii ---- */

size_t tftp_netascii_encoded_len(const uint8_t *src, size_t n)
{
    size_t total = 0;
    size_t i;
    for (i = 0; i < n; i++) {
        uint8_t b = src[i];
        total += (b == (uint8_t)'\n' || b == (uint8_t)'\r') ? 2u : 1u;
    }
    return total;
}

size_t tftp_netascii_encode(tftp_netascii_enc_t *st, const uint8_t *src,
                            size_t n, uint8_t *out, size_t cap)
{
    size_t o = 0;
    size_t i = 0;
    /* drain the pending queue before touching new input */
    while (o < cap && st->npend > 0) {
        out[o++] = st->pend[0];
        st->pend[0] = st->pend[1];
        st->npend--;
    }
    while (i < n && o < cap) {
        uint8_t b = src[i++];
        if (b == (uint8_t)'\n') {
            if (o + 2u <= cap) {
                out[o++] = (uint8_t)'\r';
                out[o++] = (uint8_t)'\n';
            } else {
                /* exactly one slot left: emit CR now, queue the LF */
                out[o++] = (uint8_t)'\r';
                st->pend[0] = (uint8_t)'\n';
                st->npend = 1;
            }
        } else if (b == (uint8_t)'\r') {
            if (o + 2u <= cap) {
                out[o++] = (uint8_t)'\r';
                out[o++] = 0u; /* bare CR escapes as CR NUL */
            } else {
                out[o++] = (uint8_t)'\r';
                st->pend[0] = 0u;
                st->npend = 1;
            }
        } else {
            out[o++] = b;
        }
    }
    st->nleft = n - i;
    return o;
}

size_t tftp_netascii_decode(tftp_netascii_dec_t *st, const uint8_t *src,
                            size_t n, uint8_t *out, size_t cap)
{
    size_t o = 0;
    size_t i = 0;
    while (i < n) {
        uint8_t b = src[i++];
        if (st->pending_cr) {
            st->pending_cr = 0;
            if (b == (uint8_t)'\n') {
                if (o < cap) {
                    out[o++] = (uint8_t)'\n';
                }
            } else if (b == 0u) {
                if (o < cap) {
                    out[o++] = (uint8_t)'\r'; /* CR NUL -> bare CR */
                }
            } else {
                /* stray CR (never valid in netascii): pass through CR + byte */
                if (o < cap) {
                    out[o++] = (uint8_t)'\r';
                }
                if (o < cap) {
                    out[o++] = b;
                }
            }
        } else if (b == (uint8_t)'\r') {
            st->pending_cr = 1;
        } else {
            if (o < cap) {
                out[o++] = b;
            }
        }
    }
    return o;
}

size_t tftp_netascii_decode_flush(tftp_netascii_dec_t *st, uint8_t *out,
                                  size_t cap)
{
    if (st->pending_cr && cap > 0u) {
        st->pending_cr = 0;
        out[0] = (uint8_t)'\r';
        return 1u;
    }
    return 0u;
}
