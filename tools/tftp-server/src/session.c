/* session.c -- bounded event loop, per-transfer state machine, reliability.
 *
 * States (RFC flow):
 *   RRQ: OACK_WAIT -> (ACK #0) -> SEND_WINDOW -> WAIT_ACK -> DONE
 *   WRQ: OACK_WAIT -> (DATA #1) -> RECV_WINDOW -> FINAL_LINGER -> DONE
 *   No options: RRQ starts with DATA #1, WRQ with ACK #0 (RFC 1350).
 *   Any state -> FAILED on bounded retries, client ERROR, or fatal I/O.
 *
 * Safety model:
 *   - sessions are only freed at the end of a pump iteration (reaped by
 *     state), so no handler can touch a freed session mid-iteration
 *   - all buffers are per-session and bounded: one staging packet plus a
 *     ring of at most window*blksize bytes; no per-DATA heap allocation
 *   - 64-bit logical block numbers; 16-bit wire numbers are only ever
 *     compared through modular deltas (rollover-safe)
 */
#include "tftp.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct tftp_session {
    size_t slot;
    tftp_session_state_t state;
    int is_write;
    tftp_mode_t mode;
    tftp_socket_t sock;
    struct sockaddr_storage client;
    char clientstr[96];
    char filename[TFTP_FILENAME_MAX + 1u];

    tftp_file_t file;    /* RRQ: opened source file; WRQ: temp file */
    tftp_write_open_t w; /* WRQ: temp file + parent dir */
    int w_active;

    tftp_oack_opts_t oack; /* options we put on the wire (for retransmit) */
    uint32_t blksize;
    uint32_t window;
    uint32_t timeout_ms;

    uint64_t file_size;    /* RRQ: size on the wire (netascii: encoded) */
    uint64_t raw_size;     /* RRQ netascii: raw file size */
    uint64_t total_blocks; /* RRQ: 1-based block count */

    /* RRQ send state */
    uint64_t next_block; /* next logical block to produce */
    uint64_t last_acked; /* highest cumulatively acknowledged block */
    uint64_t last_sent;  /* highest block sent */
    uint64_t pending_rrq_block;
    uint64_t retransmit_next;

    /* WRQ receive state */
    uint64_t recv_frontier; /* highest in-order flushed block */
    uint64_t last_received; /* highest block stored (may be ahead) */
    uint64_t write_offset;  /* bytes flushed to the temp file */
    uint64_t ack_sent;      /* highest block we ACKed */
    tftp_netascii_enc_t enc;
    uint64_t enc_raw_pos;
    tftp_netascii_dec_t dec;

    /* bounded ring: netascii RRQ retransmit cache and WRQ receive window */
    uint8_t *ring;
    uint16_t *slot_len;
    uint8_t *slot_used;
    size_t nslots;

    uint8_t *scratch; /* netascii helper (raw read chunk / decoded output) */
    uint8_t *tx;      /* staging: the packet being sent */
    uint32_t tx_cap;
    uint32_t pending_tx; /* >0: tx holds an unsent packet (congestion) */

    uint32_t retries;
    uint32_t total_retrans;
    uint32_t send_deferrals;
    uint64_t deadline_ms;
    uint64_t started_ms;
    uint32_t err5_sent;
};

struct tftp_server {
    tftp_server_config_t cfg;
    tftp_root_t *root;
    tftp_root_t *wroot;
    tftp_socket_t listener;
    struct sockaddr_storage listen_addr;
    int listen_family;
    uint16_t listen_port;
    char listenstr[96];

    tftp_session_t **sessions;
    size_t n_sessions;
    size_t n_completed;
    size_t n_failed;
};

/* ------------------------------------------------------------------ */
/* small helpers                                                      */
/* ------------------------------------------------------------------ */

static uint64_t now_ms(void)
{
    return platform_now_ms();
}

static tftp_socklen_t addr_len(const struct sockaddr_storage *ss)
{
    return (tftp_socklen_t)((ss->ss_family == AF_INET6)
                                ? (tftp_socklen_t)sizeof(struct sockaddr_in6)
                                : (tftp_socklen_t)sizeof(struct sockaddr_in));
}

static void format_mib(uint64_t bytes, char *buf, size_t cap)
{
    (void)snprintf(buf, cap, "%.1f MiB", (double)bytes / 1048576.0);
}

static void format_rate(uint64_t bytes, uint64_t dur_ms, char *buf,
                        size_t cap)
{
    double secs = (double)dur_ms / 1000.0;
    double rate = (secs > 0.0005) ? (((double)bytes / 1048576.0) / secs)
                                  : 0.0;
    (void)snprintf(buf, cap, "%.2f MiB/s", rate);
}

static const char *direction_str(const tftp_session_t *s)
{
    return s->is_write ? "write" : "read";
}

/* Bytes accounted to a session at reporting time. */
static uint64_t session_bytes(const tftp_session_t *s, int done)
{
    if (s->is_write) {
        return s->write_offset;
    }
    if (done || s->last_acked >= s->total_blocks) {
        return s->file_size;
    }
    {
        uint64_t bytes = (s->last_acked > 0u)
                             ? (s->last_acked - 1u) * (uint64_t)s->blksize
                             : 0u;
        return (bytes > s->file_size) ? s->file_size : bytes;
    }
}

static void log_session_end(tftp_server_t *srv, tftp_session_t *s,
                            const char *status, const char *detail)
{
    (void)srv;
    uint64_t dur = now_ms() - s->started_ms;
    uint64_t bytes = session_bytes(s, strcmp(status, "DONE") == 0);
    char sz[32];
    char rate[32];
    char jclient[96];
    char jdetail[256];

    format_mib(bytes, sz, sizeof(sz));
    format_rate(bytes, dur, rate, sizeof(rate));
    (void)snprintf(jdetail, sizeof(jdetail), "%s",
                   (detail != NULL) ? detail : "");
    tftp_format_client(&s->client, jclient, sizeof(jclient));

    if (strcmp(status, "DONE") == 0) {
        tftp_log_summary("DONE   %s  %s  %.1fs  %s  retries=%u deferrals=%u", jclient, sz,
                         (double)dur / 1000.0, rate, s->total_retrans, s->send_deferrals);
        tftp_log_json("done", jclient, s->filename, direction_str(s),
                      (jdetail[0] != '\0') ? jdetail : NULL, 1, bytes, 1,
                      s->total_retrans, 1, dur, 1,
                      (dur > 0) ? ((double)bytes * 1000.0) /
                                      ((double)dur * 1048576.0)
                                : 0.0);
    } else {
        tftp_log_summary("FAILED %s  %s  %s  retries=%u%s%s", jclient, sz,
                         s->filename, s->total_retrans,
                         (jdetail[0] != '\0') ? "  " : "", jdetail);
        tftp_log_json("error", jclient, s->filename, direction_str(s),
                      jdetail, 1, bytes, 1, s->total_retrans, 1, dur, 0,
                      0.0);
    }
}

static void session_free_resources(tftp_session_t *s)
{
    if (s->w_active) {
        /* w owns the upload descriptor; file is only its I/O alias. */
        s->file = TFTP_INVALID_FILE;
        fs_discard(&s->w); /* removes temp file; idempotent */
        s->w_active = 0;
    }
    if (platform_file_valid(s->file)) {
        platform_file_close(s->file);
    }
    s->file = TFTP_INVALID_FILE;
    if (s->sock != TFTP_INVALID_SOCKET) {
        platform_socket_close(s->sock);
        s->sock = TFTP_INVALID_SOCKET;
    }
    free(s->ring);
    free(s->slot_len);
    free(s->slot_used);
    free(s->scratch);
    free(s->tx);
    s->ring = NULL;
    s->slot_len = NULL;
    s->slot_used = NULL;
    s->scratch = NULL;
    s->tx = NULL;
}

/* Sessions are never freed while handlers run: they are marked DONE or
 * FAILED and reaped at the end of the pump iteration. */
static void reap_sessions(tftp_server_t *srv)
{
    size_t i = 0;
    while (i < srv->n_sessions) {
        tftp_session_t *s = srv->sessions[i];
        if (s->state == TFTP_SESSION_DONE ||
            s->state == TFTP_SESSION_FAILED) {
            session_free_resources(s);
            free(s);
            srv->n_sessions--;
            if (i < srv->n_sessions) {
                srv->sessions[i] = srv->sessions[srv->n_sessions];
                srv->sessions[i]->slot = i;
            }
            srv->sessions[srv->n_sessions] = NULL;
            continue;
        }
        i++;
    }
}

static void session_fail(tftp_server_t *srv, tftp_session_t *s,
                         const char *msg)
{
    if (s->state == TFTP_SESSION_FAILED) {
        return; /* already reported */
    }
    tftp_log_verbose("session %s %s failed: %s", s->clientstr, s->filename,
                    msg);
    log_session_end(srv, s, "FAILED", msg);
    srv->n_failed++;
    s->state = TFTP_SESSION_FAILED;
}

static void session_done(tftp_server_t *srv, tftp_session_t *s)
{
    if (s->state == TFTP_SESSION_DONE) {
        return;
    }
    log_session_end(srv, s, "DONE", NULL);
    srv->n_completed++;
    s->state = TFTP_SESSION_DONE;
}

/* ------------------------------------------------------------------ */
/* send helpers                                                       */
/* ------------------------------------------------------------------ */

/* Sends the packet staged in sess->tx (len bytes). Congestion keeps the
 * packet staged (pending_tx) for a retry on the next tick. */
static void send_from_tx(tftp_server_t *srv, tftp_session_t *s, size_t len)
{
    int r;
    (void)srv;
    if (len == 0u || len > s->tx_cap) {
        return;
    }
    r = platform_sendto(s->sock, s->tx, len, &s->client, addr_len(&s->client));
    if (r > 0) {
        s->pending_tx = 0u;
        s->deadline_ms = now_ms() + s->timeout_ms;
        return;
    }
    if (r == 0) {
        s->send_deferrals++;
        s->pending_tx = (uint32_t)len;
        s->deadline_ms = now_ms() + 1u; /* retry soon */
        return;
    }
    /* permanent send failure (client went away and ICMP said so) */
    s->state = TFTP_SESSION_FAILED;
}

static void session_send_error(tftp_server_t *srv, tftp_session_t *s,
                               uint16_t code, const char *msg)
{
    size_t len = tftp_build_error(s->tx, s->tx_cap, code, msg);
    if (len > 0u) {
        send_from_tx(srv, s, len);
    }
}

/* Respond from the request listener (no session exists yet). */
static void listener_send_error(tftp_server_t *srv,
                                const struct sockaddr_storage *to,
                                uint16_t code, const char *msg)
{
    uint8_t buf[256];
    size_t len = tftp_build_error(buf, sizeof(buf), code, msg);
    if (len > 0u) {
        (void)platform_sendto(srv->listener, buf, len, to,
                              addr_len(to));
    }
}

static void stage_data_header(tftp_session_t *s, uint16_t wire)
{
    s->tx[0] = 0;
    s->tx[1] = (uint8_t)TFTP_OP_DATA;
    s->tx[2] = (uint8_t)(wire >> 8);
    s->tx[3] = (uint8_t)(wire & 0xFFu);
}

/* ------------------------------------------------------------------ */
/* RRQ send path                                                      */
/* ------------------------------------------------------------------ */

/* Produces the payload for logical block `b` into tx+4.
 * Returns payload length, or -1 on I/O error. */
static int64_t produce_block(tftp_session_t *s, uint64_t b)
{
    uint64_t off = (b - 1u) * (uint64_t)s->blksize;
    size_t want;
    if (off > s->file_size) {
        return -1;
    }
    want = (size_t)s->blksize;
    if (off + (uint64_t)want > s->file_size) {
        want = (size_t)(s->file_size - off);
    }
    if (want == 0u) {
        return 0; /* terminating empty DATA block */
    }
    if (s->mode == TFTP_MODE_OCTET) {
        size_t got = 0;
        if (platform_pread(s->file, s->tx + 4u, want, off, &got) != 0) {
            return -1;
        }
        return (int64_t)got;
    }
    /* netascii: stream raw bytes through the encoder until the block is
     * full or the file ends; the encoder queue carries bytes across block
     * boundaries (CR/LF and CR/NUL pairs may straddle packets) */
    {
        size_t filled = 0;
        while (filled < want && s->enc_raw_pos < s->raw_size) {
            size_t rlen = want;
            size_t got = 0;
            size_t out;
            if ((uint64_t)rlen > s->raw_size - s->enc_raw_pos) {
                rlen = (size_t)(s->raw_size - s->enc_raw_pos);
            }
            if (platform_pread(s->file, s->scratch, rlen, s->enc_raw_pos,
                               &got) != 0) {
                return -1;
            }
            if (got == 0u) {
                break;
            }
            out = tftp_netascii_encode(&s->enc, s->scratch, got,
                                       s->tx + 4u + filled, want - filled);
            /* advance only past what the encoder actually consumed */
            s->enc_raw_pos += (uint64_t)(got - s->enc.nleft);
            filled += out;
            if (out == 0u && s->enc.nleft == got) {
                break; /* defensive: cannot make progress */
            }
        }
        return (int64_t)filled;
    }
}

/* Sends the outstanding window for an RRQ; ends in WAIT_ACK. */
static void rrq_send_burst(tftp_server_t *srv, tftp_session_t *s)
{
    while (s->last_sent - s->last_acked < (uint64_t)s->window &&
           s->next_block <= s->total_blocks) {
        uint64_t b = s->next_block;
        int64_t plen;
        uint16_t wire = tftp_wire_block(b);

        plen = produce_block(s, b);
        if (plen < 0) {
            session_fail(srv, s, "file read error");
            return;
        }
        if (s->ring != NULL) {
            size_t slot = (size_t)(b % (uint64_t)s->nslots);
            memcpy(s->ring + slot * (size_t)s->blksize, s->tx + 4u,
                   (size_t)plen);
            s->slot_len[slot] = (uint16_t)plen;
            s->slot_used[slot] = 1u;
        }
        stage_data_header(s, wire);
        send_from_tx(srv, s, (size_t)plen + 4u);
        if (s->state == TFTP_SESSION_FAILED) {
            return;
        }
        if (s->pending_tx != 0u) {
            s->pending_rrq_block = b;
            return; /* Commit sent accounting only after the socket accepts it. */
        }
        s->next_block = b + 1u;
        s->last_sent = b;
        if (s->next_block <= s->total_blocks && srv->cfg.pacing_us > 0u) {
            platform_sleep_us(srv->cfg.pacing_us);
        }
    }
    s->state = TFTP_SESSION_WAIT_ACK;
}

static void rrq_retransmit(tftp_server_t *srv, tftp_session_t *s)
{
    uint64_t b;
    /* RFC 7440: retransmit the window starting after the last valid
     * cumulatively acknowledged block */
    for (b = s->retransmit_next ? s->retransmit_next : s->last_acked + 1u;
         b <= s->last_sent; b++) {
        uint16_t wire = tftp_wire_block(b);
        int64_t plen;
        if (s->ring != NULL) {
            size_t slot = (size_t)(b % (uint64_t)s->nslots);
            if (!s->slot_used[slot]) {
                continue; /* defensive: slot was consumed */
            }
            plen = (int64_t)s->slot_len[slot];
            memcpy(s->tx + 4u, s->ring + slot * (size_t)s->blksize,
                   (size_t)plen);
        } else {
            plen = produce_block(s, b);
        }
        if (plen < 0) {
            session_fail(srv, s, "retransmit read error");
            return;
        }
        stage_data_header(s, wire);
        send_from_tx(srv, s, (size_t)plen + 4u);
        if (s->pending_tx != 0u) {
            s->retransmit_next = b + 1u;
            return;
        }
        if (s->state == TFTP_SESSION_FAILED)
            return;
    }
    s->retransmit_next = 0;
    s->total_retrans++;
    tftp_log_verbose("RETRY   %s  %s  retransmit from block %llu",
                    s->clientstr, s->filename,
                    (unsigned long long)(s->last_acked + 1u));
    tftp_log_json("retransmit", s->clientstr, s->filename, direction_str(s),
                  NULL, 0, 0, 0, 0, 0, 0, 0, 0.0);
}

/* Resends the final DATA block (client missed it during linger). */
static void rrq_retransmit_final(tftp_server_t *srv, tftp_session_t *s)
{
    uint64_t b = s->total_blocks;
    uint16_t wire = tftp_wire_block(b);
    int64_t plen;
    if (s->ring != NULL) {
        size_t slot = (size_t)(b % (uint64_t)s->nslots);
        if (s->slot_used[slot]) {
            plen = (int64_t)s->slot_len[slot];
            memcpy(s->tx + 4u, s->ring + slot * (size_t)s->blksize,
                   (size_t)plen);
        } else {
            plen = produce_block(s, b);
        }
    } else {
        plen = produce_block(s, b);
    }
    if (plen < 0) {
        session_fail(srv, s, "retransmit read error");
        return;
    }
    stage_data_header(s, wire);
    send_from_tx(srv, s, (size_t)plen + 4u);
    if (s->state != TFTP_SESSION_FAILED) {
        s->total_retrans++;
        s->retries++;
    }
}

/* ------------------------------------------------------------------ */
/* WRQ receive path                                                   */
/* ------------------------------------------------------------------ */

static void wrq_ack_frontier(tftp_server_t *srv, tftp_session_t *s)
{
    size_t len = tftp_build_ack(s->tx, s->tx_cap,
                                tftp_wire_block(s->recv_frontier));
    if (len > 0u) {
        send_from_tx(srv, s, len);
    }
    if (s->state != TFTP_SESSION_FAILED && s->pending_tx == 0u) {
        s->ack_sent = s->recv_frontier;
    }
}

/* Flushes contiguous ring slots after the frontier advanced.
 * Returns: 1 when a final block (short DATA) was flushed, 0 otherwise,
 * -1 when the session failed. */
static int wrq_flush_contiguous(tftp_server_t *srv, tftp_session_t *s)
{
    for (;;) {
        uint64_t b = s->recv_frontier + 1u;
        size_t slot;
        size_t rlen;
        if (b > s->last_received) {
            break;
        }
        slot = (size_t)(b % (uint64_t)s->nslots);
        if (!s->slot_used[slot]) {
            break; /* gap: wait for the client to fill it */
        }
        rlen = s->slot_len[slot];
        if (s->mode == TFTP_MODE_OCTET) {
            if (platform_pwrite(s->file, s->ring + slot * (size_t)s->blksize,
                                rlen, (b - 1u) * (uint64_t)s->blksize) != 0) {
                session_fail(srv, s, "file write error");
                return -1;
            }
            s->write_offset += rlen;
        } else {
            size_t dlen = tftp_netascii_decode(
                &s->dec, s->ring + slot * (size_t)s->blksize, rlen,
                s->scratch, rlen + 1u);
            if (dlen > 0u) {
                if (platform_pwrite(s->file, s->scratch, dlen,
                                    s->write_offset) != 0) {
                    session_fail(srv, s, "file write error");
                    return -1;
                }
                s->write_offset += dlen;
            }
        }
        s->slot_used[slot] = 0u;
        s->slot_len[slot] = 0u;
        s->recv_frontier = b;
        if (fs_size_check(s->write_offset, srv->cfg.max_file_size) != FS_OK) {
            session_fail(srv, s, "upload exceeds --max-file-size");
            return -1;
        }
        if (rlen < (size_t)s->blksize) {
            return 1; /* short DATA block terminates the transfer */
        }
    }
    return 0;
}

/* Completes an upload: sync, atomic publish (no overwrite), final ACK. */
static void wrq_finish(tftp_server_t *srv, tftp_session_t *s)
{
    fs_status_t st;
    if (s->mode == TFTP_MODE_NETASCII) {
        uint8_t tail[2];
        size_t n = tftp_netascii_decode_flush(&s->dec, tail, sizeof(tail));
        if (n > 0u) {
            if (platform_pwrite(s->file, tail, n, s->write_offset) != 0) {
                session_fail(srv, s, "file write error");
                return;
            }
            s->write_offset += n;
        }
    }
    if (platform_fsync(s->file) != 0) {
        session_fail(srv, s, "sync failed");
        return;
    }
    st = fs_publish(&s->w, s->filename);
    /* publish can close the descriptor even when publication fails. Never
     * let a lingering session later close a reused descriptor. */
    s->file = s->w.file;
    if (st == FS_EXISTS) {
        session_fail(srv, s, "destination already exists");
        return;
    }
    if (st != FS_OK) {
        session_fail(srv, s, "publish failed");
        return;
    }
    s->w_active = 0; /* published; temp name is gone */
    wrq_ack_frontier(srv, s);
    if (s->state == TFTP_SESSION_FAILED) {
        return;
    }
    s->state = TFTP_SESSION_FINAL_LINGER;
    s->deadline_ms = now_ms() + s->timeout_ms;
    /* summary is logged when the linger expires (dup ACKs stay answered) */
}

static void wrq_store_and_advance(tftp_server_t *srv, tftp_session_t *s,
                                  uint64_t b, const uint8_t *payload,
                                  size_t n)
{
    size_t slot = (size_t)(b % (uint64_t)s->nslots);
    if (b > s->last_received) {
        s->last_received = b;
    }
    if (s->slot_used[slot]) {
        wrq_ack_frontier(srv, s); /* duplicate of a buffered block */
        return;
    }
    if ((b - 1u) * (uint64_t)s->blksize + (uint64_t)n >
        srv->cfg.max_file_size) {
        session_fail(srv, s, "upload exceeds --max-file-size");
        return;
    }
    memcpy(s->ring + slot * (size_t)s->blksize, payload, n);
    s->slot_len[slot] = (uint16_t)n;
    s->slot_used[slot] = 1u;
    if (b == s->recv_frontier + 1u) {
        int rc;
        /* Only the flush advances the acknowledged frontier. Advancing here
         * skips this slot and deadlocks a one-block receive window. */
        rc = wrq_flush_contiguous(srv, s);
        if (rc < 0) {
            return;
        }
        if (rc == 1) {
            wrq_finish(srv, s); /* final block was flushed */
            return;
        }
        if (s->recv_frontier - s->ack_sent >= (uint64_t)s->window) {
            wrq_ack_frontier(srv, s);
        }
    } else {
        /* out-of-order inside the window: ACK the frontier so the client
         * retransmits whatever is missing */
        wrq_ack_frontier(srv, s);
    }
}

static void wrq_on_data(tftp_server_t *srv, tftp_session_t *s,
                        const uint8_t *payload, size_t n, uint16_t wire)
{
    uint16_t f16 = tftp_wire_block(s->recv_frontier);
    uint16_t delta = tftp_seq_delta(wire, f16);

    if (n > (size_t)s->blksize) {
        session_send_error(srv, s, TFTP_ERROR_ILLEGAL,
                           "DATA exceeds negotiated blocksize");
        session_fail(srv, s, "oversized DATA from client");
        return;
    }
    if (delta == 0u) {
        /* duplicate of the frontier: re-acknowledge (covers a lost ACK and
         * retransmitted final DATA) */
        wrq_ack_frontier(srv, s);
        return;
    }
    if (s->state == TFTP_SESSION_FINAL_LINGER) {
        /* published already; anything beyond a duplicate final DATA is a
         * protocol violation */
        tftp_log_verbose("DROP    %s  DATA %u after final block",
                         s->clientstr, (unsigned)wire);
        return;
    }
    if (delta == 1u) {
        wrq_store_and_advance(srv, s, s->recv_frontier + 1u, payload, n);
        return;
    }
    if (delta <= (uint16_t)s->window) {
        wrq_store_and_advance(srv, s, s->recv_frontier + (uint64_t)delta,
                              payload, n);
        return;
    }
    if (delta > 32768u) {
        tftp_log_verbose("DROP    %s  stale DATA block %u", s->clientstr,
                         (unsigned)wire);
        return;
    }
    tftp_log_verbose("DROP    %s  DATA block %u outside window",
                    s->clientstr, (unsigned)wire);
}

/* ------------------------------------------------------------------ */
/* RRQ ack handling                                                   */
/* ------------------------------------------------------------------ */

static void session_on_ack(tftp_server_t *srv, tftp_session_t *s,
                           uint16_t wire)
{
    if (s->state == TFTP_SESSION_OACK_WAIT) {
        if (s->is_write) {
            /* after a WRQ OACK the client sends DATA #1, not ACK #0 */
            tftp_log_verbose("DROP    %s  unexpected ACK %u (WRQ)",
                             s->clientstr, (unsigned)wire);
            return;
        }
        if (wire != 0u) {
            tftp_log_verbose("DROP    %s  ACK %u during OACK wait",
                             s->clientstr, (unsigned)wire);
            return;
        }
        s->retries = 0u;
        s->state = TFTP_SESSION_SEND_WINDOW;
        rrq_send_burst(srv, s);
        return;
    }
    if (s->state == TFTP_SESSION_SEND_WINDOW ||
        s->state == TFTP_SESSION_WAIT_ACK) {
        uint16_t last16 = tftp_wire_block(s->last_acked);
        uint16_t delta = tftp_seq_delta(wire, last16);
        uint64_t outstanding = s->last_sent - s->last_acked;
        if (delta == 0u) {
            return; /* duplicate ACK; timer keeps running */
        }
        if ((uint64_t)delta <= outstanding) {
            s->last_acked += (uint64_t)delta;
            s->retries = 0u;
            if (!s->pending_tx)
                s->deadline_ms = now_ms() + s->timeout_ms;
            if (s->last_acked >= s->total_blocks) {
                session_done(srv, s);
                return;
            }
            if (s->pending_tx != 0u)
                return;
            if (s->last_acked < s->last_sent) {
                rrq_retransmit(srv, s);
                if (s->state == TFTP_SESSION_FAILED || s->pending_tx != 0u)
                    return;
            }
            s->state = TFTP_SESSION_SEND_WINDOW;
            rrq_send_burst(srv, s);
            return;
        }
        tftp_log_verbose("DROP    %s  ACK %u beyond sent window",
                         s->clientstr, (unsigned)wire);
        return;
    }
    if (s->state == TFTP_SESSION_FINAL_LINGER) {
        if (wire == tftp_wire_block(s->total_blocks)) {
            return; /* duplicate final ACK; linger continues */
        }
        /* the client likely missed the final DATA block: resend it */
        if (s->retries < srv->cfg.retries) {
            rrq_retransmit_final(srv, s);
        }
        return;
    }
}

/* ------------------------------------------------------------------ */
/* packet dispatch                                                    */
/* ------------------------------------------------------------------ */

static void session_on_packet(tftp_server_t *srv, tftp_session_t *s,
                              const uint8_t *buf, size_t len,
                              const struct sockaddr_storage *from)
{
    uint16_t op;

    if (s->state == TFTP_SESSION_DONE || s->state == TFTP_SESSION_FAILED) {
        return;
    }
    if (!platform_addr_equal(from, &s->client)) {
        if (platform_addr_ip_equal(from, &s->client) &&
            s->err5_sent < 8u) {
            /* same host, wrong transfer ID (RFC 1350: unknown TID) */
            listener_send_error(srv, from, TFTP_ERROR_UNKNOWN_TID,
                                "Unknown transfer ID");
            s->err5_sent++;
        }
        return;
    }
    if (len < 2u) {
        return;
    }
    op = (uint16_t)(((uint16_t)buf[0] << 8) | (uint16_t)buf[1]);

    switch (op) {
    case TFTP_OP_DATA: {
        uint16_t block;
        const uint8_t *payload;
        size_t n;
        if (tftp_parse_data(buf, len, &block, &payload, &n) != 0) {
            return;
        }
        s->deadline_ms = now_ms() + s->timeout_ms;
        if (s->state == TFTP_SESSION_OACK_WAIT) {
            if (!s->is_write) {
                tftp_log_verbose("DROP    %s  unexpected DATA during OACK "
                                 "wait",
                                 s->clientstr);
                return;
            }
            if (block != 1u) {
                return;
            }
            s->retries = 0u;
            s->state = TFTP_SESSION_RECV_WINDOW;
            wrq_on_data(srv, s, payload, n, block);
            return;
        }
        if (s->state == TFTP_SESSION_RECV_WINDOW) {
            wrq_on_data(srv, s, payload, n, block);
            return;
        }
        if (s->state == TFTP_SESSION_FINAL_LINGER) {
            if (s->is_write) {
                wrq_on_data(srv, s, payload, n, block);
            } else {
                tftp_log_verbose("DROP    %s  DATA during read linger",
                                 s->clientstr);
            }
            return;
        }
        tftp_log_verbose("DROP    %s  unexpected DATA (state %d)",
                         s->clientstr, (int)s->state);
        return;
    }
    case TFTP_OP_ACK: {
        uint16_t block;
        if (tftp_parse_ack(buf, len, &block) != 0) {
            return;
        }
        session_on_ack(srv, s, block);
        return;
    }
    case TFTP_OP_ERROR: {
        uint16_t code;
        char msg[128];
        char detail[192];
        if (tftp_parse_error(buf, len, &code, msg, sizeof(msg)) != 0) {
            return;
        }
        (void)snprintf(detail, sizeof(detail), "client aborted: ERROR %u %s",
                       (unsigned)code,
                       (msg[0] != '\0') ? msg : tftp_error_text(code));
        session_fail(srv, s, detail);
        return;
    }
    default:
        tftp_log_verbose("DROP    %s  opcode %u", s->clientstr,
                         (unsigned)op);
        return;
    }
}

/* ------------------------------------------------------------------ */
/* timers                                                             */
/* ------------------------------------------------------------------ */

static void session_tick(tftp_server_t *srv, tftp_session_t *s)
{
    if (s->state == TFTP_SESSION_DONE || s->state == TFTP_SESSION_FAILED) {
        return;
    }
    if (s->pending_tx != 0u) {
        /* retry the congested packet first (not counted as a retry) */
        size_t len = s->pending_tx;
        s->pending_tx = 0u;
        send_from_tx(srv, s, len);
        if (s->state != TFTP_SESSION_FAILED && s->pending_tx != 0u) {
            s->deadline_ms = now_ms() + 1u;
        }
        if (s->state == TFTP_SESSION_FAILED || s->pending_tx != 0u)
            return;
        if (s->retransmit_next) {
            rrq_retransmit(srv, s);
            if (s->state == TFTP_SESSION_FAILED || s->pending_tx != 0u)
                return;
            s->state = TFTP_SESSION_SEND_WINDOW;
            rrq_send_burst(srv, s);
        } else if (s->pending_rrq_block) {
            s->last_sent = s->pending_rrq_block;
            s->next_block = s->pending_rrq_block + 1u;
            s->pending_rrq_block = 0;
            rrq_send_burst(srv, s);
        }
        return;
    }
    switch (s->state) {
    case TFTP_SESSION_OACK_WAIT: {
        size_t len = tftp_build_oack(s->tx, s->tx_cap, &s->oack);
        if (len == 0u) {
            session_fail(srv, s, "OACK build failed");
            return;
        }
        send_from_tx(srv, s, len);
        if (s->state == TFTP_SESSION_FAILED || s->pending_tx != 0u) {
            return;
        }
        s->total_retrans++;
        s->retries++;
        tftp_log_verbose("RETRY   %s  OACK (%u/%u)", s->clientstr,
                         (unsigned)s->retries, (unsigned)srv->cfg.retries);
        tftp_log_json("retransmit", s->clientstr, s->filename,
                      direction_str(s), "oack", 0, 0, 0, 0, 0, 0, 0, 0.0);
        if (s->retries > srv->cfg.retries) {
            session_fail(srv, s, "client did not acknowledge OACK");
            return;
        }
        s->deadline_ms = now_ms() + s->timeout_ms;
        return;
    }
    case TFTP_SESSION_SEND_WINDOW:
    case TFTP_SESSION_WAIT_ACK: {
        if (s->is_write) {
            break; /* writes do not use these states */
        }
        if (s->last_sent == 0u) {
            /* nothing sent yet (congestion interrupted the first burst) */
            s->state = TFTP_SESSION_SEND_WINDOW;
            rrq_send_burst(srv, s);
            return;
        }
        rrq_retransmit(srv, s);
        if (s->state == TFTP_SESSION_FAILED || s->pending_tx != 0u) {
            return;
        }
        s->retries++;
        if (s->retries > srv->cfg.retries) {
            session_fail(srv, s, "retransmission limit reached");
            return;
        }
        s->deadline_ms = now_ms() + s->timeout_ms;
        return;
    }
    case TFTP_SESSION_RECV_WINDOW: {
        if (!s->is_write) {
            break;
        }
        wrq_ack_frontier(srv, s);
        if (s->state == TFTP_SESSION_FAILED || s->pending_tx != 0u) {
            return;
        }
        s->total_retrans++;
        s->retries++;
        tftp_log_verbose("RETRY   %s  ACK %llu (%u/%u)", s->clientstr,
                         (unsigned long long)s->recv_frontier,
                         (unsigned)s->retries, (unsigned)srv->cfg.retries);
        if (s->retries > srv->cfg.retries) {
            session_fail(srv, s, "client stopped sending data");
            return;
        }
        s->deadline_ms = now_ms() + s->timeout_ms;
        return;
    }
    case TFTP_SESSION_FINAL_LINGER:
        /* the final ACK made it through; stop lingering */
        session_done(srv, s);
        return;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* session creation                                                   */
/* ------------------------------------------------------------------ */

static void fill_oack(tftp_session_t *s, const tftp_request_t *req)
{
    tftp_oack_opts_t *o = &s->oack;
    memset(o, 0, sizeof(*o));
    if (req->have_blksize) {
        o->have_blksize = 1;
        o->blksize = s->blksize;
    }
    if (req->have_timeout) {
        o->have_timeout = 1;
        o->timeout = req->timeout;
    }
    if (req->have_window) {
        o->have_window = 1;
        o->window = s->window;
    }
    if (req->have_tsize) {
        o->have_tsize = 1;
        o->tsize = s->is_write ? req->tsize : s->file_size;
    }
}

/* Scans a netascii source file and returns its encoded (wire) size. */
static uint64_t netascii_encoded_size(tftp_file_t f, uint64_t raw)
{
    uint64_t total = 0;
    uint64_t pos = 0;
    uint8_t *buf = (uint8_t *)malloc(65536u);
    if (buf == NULL) {
        return raw; /* fall back to the raw size on OOM */
    }
    while (pos < raw) {
        size_t want = 65536u;
        size_t got = 0;
        if ((uint64_t)want > raw - pos) {
            want = (size_t)(raw - pos);
        }
        if (platform_pread(f, buf, want, pos, &got) != 0) {
            break;
        }
        if (got == 0u) {
            break;
        }
        pos += (uint64_t)got;
        total += (uint64_t)tftp_netascii_encoded_len(buf, got);
    }
    free(buf);
    return total;
}

static fs_status_t open_read_session_file(tftp_server_t *srv,
                                          tftp_session_t *s)
{
    fs_status_t st;
    uint64_t raw = 0;
    st = fs_open_read(srv->root, s->filename, &s->file, &raw);
    if (st != FS_OK) {
        return st;
    }
    if (s->mode == TFTP_MODE_NETASCII) {
        s->raw_size = raw;
        s->file_size = netascii_encoded_size(s->file, raw);
    } else {
        s->file_size = raw;
    }
    if (fs_size_check(s->file_size, srv->cfg.max_file_size) != FS_OK) {
        platform_file_close(s->file);
        s->file = TFTP_INVALID_FILE;
        return FS_TOO_BIG;
    }
    s->total_blocks = tftp_total_blocks(s->file_size, s->blksize);
    return FS_OK;
}

static void refuse_request(tftp_server_t *srv,
                           const struct sockaddr_storage *from,
                           fs_status_t st)
{
    switch (st) {
    case FS_EXISTS:
        listener_send_error(srv, from, TFTP_ERROR_EXISTS,
                            "File already exists");
        break;
    case FS_ACCESS:
    case FS_TRAVERSAL:
        listener_send_error(srv, from, TFTP_ERROR_ACCESS,
                            "Access violation");
        break;
    case FS_NO_SPACE:
    case FS_TOO_BIG:
        listener_send_error(srv, from, TFTP_ERROR_DISK_FULL,
                            "Disk full or allocation exceeded");
        break;
    case FS_NOT_FOUND:
        listener_send_error(srv, from, TFTP_ERROR_NOT_FOUND, "File not found");
        break;
    case FS_ISDIR:
        listener_send_error(srv, from, TFTP_ERROR_NOT_FOUND, "Is a directory");
        break;
    case FS_NOTREG:
        listener_send_error(srv, from, TFTP_ERROR_NOT_FOUND,
                            "Not a regular file");
        break;
    case FS_BAD_PATH:
        listener_send_error(srv, from, TFTP_ERROR_ILLEGAL,
                            "Illegal filename");
        break;
    default:
        listener_send_error(srv, from, TFTP_ERROR_ILLEGAL, "I/O error");
        break;
    }
}

/* returns 0 when the session was created and added to the table */
static int session_create(tftp_server_t *srv, const tftp_request_t *req,
                          const struct sockaddr_storage *from,
                          const struct sockaddr_storage *dst)
{
    tftp_session_t *s;
    struct sockaddr_storage bind_addr;
    tftp_socklen_t bind_len;
    uint32_t i;
    int have_opts;
    size_t pktlen = 0u;
    fs_status_t fst;

    if (srv->n_sessions >= (size_t)srv->cfg.max_clients) {
        tftp_log_verbose("DROP    request while session table is full");
        return -1;
    }
    /* per-client cap so nobody can monopolize the server */
    {
        uint32_t per_client = 0;
        for (i = 0; i < srv->n_sessions; i++) {
            if (platform_addr_ip_equal(&srv->sessions[i]->client, from)) {
                per_client++;
            }
        }
        if (per_client >= TFTP_MAX_SESSIONS_PER_CLIENT) {
            tftp_log_verbose("DROP    too many concurrent transfers from "
                             "one client");
            return -1;
        }
    }
    /* duplicate initial request: the existing session for this transfer ID
     * answers via its own retransmissions; never spawn a second session */
    for (i = 0; i < srv->n_sessions; i++) {
        if (platform_addr_equal(&srv->sessions[i]->client, from)) {
            tftp_log_verbose("DROP    duplicate request for an existing "
                             "transfer");
            return -1;
        }
    }

    if (req->opcode == TFTP_OP_WRQ) {
        if (!srv->cfg.allow_write) {
            listener_send_error(srv, from, TFTP_ERROR_ACCESS,
                                "Write access is disabled");
            return -1;
        }
        if (req->have_tsize &&
            fs_size_check(req->tsize, srv->cfg.max_file_size) != FS_OK) {
            listener_send_error(srv, from, TFTP_ERROR_OPTION_REJECT,
                                "tsize exceeds server limit");
            return -1;
        }
    }

    s = (tftp_session_t *)calloc(1u, sizeof(*s));
    if (s == NULL) {
        return -1;
    }
    s->sock = TFTP_INVALID_SOCKET;
    s->file = TFTP_INVALID_FILE;
    s->w.parent = TFTP_INVALID_DIR;
    s->w.file = TFTP_INVALID_FILE;
    s->state = TFTP_SESSION_REQUEST;
    s->is_write = (req->opcode == TFTP_OP_WRQ) ? 1 : 0;
    s->mode = req->mode;
    memcpy(s->filename, req->filename, strlen(req->filename) + 1u);
    tftp_format_client(from, s->clientstr, sizeof(s->clientstr));
    s->client = *from;
    s->started_ms = now_ms();

    /* negotiate: never exceed the client's request or our ceilings */
    s->blksize = req->have_blksize ? req->blksize : TFTP_DEFAULT_BLKSIZE;
    if (s->blksize > srv->cfg.max_blksize) {
        s->blksize = srv->cfg.max_blksize;
    }
    s->window = req->have_window ? req->window : 1u;
    if (s->window > srv->cfg.max_window) {
        s->window = srv->cfg.max_window;
    }
    if (s->window > TFTP_WINDOW_HARD_MAX) {
        s->window = TFTP_WINDOW_HARD_MAX;
    }
    /* keep the ring within the per-session bound */
    while ((uint64_t)s->window * (uint64_t)s->blksize >
               (uint64_t)TFTP_RING_CAP_BYTES &&
           s->window > 1u) {
        s->window /= 2u;
    }
    s->timeout_ms =
        (req->have_timeout ? req->timeout : srv->cfg.timeout) * 1000u;

    /* open the source file (RRQ) or create the temp file (WRQ) */
    if (s->is_write) {
        fst = fs_open_write(srv->wroot, s->filename, &s->w);
        if (fst != FS_OK) {
            free(s);
            refuse_request(srv, from, fst);
            return -1;
        }
        s->w_active = 1;
        s->file = s->w.file;
    } else {
        fst = open_read_session_file(srv, s);
        if (fst != FS_OK) {
            free(s);
            refuse_request(srv, from, fst);
            return -1;
        }
        s->next_block = 1u;
    }

    /* transfer socket: same family as the request; when the OS told us the
     * local destination address, bind the transfer socket to it */
    {
        int family = srv->listen_family;
        if (dst != NULL &&
            (dst->ss_family == AF_INET || dst->ss_family == AF_INET6)) {
            family = dst->ss_family;
        }
        s->sock = platform_socket_udp(family);
        if (s->sock == TFTP_INVALID_SOCKET) {
            goto socket_fail;
        }
        memset(&bind_addr, 0, sizeof(bind_addr));
        bind_addr.ss_family = AF_UNSPEC;
        if (dst != NULL &&
            (dst->ss_family == AF_INET || dst->ss_family == AF_INET6)) {
            bind_addr = *dst;
            if (bind_addr.ss_family == AF_INET) {
                ((struct sockaddr_in *)(void *)&bind_addr)->sin_port = 0;
            } else {
                ((struct sockaddr_in6 *)(void *)&bind_addr)->sin6_port = 0;
            }
            bind_len = addr_len(&bind_addr);
            if (platform_socket_bind(s->sock, &bind_addr, bind_len) != 0) {
                bind_addr.ss_family = AF_UNSPEC; /* fall through */
            }
        }
        if (bind_addr.ss_family == AF_UNSPEC) {
            /* fall back to the listener's address (or wildcard) */
            if (srv->listen_addr.ss_family == AF_INET) {
                struct sockaddr_in *v4 = (struct sockaddr_in *)(void
                    *)&bind_addr;
                memset(v4, 0, sizeof(*v4));
                v4->sin_family = AF_INET;
                v4->sin_addr =
                    ((struct sockaddr_in *)&srv->listen_addr)->sin_addr;
                v4->sin_port = 0;
                bind_len = (tftp_socklen_t)sizeof(*v4);
            } else {
                struct sockaddr_in6 *v6 =
                    (struct sockaddr_in6 *)(void *)&bind_addr;
                memset(v6, 0, sizeof(*v6));
                v6->sin6_family = AF_INET6;
                v6->sin6_addr =
                    ((struct sockaddr_in6 *)&srv->listen_addr)->sin6_addr;
                v6->sin6_port = 0;
                bind_len = (tftp_socklen_t)sizeof(*v6);
            }
            if (platform_socket_bind(s->sock, &bind_addr, bind_len) != 0) {
                goto socket_fail;
            }
        }
        if (platform_socket_set_nonblock(s->sock) != 0) {
            goto socket_fail;
        }
    }

    /* bounded buffers: one staging packet + (optional) ring + scratch */
    s->tx_cap = (uint32_t)s->blksize + 64u;
    if (s->tx_cap < 576u) {
        s->tx_cap = 576u; /* room for a full OACK even at minimum blksize */
    }
    s->tx = (uint8_t *)malloc(s->tx_cap);
    s->nslots = s->window;
    if (s->is_write || s->mode == TFTP_MODE_NETASCII) {
        s->ring = (uint8_t *)malloc((size_t)s->window * (size_t)s->blksize);
        s->slot_len = (uint16_t *)calloc(s->nslots, sizeof(uint16_t));
        s->slot_used = (uint8_t *)calloc(s->nslots, 1u);
        s->scratch = (uint8_t *)malloc((size_t)s->blksize + 2u);
        if (s->ring == NULL || s->slot_len == NULL || s->slot_used == NULL ||
            s->scratch == NULL) {
            goto alloc_fail;
        }
    }
    if (s->tx == NULL) {
        goto alloc_fail;
    }

    fill_oack(s, req);
    have_opts = (s->oack.have_blksize || s->oack.have_timeout ||
                 s->oack.have_window || s->oack.have_tsize);
    if (have_opts) {
        pktlen = tftp_build_oack(s->tx, s->tx_cap, &s->oack);
        if (pktlen == 0u) {
            goto alloc_fail;
        }
    } else if (s->is_write) {
        pktlen = tftp_build_ack(s->tx, s->tx_cap, 0);
    }

    /* admit the session */
    s->slot = srv->n_sessions;
    srv->sessions[srv->n_sessions] = s;
    srv->n_sessions++;

    /* initial packet (RFC 2347: OACK only when options were requested) */
    if (have_opts) {
        s->state = TFTP_SESSION_OACK_WAIT;
        s->deadline_ms = now_ms() + s->timeout_ms;
        send_from_tx(srv, s, pktlen);
    } else if (s->is_write) {
        s->state = TFTP_SESSION_RECV_WINDOW;
        s->deadline_ms = now_ms() + s->timeout_ms;
        send_from_tx(srv, s, pktlen);
    } else {
        s->state = TFTP_SESSION_SEND_WINDOW;
        rrq_send_burst(srv, s);
    }
    if (s->state == TFTP_SESSION_FAILED) {
        session_fail(srv, s, "send failed");
        return -1; /* reaped at the end of the pump iteration */
    }

    {
        const char *mode =
            (s->mode == TFTP_MODE_NETASCII) ? "netascii" : "octet";
        tftp_log_summary("%-6s %s  %s  %s  blksize=%u window=%u",
                         s->is_write ? "WRQ" : "RRQ", s->clientstr,
                         s->filename, mode, (unsigned)s->blksize,
                         (unsigned)s->window);
        tftp_log_json("session", s->clientstr, s->filename, direction_str(s),
                      mode, 1, s->file_size, 0, 0, 0, 0, 0, 0.0);
    }
    return 0;

alloc_fail:
    refuse_request(srv, from, FS_IO);
    session_free_resources(s);
    free(s);
    return -1;

socket_fail:
    refuse_request(srv, from, FS_IO);
    tftp_log_error("cannot set up transfer socket for %s", s->clientstr);
    session_free_resources(s);
    free(s);
    return -1;
}

/* ------------------------------------------------------------------ */
/* listener                                                           */
/* ------------------------------------------------------------------ */

void tftp_server_handle_request(tftp_server_t *srv, const uint8_t *buf,
                                size_t len,
                                const struct sockaddr_storage *from_raw,
                                const struct sockaddr_storage *dst)
{
    struct sockaddr_storage from = *from_raw;
    tftp_request_t req;
    tftp_parse_status_t st;
    uint16_t op;
    size_t i;

    platform_addr_normalize(&from);

    if (srv->cfg.acl_count > 0u) {
        int allowed = 0;
        for (i = 0; i < srv->cfg.acl_count; i++) {
            if (platform_cidr_contains(&srv->cfg.acl[i].net,
                                       srv->cfg.acl[i].prefix, &from)) {
                allowed = 1;
                break;
            }
        }
        if (!allowed) {
            char cs[96];
            tftp_format_client(&from, cs, sizeof(cs));
            tftp_log_verbose("DENY    %s  not in --allow-client", cs);
            listener_send_error(srv, &from, TFTP_ERROR_ACCESS,
                                "Access violation");
            return;
        }
    }

    if (len < 2u || len > TFTP_MAX_REQUEST_PACKET) {
        tftp_log_verbose("DROP    malformed request length %lu",
                         (unsigned long)len);
        return;
    }
    op = (uint16_t)(((uint16_t)buf[0] << 8) | (uint16_t)buf[1]);
    if (op != TFTP_OP_RRQ && op != TFTP_OP_WRQ) {
        /* RFC 1350: only RRQ/WRQ belong on the request transfer ID */
        tftp_log_verbose("DROP    opcode %u on request port", (unsigned)op);
        return;
    }

    st = tftp_parse_request(buf, len, &req);
    if (st != TFTP_PARSE_OK) {
        char cs[96];
        tftp_format_client(&from, cs, sizeof(cs));
        tftp_log_verbose("REJECT %s  %s", cs, tftp_parse_status_text(st));
        switch (st) {
        case TFTP_PARSE_BAD_VALUE:
            listener_send_error(srv, &from, TFTP_ERROR_OPTION_REJECT,
                                "Option value rejected");
            break;
        case TFTP_PARSE_TOO_LONG:
            listener_send_error(srv, &from, TFTP_ERROR_ILLEGAL,
                                "Filename too long");
            break;
        case TFTP_PARSE_BAD_MODE:
            listener_send_error(srv, &from, TFTP_ERROR_ILLEGAL,
                                "Unsupported transfer mode");
            break;
        default:
            listener_send_error(srv, &from, TFTP_ERROR_ILLEGAL,
                                tftp_parse_status_text(st));
            break;
        }
        return;
    }

    (void)session_create(srv, &req, &from, dst);
}

/* ------------------------------------------------------------------ */
/* event loop                                                         */
/* ------------------------------------------------------------------ */

#define TFTP_MAX_DRAIN 32u

static void drain_session_socket(tftp_server_t *srv, tftp_session_t *s)
{
    uint32_t drained = 0;
    while (drained < TFTP_MAX_DRAIN) {
        /* DATA is larger than a request. One extra payload byte also makes
         * a truncated oversized datagram fail the negotiated-size check. */
        uint8_t buf[TFTP_MAX_BLKSIZE_WIRE + 5u];
        struct sockaddr_storage from;
        tftp_socklen_t fromlen = (tftp_socklen_t)sizeof(from);
        int nread;
        memset(&from, 0, sizeof(from));
        nread = platform_recvfrom(s->sock, buf, sizeof(buf), &from, &fromlen,
                                  NULL);
        if (nread <= 0) {
            break;
        }
        drained++;
        session_on_packet(srv, s, buf, (size_t)nread, &from);
        if (s->state == TFTP_SESSION_DONE ||
            s->state == TFTP_SESSION_FAILED) {
            break; /* reaped later; stop touching this session */
        }
    }
}

void tftp_server_pump(tftp_server_t *srv, int timeout_ms)
{
    tftp_pollfd_t *fds;
    size_t n = srv->n_sessions + 1u;
    size_t i;
    int poll_timeout = (timeout_ms < 0) ? 0 : timeout_ms;
    uint64_t now;
    int listener_ready = 0;

    fds = (tftp_pollfd_t *)malloc(n * sizeof(tftp_pollfd_t));
    if (fds == NULL) {
        return;
    }
    now = now_ms();
    fds[0].fd = srv->listener;
    fds[0].events = (short)TFTP_POLLIN;
    fds[0].revents = 0;
    for (i = 0; i < srv->n_sessions; i++) {
        tftp_session_t *s = srv->sessions[i];
        uint64_t delta = 0;
        fds[i + 1u].fd = s->sock;
        fds[i + 1u].events = (short)TFTP_POLLIN;
        fds[i + 1u].revents = 0;
        if (s->deadline_ms > now) {
            delta = s->deadline_ms - now;
        }
        if ((uint64_t)poll_timeout > delta) {
            poll_timeout = (delta > 1000u) ? 1000 : (int)delta;
        }
    }

    if (platform_poll(fds, n, poll_timeout) < 0) {
        free(fds);
        return;
    }

    /* session sockets first: requests handled later cannot disturb the
     * fd<->session mapping that was polled */
    for (i = 0; i < srv->n_sessions; i++) {
        tftp_session_t *s = srv->sessions[i];
        if ((fds[i + 1u].revents & (short)TFTP_POLLIN) != 0 &&
            s->sock != TFTP_INVALID_SOCKET) {
            drain_session_socket(srv, s);
        }
    }

    if ((fds[0].revents & (short)TFTP_POLLIN) != 0) {
        uint32_t drained = 0;
        while (drained < TFTP_MAX_DRAIN) {
            uint8_t buf[TFTP_MAX_REQUEST_PACKET];
            struct sockaddr_storage from;
            struct sockaddr_storage dst;
            tftp_socklen_t fromlen = (tftp_socklen_t)sizeof(from);
            int nread;
            memset(&from, 0, sizeof(from));
            memset(&dst, 0, sizeof(dst));
            nread = platform_recvfrom(srv->listener, buf, sizeof(buf), &from,
                                      &fromlen, &dst);
            if (nread <= 0) {
                break;
            }
            drained++;
            tftp_server_handle_request(srv, buf, (size_t)nread, &from, &dst);
        }
        listener_ready = 1;
    }
    (void)listener_ready;

    /* timers */
    now = now_ms();
    for (i = 0; i < srv->n_sessions; i++) {
        tftp_session_t *s = srv->sessions[i];
        if (now >= s->deadline_ms) {
            session_tick(srv, s);
        }
    }

    reap_sessions(srv);
    free(fds);
}

int tftp_server_run(tftp_server_t *srv, const volatile int *stop)
{
    if (srv == NULL || srv->listener == TFTP_INVALID_SOCKET) {
        return -1;
    }
    while ((stop == NULL) || (*stop == 0)) {
        tftp_server_pump(srv, 50);
    }
    tftp_log_verbose("shutting down: %lu active transfer(s)",
                     (unsigned long)srv->n_sessions);
    return 0;
}

/* ------------------------------------------------------------------ */
/* setup / teardown                                                   */
/* ------------------------------------------------------------------ */

static void v6_dualstack(tftp_socket_t s)
{
#ifdef IPV6_V6ONLY
    int zero = 0;
    (void)setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&zero,
                     sizeof(zero));
#else
    (void)s;
#endif
}

tftp_server_t *tftp_server_new(const tftp_server_config_t *cfg, char *err,
                               size_t errcap)
{
    tftp_server_t *srv;
    err[0] = '\0';

    if (cfg->port == 0u) {
        (void)snprintf(err, errcap, "port must be 1..65535");
        return NULL;
    }
    if (cfg->max_blksize < TFTP_MIN_BLKSIZE ||
        cfg->max_blksize > TFTP_MAX_BLKSIZE_WIRE) {
        (void)snprintf(err, errcap, "--max-blksize must be %u..%u",
                       (unsigned)TFTP_MIN_BLKSIZE,
                       (unsigned)TFTP_MAX_BLKSIZE_WIRE);
        return NULL;
    }
    if (cfg->max_window < 1u || cfg->max_window > TFTP_WINDOW_HARD_MAX) {
        (void)snprintf(err, errcap, "--max-window must be 1..%u",
                       (unsigned)TFTP_WINDOW_HARD_MAX);
        return NULL;
    }
    if (cfg->timeout < TFTP_MIN_TIMEOUT || cfg->timeout > TFTP_MAX_TIMEOUT) {
        (void)snprintf(err, errcap, "--timeout must be %u..%u seconds",
                       (unsigned)TFTP_MIN_TIMEOUT,
                       (unsigned)TFTP_MAX_TIMEOUT);
        return NULL;
    }
    if (cfg->retries > 255u) {
        (void)snprintf(err, errcap, "--retries must be 0..255");
        return NULL;
    }
    if (cfg->max_clients < 1u || cfg->max_clients > TFTP_MAX_SESSIONS_ABS) {
        (void)snprintf(err, errcap, "--max-clients must be 1..%u",
                       (unsigned)TFTP_MAX_SESSIONS_ABS);
        return NULL;
    }
    if (cfg->max_file_size == 0u) {
        (void)snprintf(err, errcap, "--max-file-size must be at least 1");
        return NULL;
    }
    if (cfg->bind[0] == '\0') {
        (void)snprintf(err, errcap, "bind address is required");
        return NULL;
    }
    if (cfg->root[0] == '\0') {
        (void)snprintf(err, errcap, "--root is required");
        return NULL;
    }
    if (cfg->allow_write && cfg->write_root[0] == '\0') {
        (void)snprintf(err, errcap,
                       "--write-root is required when --allow-write is set");
        return NULL;
    }

    srv = (tftp_server_t *)calloc(1u, sizeof(*srv));
    if (srv == NULL) {
        (void)snprintf(err, errcap, "out of memory");
        return NULL;
    }
    srv->cfg = *cfg;
    srv->listener = TFTP_INVALID_SOCKET;

    if (fs_root_open(cfg->root, &srv->root, err, errcap) != 0) {
        free(srv);
        return NULL;
    }
    if (cfg->allow_write) {
        if (fs_root_open(cfg->write_root, &srv->wroot, err, errcap) != 0) {
            fs_root_close(srv->root);
            free(srv);
            return NULL;
        }
    }
    srv->sessions = (tftp_session_t **)calloc((size_t)cfg->max_clients,
                                              sizeof(tftp_session_t *));
    if (srv->sessions == NULL) {
        (void)snprintf(err, errcap, "out of memory");
        fs_root_close(srv->root);
        fs_root_close(srv->wroot);
        free(srv);
        return NULL;
    }
    return srv;
}

int tftp_server_bind(tftp_server_t *srv, char *err, size_t errcap)
{
    struct sockaddr_storage addr;
    tftp_socklen_t alen;
    int bind_failed;
    err[0] = '\0';

    if (platform_parse_ip(srv->cfg.bind, &addr) != 0) {
        (void)snprintf(err, errcap, "invalid bind address: %s",
                       srv->cfg.bind);
        return -1;
    }
    srv->listen_family = addr.ss_family;
    if (addr.ss_family == AF_INET) {
        ((struct sockaddr_in *)&addr)->sin_port = htons(srv->cfg.port);
    } else {
        ((struct sockaddr_in6 *)&addr)->sin6_port = htons(srv->cfg.port);
    }
    srv->listener = platform_socket_udp(addr.ss_family);
    if (srv->listener == TFTP_INVALID_SOCKET) {
        (void)snprintf(err, errcap,
                       "cannot create UDP socket (address family %s "
                       "unsupported?)",
                       (addr.ss_family == AF_INET6) ? "IPv6" : "IPv4");
        return -1;
    }
    if (addr.ss_family == AF_INET6) {
        /* wildcard "::" should also accept IPv4 clients when possible */
        const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)&addr;
        if (IN6_IS_ADDR_UNSPECIFIED(&v6->sin6_addr)) {
            v6_dualstack(srv->listener);
        }
    }
    platform_socket_set_pktinfo(srv->listener, addr.ss_family);
    bind_failed = platform_socket_bind(
        srv->listener, &addr,
        (tftp_socklen_t)((addr.ss_family == AF_INET)
                             ? (tftp_socklen_t)sizeof(struct sockaddr_in)
                             : (tftp_socklen_t)sizeof(struct sockaddr_in6)));
    if (bind_failed != 0) {
#if defined(_WIN32)
        int e = (int)WSAGetLastError();
        if (e == WSAEACCES) {
            (void)snprintf(err, errcap,
                           "bind %s:%u failed: access denied (the port is "
                           "privileged or reserved; try --port >1024)",
                           srv->cfg.bind, (unsigned)srv->cfg.port);
        } else if (e == WSAEADDRINUSE) {
            (void)snprintf(err, errcap,
                           "bind %s:%u failed: address already in use",
                           srv->cfg.bind, (unsigned)srv->cfg.port);
        } else {
            (void)snprintf(err, errcap, "bind %s:%u failed (error %d)",
                           srv->cfg.bind, (unsigned)srv->cfg.port, e);
        }
#else
        int e = errno;
        if (e == EACCES || e == EPERM) {
            (void)snprintf(err, errcap,
                           "bind %s:%u failed: permission denied (port %u is "
                           "privileged on this OS; try --port >1024 or grant "
                           "the capability)",
                           srv->cfg.bind, (unsigned)srv->cfg.port,
                           (unsigned)srv->cfg.port);
        } else if (e == EADDRINUSE) {
            (void)snprintf(err, errcap,
                           "bind %s:%u failed: address already in use",
                           srv->cfg.bind, (unsigned)srv->cfg.port);
        } else if (e == EADDRNOTAVAIL) {
            (void)snprintf(err, errcap,
                           "bind %s:%u failed: address not available on this "
                           "host",
                           srv->cfg.bind, (unsigned)srv->cfg.port);
        } else {
            (void)snprintf(err, errcap, "bind %s:%u failed: %s",
                           srv->cfg.bind, (unsigned)srv->cfg.port,
                           strerror(e));
        }
#endif
        platform_socket_close(srv->listener);
        srv->listener = TFTP_INVALID_SOCKET;
        return -1;
    }
    if (platform_socket_set_nonblock(srv->listener) != 0) {
        (void)snprintf(err, errcap, "cannot set the listener nonblocking");
        platform_socket_close(srv->listener);
        srv->listener = TFTP_INVALID_SOCKET;
        return -1;
    }
    alen = (tftp_socklen_t)sizeof(srv->listen_addr);
    if (platform_socket_local(srv->listener, &srv->listen_addr, &alen) != 0) {
        (void)snprintf(err, errcap, "getsockname failed");
        platform_socket_close(srv->listener);
        srv->listener = TFTP_INVALID_SOCKET;
        return -1;
    }
    srv->listen_port = platform_addr_port(&srv->listen_addr);
    {
        char ipstr[64];
        (void)platform_addr_str(&srv->listen_addr, ipstr, sizeof(ipstr));
        if (srv->listen_addr.ss_family == AF_INET6) {
            (void)snprintf(srv->listenstr, sizeof(srv->listenstr), "[%s]:%u",
                           ipstr, (unsigned)srv->listen_port);
        } else {
            (void)snprintf(srv->listenstr, sizeof(srv->listenstr), "%s:%u",
                           ipstr, (unsigned)srv->listen_port);
        }
    }
    tftp_log_summary("LISTEN %s  %s  root=%s", srv->listenstr,
                     srv->cfg.allow_write ? "read-write" : "read-only",
                     srv->cfg.root);
    tftp_log_json("listen", srv->listenstr, NULL, NULL,
                  srv->cfg.allow_write ? "read-write" : "read-only", 0, 0, 0,
                  0, 0, 0, 0, 0.0);
    return 0;
}

void tftp_server_free(tftp_server_t *srv)
{
    if (srv == NULL) {
        return;
    }
    while (srv->n_sessions > 0u) {
        tftp_session_t *s = srv->sessions[srv->n_sessions - 1u];
        session_free_resources(s);
        free(s);
        srv->n_sessions--;
    }
    free(srv->sessions);
    if (srv->listener != TFTP_INVALID_SOCKET) {
        platform_socket_close(srv->listener);
        srv->listener = TFTP_INVALID_SOCKET;
    }
    fs_root_close(srv->root);
    fs_root_close(srv->wroot);
    free(srv);
}

/* ------------------------------------------------------------------ */
/* accessors (used by the test suites)                                */
/* ------------------------------------------------------------------ */

size_t tftp_server_session_count(const tftp_server_t *srv)
{
    return srv->n_sessions;
}

tftp_session_t *tftp_server_session_at(tftp_server_t *srv, size_t index)
{
    if (index >= srv->n_sessions) {
        return NULL;
    }
    return srv->sessions[index];
}

tftp_session_state_t tftp_session_state(const tftp_session_t *s)
{
    return s->state;
}

tftp_socket_t tftp_session_socket(const tftp_session_t *s)
{
    return s->sock;
}

uint32_t tftp_session_blksize(const tftp_session_t *s)
{
    return s->blksize;
}

uint32_t tftp_session_window(const tftp_session_t *s)
{
    return s->window;
}

int tftp_session_is_write(const tftp_session_t *s)
{
    return s->is_write;
}

const char *tftp_session_filename(const tftp_session_t *s)
{
    return s->filename;
}

const struct sockaddr_storage *tftp_session_client(const tftp_session_t *s)
{
    return &s->client;
}
