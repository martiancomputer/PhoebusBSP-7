/* protocol_tests.c -- unit tests for wire parsing, serialization, sequence
 * math, UTF-8 validation, and netascii conversion.
 *
 * Build/link: tests/protocol_tests (links tftp_core).
 */
#include "tftp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
static int checks = 0;

#define CHECK(cond)                                                         \
    do {                                                                    \
        ++checks;                                                           \
        if (!(cond)) {                                                      \
            ++failures;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                   \
    } while (0)

#define CHECK_EQ(a, b)                                                      \
    do {                                                                    \
        ++checks;                                                           \
        unsigned long long va_ = (unsigned long long)(a);                   \
        unsigned long long vb_ = (unsigned long long)(b);                   \
        if (va_ != vb_) {                                                   \
            ++failures;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s == %s (%llu != %llu)\n",         \
                    __FILE__, __LINE__, #a, #b, va_, vb_);                  \
        }                                                                   \
    } while (0)

/* ---- request parsing ---- */

/* Appends `s` including its NUL terminator. */
static size_t put_z(uint8_t *p, const char *s)
{
    size_t l = strlen(s) + 1u;
    memcpy(p, s, l);
    return l;
}

static void test_parse_basic_rrq(void)
{
    /* RRQ + "a.bin" + "octet" */
    uint8_t pkt[64];
    size_t n = 0;
    pkt[n++] = 0; pkt[n++] = TFTP_OP_RRQ;
    memcpy(pkt + n, "a.bin", 6); n += 6;
    memcpy(pkt + n, "octet", 6); n += 6;

    tftp_request_t req;
    memset(&req, 0xAA, sizeof(req));
    CHECK_EQ(tftp_parse_request(pkt, n, &req), TFTP_PARSE_OK);
    CHECK_EQ(req.opcode, TFTP_OP_RRQ);
    CHECK(strcmp(req.filename, "a.bin") == 0);
    CHECK_EQ(req.mode, TFTP_MODE_OCTET);
    CHECK(!req.have_blksize && !req.have_timeout && !req.have_window &&
          !req.have_tsize);
}

static void test_parse_wrq_netascii(void)
{
    uint8_t pkt[64];
    size_t n = 0;
    pkt[n++] = 0; pkt[n++] = TFTP_OP_WRQ;
    memcpy(pkt + n, "up.txt", 7); n += 7;
    memcpy(pkt + n, "NETASCII", 9); n += 9; /* case-insensitive mode */
    tftp_request_t req;
    CHECK_EQ(tftp_parse_request(pkt, n, &req), TFTP_PARSE_OK);
    CHECK_EQ(req.opcode, TFTP_OP_WRQ);
    CHECK_EQ(req.mode, TFTP_MODE_NETASCII);
}

static void test_parse_options(void)
{
    uint8_t pkt[256];
    size_t n = 0;
    pkt[n++] = 0; pkt[n++] = TFTP_OP_RRQ;
    n += put_z(pkt + n, "f");
    n += put_z(pkt + n, "octet");
    n += put_z(pkt + n, "blksize");
    n += put_z(pkt + n, "1024");
    n += put_z(pkt + n, "timeout");
    n += put_z(pkt + n, "7");
    n += put_z(pkt + n, "windowsize");
    n += put_z(pkt + n, "4");
    n += put_z(pkt + n, "tsize");
    n += put_z(pkt + n, "12345");
    /* unknown option must be ignored */
    n += put_z(pkt + n, "frob");
    n += put_z(pkt + n, "zzz");

    tftp_request_t req;
    CHECK_EQ(tftp_parse_request(pkt, n, &req), TFTP_PARSE_OK);
    CHECK(req.have_blksize && req.blksize == 1024);
    CHECK(req.have_timeout && req.timeout == 7);
    CHECK(req.have_window && req.window == 4);
    CHECK(req.have_tsize && req.tsize == 12345);
}

static void test_parse_rejects(void)
{
    tftp_request_t req;
    uint8_t pkt[64];
    size_t n;

    /* truncated: no mode field */
    n = 0;
    pkt[n++] = 0; pkt[n++] = TFTP_OP_RRQ;
    memcpy(pkt + n, "f", 2); n += 2;
    CHECK_EQ(tftp_parse_request(pkt, n, &req), TFTP_PARSE_TRUNCATED);

    /* truncated inside option value */
    n = 0;
    pkt[n++] = 0; pkt[n++] = TFTP_OP_RRQ;
    memcpy(pkt + n, "f", 2); n += 2;
    memcpy(pkt + n, "octet", 6); n += 6;
    memcpy(pkt + n, "blksize\0" "102", 11); n += 11; /* no NUL terminator */
    CHECK(tftp_parse_request(pkt, n, &req) != TFTP_PARSE_OK);

    /* bad mode */
    n = 0;
    pkt[n++] = 0; pkt[n++] = TFTP_OP_RRQ;
    memcpy(pkt + n, "f", 2); n += 2;
    memcpy(pkt + n, "mail", 5); n += 5;
    CHECK_EQ(tftp_parse_request(pkt, n, &req), TFTP_PARSE_BAD_MODE);

    /* empty filename */
    n = 0;
    pkt[n++] = 0; pkt[n++] = TFTP_OP_RRQ;
    memcpy(pkt + n, "", 1); n += 1;
    memcpy(pkt + n, "octet", 6); n += 6;
    CHECK(tftp_parse_request(pkt, n, &req) != TFTP_PARSE_OK);

    /* duplicate known option -> DUP_OPTION */
    n = 0;
    pkt[n++] = 0; pkt[n++] = TFTP_OP_RRQ;
    n += put_z(pkt + n, "f");
    n += put_z(pkt + n, "octet");
    n += put_z(pkt + n, "blksize");
    n += put_z(pkt + n, "512");
    n += put_z(pkt + n, "blksize");
    n += put_z(pkt + n, "1024");
    CHECK_EQ(tftp_parse_request(pkt, n, &req), TFTP_PARSE_DUP_OPTION);

    /* out-of-range blksize (7 < 8) -> BAD_VALUE */
    n = 0;
    pkt[n++] = 0; pkt[n++] = TFTP_OP_RRQ;
    n += put_z(pkt + n, "f");
    n += put_z(pkt + n, "octet");
    n += put_z(pkt + n, "blksize");
    n += put_z(pkt + n, "7");
    CHECK_EQ(tftp_parse_request(pkt, n, &req), TFTP_PARSE_BAD_VALUE);

    /* out-of-range timeout (0) -> BAD_VALUE */
    n = 0;
    pkt[n++] = 0; pkt[n++] = TFTP_OP_RRQ;
    n += put_z(pkt + n, "f");
    n += put_z(pkt + n, "octet");
    n += put_z(pkt + n, "timeout");
    n += put_z(pkt + n, "0");
    CHECK_EQ(tftp_parse_request(pkt, n, &req), TFTP_PARSE_BAD_VALUE);

    /* timeout 256 -> BAD_VALUE */
    n = 0;
    pkt[n++] = 0; pkt[n++] = TFTP_OP_RRQ;
    n += put_z(pkt + n, "f");
    n += put_z(pkt + n, "octet");
    n += put_z(pkt + n, "timeout");
    n += put_z(pkt + n, "256");
    CHECK_EQ(tftp_parse_request(pkt, n, &req), TFTP_PARSE_BAD_VALUE);

    /* non-numeric windowsize -> BAD_VALUE */
    n = 0;
    pkt[n++] = 0; pkt[n++] = TFTP_OP_RRQ;
    n += put_z(pkt + n, "f");
    n += put_z(pkt + n, "octet");
    n += put_z(pkt + n, "windowsize");
    n += put_z(pkt + n, "many");
    CHECK_EQ(tftp_parse_request(pkt, n, &req), TFTP_PARSE_BAD_VALUE);

    /* filename too long -> TOO_LONG */
    {
        static uint8_t big[2 + TFTP_FILENAME_MAX + 2 + 6];
        size_t bn = 0;
        big[bn++] = 0; big[bn++] = TFTP_OP_RRQ;
        memset(big + bn, 'x', TFTP_FILENAME_MAX + 1); bn += TFTP_FILENAME_MAX + 1;
        big[bn++] = 0;
        memcpy(big + bn, "octet", 6); bn += 6;
        CHECK_EQ(tftp_parse_request(big, bn, &req), TFTP_PARSE_TOO_LONG);
    }

    /* exactly max length is fine */
    {
        static uint8_t big[2 + TFTP_FILENAME_MAX + 2 + 6];
        size_t bn = 0;
        big[bn++] = 0; big[bn++] = TFTP_OP_RRQ;
        memset(big + bn, 'x', TFTP_FILENAME_MAX); bn += TFTP_FILENAME_MAX;
        big[bn++] = 0;
        memcpy(big + bn, "octet", 6); bn += 6;
        CHECK_EQ(tftp_parse_request(big, bn, &req), TFTP_PARSE_OK);
    }

    /* empty packet */
    CHECK(tftp_parse_request(pkt, 0, &req) != TFTP_PARSE_OK);

    /* non-request opcode */
    pkt[0] = 0; pkt[1] = TFTP_OP_DATA;
    CHECK(tftp_parse_request(pkt, 4, &req) != TFTP_PARSE_OK);
}

static void test_parse_boundary_option_values(void)
{
    /* blksize 8 and 65464 valid; 9 and 65465 rejected */
    struct { const char *opt; const char *val; int ok; } cases[] = {
        { "blksize", "8", 1 },
        { "blksize", "65464", 1 },
        { "blksize", "65465", 0 },
        { "windowsize", "1", 1 },
        { "windowsize", "65535", 1 },
        { "windowsize", "65536", 0 },
        { "windowsize", "0", 0 },
        { "timeout", "255", 1 },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        uint8_t pkt[64];
        tftp_request_t req2;
        size_t n = 0;
        pkt[n++] = 0; pkt[n++] = TFTP_OP_RRQ;
        n += put_z(pkt + n, "f");
        n += put_z(pkt + n, "octet");
        n += put_z(pkt + n, cases[i].opt);
        n += put_z(pkt + n, cases[i].val);
        tftp_parse_status_t st = tftp_parse_request(pkt, n, &req2);
        CHECK_EQ(st, cases[i].ok ? TFTP_PARSE_OK : TFTP_PARSE_BAD_VALUE);
    }
}

/* ---- serializers / parsers ---- */

static void test_build_parse_data_ack_error(void)
{
    uint8_t out[2048];
    uint8_t payload[600];
    for (size_t i = 0; i < sizeof(payload); ++i) {
        payload[i] = (uint8_t)(i * 7);
    }

    size_t n = tftp_build_data(out, sizeof(out), 42, payload, 600);
    CHECK_EQ(n, 4 + 600);
    uint16_t blk;
    const uint8_t *pl;
    size_t plen;
    CHECK_EQ(tftp_parse_data(out, n, &blk, &pl, &plen), 0);
    CHECK_EQ(blk, 42);
    CHECK_EQ(plen, 600);
    CHECK(memcmp(pl, payload, 600) == 0);

    n = tftp_build_ack(out, sizeof(out), 65535);
    CHECK_EQ(n, 4);
    uint16_t ablk;
    CHECK_EQ(tftp_parse_ack(out, n, &ablk), 0);
    CHECK_EQ(ablk, 65535);

    n = tftp_build_error(out, sizeof(out), TFTP_ERROR_NOT_FOUND, "no such file");
    CHECK_EQ(n, 4 + 12 + 1);
    uint16_t code;
    char msg[64];
    CHECK_EQ(tftp_parse_error(out, n, &code, msg, sizeof(msg)), 0);
    CHECK_EQ(code, TFTP_ERROR_NOT_FOUND);
    CHECK(strcmp(msg, "no such file") == 0);

    /* truncated DATA */
    CHECK(tftp_parse_data(out, 3, &blk, &pl, &plen) != 0);
    /* truncated ACK */
    CHECK(tftp_parse_ack(out, 3, &ablk) != 0);
}

static void test_build_oack(void)
{
    uint8_t out[1024];
    tftp_oack_opts_t o;
    memset(&o, 0, sizeof(o));
    o.have_blksize = 1; o.blksize = 1428;
    o.have_timeout = 1; o.timeout = 5;
    o.have_window = 1; o.window = 16;
    o.have_tsize = 1; o.tsize = 9876543210ULL;

    size_t n = tftp_build_oack(out, sizeof(out), &o);
    CHECK(n > 0);
    /* manual walk: "blksize\01428\0timeout\05\0windowsize\016\0tsize\09876543210\0" */
    static const char expect[] = "blksize\0" "1428\0" "timeout\0" "5\0"
                                 "windowsize\0" "16\0" "tsize\0" "9876543210\0";
    CHECK_EQ(n, 2u + sizeof(expect) - 1u); /* opcode header + fields */
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[1], TFTP_OP_OACK);
    CHECK(memcmp(out + 2, expect, sizeof(expect) - 1) == 0);

    /* no options set: empty OACK is just "06" -- builder returns 2 */
    tftp_oack_opts_t none;
    memset(&none, 0, sizeof(none));
    n = tftp_build_oack(out, sizeof(out), &none);
    CHECK_EQ(n, 2);

    /* tiny cap returns 0 rather than overflowing */
    CHECK_EQ(tftp_build_oack(out, 8, &o), 0);
}

/* ---- sequence / block math ---- */

static void test_block_math(void)
{
    CHECK_EQ(tftp_wire_block(0), 0);
    CHECK_EQ(tftp_wire_block(1), 1);
    CHECK_EQ(tftp_wire_block(65536), 0); /* rollover: 65536 -> 0 */
    CHECK_EQ(tftp_wire_block(65537), 1);

    CHECK_EQ(tftp_seq_delta(1, 0), 1);
    CHECK_EQ(tftp_seq_delta(0, 65535), 1);
    CHECK_EQ(tftp_seq_delta(5, 5), 0);
    CHECK_EQ(tftp_seq_delta(100, 65500), 136); /* rollover-aware */
    CHECK_EQ(tftp_seq_delta(65500, 100), 65400);

    /* zero-byte file = one (empty) block */
    CHECK_EQ(tftp_total_blocks(0, 512), 1);
    CHECK_EQ(tftp_total_blocks(1, 512), 1);
    CHECK_EQ(tftp_total_blocks(512, 512), 2); /* exact multiple -> trailing empty */
    CHECK_EQ(tftp_total_blocks(513, 512), 2);
    CHECK_EQ(tftp_total_blocks(1024, 512), 3);
    CHECK_EQ(tftp_total_blocks(0, 8), 1);
    CHECK_EQ(tftp_total_blocks(1ULL << 20, 512), 2049);
}

/* ---- UTF-8 ---- */

static void test_utf8(void)
{
    CHECK(tftp_utf8_valid("", 0));
    CHECK(tftp_utf8_valid("plain ascii", 11));
    CHECK(tftp_utf8_valid("caf\xc3\xa9", 5));
    CHECK(tftp_utf8_valid("\xe4\xb8\xad\xe6\x96\x87", 6));
    /* truncated 2-byte sequence */
    CHECK(!tftp_utf8_valid("a\xc3", 2));
    /* overlong encoding of '/' */
    CHECK(!tftp_utf8_valid("\xc0\xaf", 2));
    /* surrogate half */
    CHECK(!tftp_utf8_valid("\xed\xa0\x80", 3));
    /* 4-byte emoji is fine */
    CHECK(tftp_utf8_valid("\xf0\x9f\x98\x80", 4));
    /* 5-byte sequences are not valid UTF-8 */
    CHECK(!tftp_utf8_valid("\xf8\x88\x80\x80\x80", 5));
    /* lone continuation byte */
    CHECK(!tftp_utf8_valid("\x80", 1));
}

/* ---- netascii ---- */

static void test_netascii_encode(void)
{
    const uint8_t in[] = { 'a', '\n', 'b', '\r', 'c' };
    /* a LF -> CR LF; b CR -> CR NUL; c */
    const uint8_t expect[] = { 'a', '\r', '\n', 'b', '\r', 0, 'c' };
    CHECK_EQ(tftp_netascii_encoded_len(in, 5), 7);

    uint8_t out[16];
    CHECK_EQ(tftp_netascii_encoded_len(in, 5), 7);
    /* stateless one-shot encode */
    memset(out, 0xEE, sizeof(out));
    tftp_netascii_enc_t st;
    memset(&st, 0, sizeof(st));
    size_t n = tftp_netascii_encode(&st, in, 5, out, sizeof(out));
    CHECK_EQ(n, 7);
    CHECK(memcmp(out, expect, 7) == 0);

    /* split across calls at every possible boundary -- chunk boundaries must
     * never corrupt the stream */
    for (size_t split = 0; split <= 5; ++split) {
        tftp_netascii_enc_t s2;
        memset(&s2, 0, sizeof(s2));
        uint8_t buf[16];
        size_t got = 0;
        got += tftp_netascii_encode(&s2, in, split, buf + got, sizeof(buf) - got);
        got += tftp_netascii_encode(&s2, in + split, 5 - split, buf + got,
                                    sizeof(buf) - got);
        CHECK_EQ(got, 7);
        CHECK(memcmp(buf, expect, 7) == 0);
    }

    /* cap smaller than needed: encoder must not overrun, must queue the
     * pair remainder, and must report unconsumed input via nleft */
    {
        tftp_netascii_enc_t s3;
        memset(&s3, 0, sizeof(s3));
        const uint8_t *p = in;
        size_t left = 5;
        uint8_t buf[16];
        size_t got = 0;
        size_t outn = tftp_netascii_encode(&s3, p, left, buf, 4);
        got += outn;
        size_t consumed = left - s3.nleft;
        p += consumed;
        left -= consumed;
        CHECK(got > 0);
        while (left > 0 || s3.npend > 0) {
            outn = tftp_netascii_encode(&s3, p, left, buf + got,
                                        sizeof(buf) - got);
            consumed = left - s3.nleft;
            p += consumed;
            left -= consumed;
            got += outn;
            CHECK(outn + consumed > 0); /* always makes progress */
        }
        CHECK_EQ(got, 7);
        CHECK(memcmp(buf, expect, 7) == 0);
    }
}

static void test_netascii_decode(void)
{
    /* CR LF -> LF; CR NUL -> CR; lone CR passes through pending; CRLF across
     * boundary */
    const uint8_t in[] = { 'x', '\r', '\n', 'y', '\r', 0, 'z' };
    const uint8_t expect[] = { 'x', '\n', 'y', '\r', 'z' };

    uint8_t out[16];
    tftp_netascii_dec_t st;
    memset(&st, 0, sizeof(st));
    size_t n = tftp_netascii_decode(&st, in, 7, out, sizeof(out));
    /* trailing CR is carried; 'z' follows, nothing pending */
    CHECK_EQ(n, 5);
    CHECK(memcmp(out, expect, 5) == 0);

    /* split at every boundary */
    for (size_t split = 0; split <= 7; ++split) {
        tftp_netascii_dec_t s2;
        memset(&s2, 0, sizeof(s2));
        uint8_t buf[16];
        size_t got = tftp_netascii_decode(&s2, in, split, buf, sizeof(buf));
        got += tftp_netascii_decode(&s2, in + split, 7 - split, buf + got,
                                    sizeof(buf) - got);
        got += tftp_netascii_decode_flush(&s2, buf + got, sizeof(buf) - got);
        CHECK_EQ(got, 5);
        CHECK(memcmp(buf, expect, 5) == 0);
    }

    /* file ending on a lone CR: flush emits the CR */
    {
        tftp_netascii_dec_t s3;
        memset(&s3, 0, sizeof(s3));
        uint8_t buf[16];
        size_t got = tftp_netascii_decode(&s3, (const uint8_t *)"a\r", 2, buf,
                                          sizeof(buf));
        got += tftp_netascii_decode_flush(&s3, buf + got, sizeof(buf) - got);
        CHECK_EQ(got, 2);
        CHECK(buf[0] == 'a' && buf[1] == '\r');
    }
}

static void test_netascii_roundtrip(void)
{
    /* binary-ish bytes through encode then decode must round-trip, except the
     * documented CR transformations are identities in reverse */
    uint8_t raw[512];
    for (size_t i = 0; i < sizeof(raw); ++i) {
        raw[i] = (uint8_t)i;
    }
    uint8_t enc[1024];
    size_t enclen = tftp_netascii_encoded_len(raw, sizeof(raw));
    tftp_netascii_enc_t e;
    memset(&e, 0, sizeof(e));
    size_t got = tftp_netascii_encode(&e, raw, sizeof(raw), enc, sizeof(enc));
    CHECK_EQ(got, enclen);

    uint8_t dec[512];
    tftp_netascii_dec_t d;
    memset(&d, 0, sizeof(d));
    size_t dlen = tftp_netascii_decode(&d, enc, enclen, dec, sizeof(dec));
    dlen += tftp_netascii_decode_flush(&d, dec + dlen, sizeof(dec) - dlen);
    CHECK_EQ(dlen, sizeof(raw));
    CHECK(memcmp(dec, raw, sizeof(raw)) == 0);
}

/* ---- error text ---- */

static void test_error_text(void)
{
    CHECK(strcmp(tftp_error_text(TFTP_ERROR_NOT_FOUND), "File not found") == 0);
    CHECK(tftp_error_text(9999) != NULL);
    CHECK(tftp_parse_status_text(TFTP_PARSE_OK) != NULL);
}

int main(void)
{
    test_parse_basic_rrq();
    test_parse_wrq_netascii();
    test_parse_options();
    test_parse_rejects();
    test_parse_boundary_option_values();
    test_build_parse_data_ack_error();
    test_build_oack();
    test_block_math();
    test_utf8();
    test_netascii_encode();
    test_netascii_decode();
    test_netascii_roundtrip();
    test_error_text();

    printf("protocol_tests: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
