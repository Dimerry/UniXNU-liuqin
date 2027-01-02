/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Userland FPC1020 Touch ID bridge for sheng macOS.
 * Built as part of the fingerprint runtime addon and linked into
 * sheng-biometricd; also host-compiled with stub headers by tests. */
#include "sheng_fpc_bridge.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <os/log.h>
#include <sys/ioctl.h>
#include <sys/kern_control.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sys_domain.h>
#include <time.h>
#include <unistd.h>

#include "ShengFingerprint.h"
#include "FingerprintDb.h"
#include "FingerprintPolicy.h"
#include "FingerprintBio.h"

#define BLOG(fmt, ...) os_log_error(OS_LOG_DEFAULT, "sheng-fpc: " fmt, ##__VA_ARGS__)

#define SHENG_FPC_DB_DIR        "/var/db/sheng-fp"
#define SHENG_FPC_DB_PATH       "/var/db/sheng-fp/db.bin"
#define SHENG_FPC_GK_SECRET     "/var/db/sheng-fp/gk_secret.bin"
#define SHENG_FPC_GK_HANDLE     "/var/db/sheng-fp/gk_handle.bin"
#define SHENG_FPC_DEFAULT_GID   1u

/* Verified fpcsheng.mbn bio/db_blob/hw_auth command IDs. */
#define FPC_BIO_CMD_GET_INDICES   8u
#define FPC_BIO_CMD_LOAD_EMPTY_DB 7u
#define FPC_BIO_CMD_SET_ACTIVE_GROUP 10u
#define FPC_BIO_CMD_LOAD_INSTANCE_DATA 19u
#define FPC_BIO_CMD_SET_GID       20u
#define FPC_DB_CMD_TRANSFER_START 14u
#define FPC_DB_CMD_TRANSFER_CANCEL 15u
#define FPC_DB_CMD_READ_CHUNK     16u
#define FPC_DB_CMD_WRITE_CHUNK    17u
#define FPC_HW_AUTH_TARGET        3u
#define FPC_HW_AUTH_CMD_GET_CHAL  2u
#define FPC_HW_AUTH_CMD_SET_HAT   3u
#define FPC_HW_AUTH_CMD_SET_KEY   5u

#define FPC_KM_CMD_GET_AUTH_KEY   0x00000205u
#define FPC_KM_CMD_GK_ENROLL      0x00021001u
#define FPC_KM_CMD_GK_VERIFY      0x00021002u
#define FPC_KM_AUTH_TYPE_FP       2u
#define FPC_GK_MACOS_UID          (0x60000000u | 501u) /* liuqin keymaster Gatekeeper requires native UID 0x40000000..0x7fffffff */

_Static_assert(SHENG_FPC_ACM_MAX_CTX == SHENG_FP_ACM_MAX_CTX,
               "bridge ACM context buffer must match kernel request");

static uint64_t fpc_monotonic_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u;
}

/* Raw TA frame: 4-byte payload length + payload. Response: int32 status + length + payload. */
static int fpc_fp_send_ta(int fd, uint8_t *payload, uint32_t payload_len, int32_t *ta_status_out)
{
    if (payload_len < SHENG_FP_CTL_MIN_CMD_BYTES || payload_len > SHENG_FP_CTL_MAX_CMD_BYTES) {
        return -1;
    }
    const size_t req_len = SHENG_FP_CTL_REQ_HDR_BYTES + (size_t)payload_len;
    const size_t rsp_cap = SHENG_FP_CTL_RSP_HDR_BYTES + (size_t)payload_len;
    uint8_t *req = (uint8_t *)malloc(req_len);
    uint8_t *rsp = (uint8_t *)malloc(rsp_cap);
    if (!req || !rsp) {
        free(req);
        free(rsp);
        return -1;
    }
    sheng_fp_put_le32(req, payload_len);
    memcpy(req + SHENG_FP_CTL_REQ_HDR_BYTES, payload, payload_len);
    ssize_t sent = send(fd, req, req_len, 0);
    if (sent != (ssize_t)req_len) {
        BLOG("ta send len=%u failed sent=%zd errno=%d", payload_len, sent, errno);
        free(req);
        free(rsp);
        return -1;
    }
    ssize_t recvd = recv(fd, rsp, rsp_cap, 0);
    int32_t ta_status = -1;
    uint32_t rsp_payload_len = 0;
    int ok = 0;
    if (recvd >= (ssize_t)SHENG_FP_CTL_RSP_HDR_BYTES &&
        sheng_fp_ctl_parse_rsp_hdr(rsp, (size_t)recvd, &ta_status, &rsp_payload_len) == 0 &&
        rsp_payload_len <= payload_len) {
        memcpy(payload, rsp + SHENG_FP_CTL_RSP_HDR_BYTES, rsp_payload_len);
        if (ta_status_out) *ta_status_out = ta_status;
        ok = 1;
    } else {
        BLOG("ta recv len=%u recvd=%zd parse failed errno=%d", payload_len, recvd, errno);
    }
    free(req);
    free(rsp);
    return ok ? 0 : -1;
}

static int fpc_ta_cmd(int fd, uint32_t target, uint32_t cmd, uint8_t *buf, uint32_t size,
                      int32_t *ta_status_out)
{
    if (sheng_fp_pack_ta_cmd(buf, size, target, cmd, size) == 0) return -1;
    return fpc_fp_send_ta(fd, buf, size, ta_status_out);
}

static int fpc_ta_cmd_param(int fd, uint32_t target, uint32_t cmd, uint32_t param,
                            uint8_t *buf, uint32_t size, int32_t *ta_status_out)
{
    if (sheng_fp_pack_ta_cmd(buf, size, target, cmd, size) == 0) return -1;
    sheng_fp_put_le32(buf + 0x08, param);
    return fpc_fp_send_ta(fd, buf, size, ta_status_out);
}

static int fpc_get_status(int fd, ShengFpCtlStatus *st)
{
    socklen_t len = sizeof(*st);
    memset(st, 0, sizeof(*st));
    return getsockopt(fd, SYSPROTO_CONTROL, SHENG_FP_CTL_GET_STATUS, st, &len);
}

static int fpc_select_ta(int fd, uint32_t ta_sel)
{
    if (ta_sel == SHENG_FP_TA_SEL_KM) {
        if (setsockopt(fd, SYSPROTO_CONTROL, SHENG_FP_CTL_LOAD_KM, NULL, 0) < 0) {
            BLOG("LOAD_KM failed errno=%d", errno);
            return -1;
        }
    }
    if (setsockopt(fd, SYSPROTO_CONTROL, SHENG_FP_CTL_SELECT_TA, &ta_sel, sizeof(ta_sel)) < 0) {
        BLOG("SELECT_TA %u failed errno=%d", ta_sel, errno);
        return -1;
    }
    return 0;
}

/* ---- KeyMint Gatekeeper helpers (protocol verified on sheng hardware) ---- */
typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t pos;
    int err;
} FpcCborEnc;

static void fpc_cbor_put_u8(FpcCborEnc *e, uint8_t b)
{
    if (e->pos < e->cap) e->buf[e->pos++] = b;
    else e->err = 1;
}

static void fpc_cbor_put_head(FpcCborEnc *e, uint8_t major, uint64_t val)
{
    uint8_t m = (uint8_t)(major << 5);
    if (val < 24u) {
        fpc_cbor_put_u8(e, (uint8_t)(m | val));
    } else if (val <= 0xffu) {
        fpc_cbor_put_u8(e, (uint8_t)(m | 24u));
        fpc_cbor_put_u8(e, (uint8_t)val);
    } else if (val <= 0xffffu) {
        fpc_cbor_put_u8(e, (uint8_t)(m | 25u));
        fpc_cbor_put_u8(e, (uint8_t)(val >> 8));
        fpc_cbor_put_u8(e, (uint8_t)val);
    } else if (val <= 0xffffffffu) {
        fpc_cbor_put_u8(e, (uint8_t)(m | 26u));
        for (int s = 24; s >= 0; s -= 8) fpc_cbor_put_u8(e, (uint8_t)(val >> s));
    } else {
        fpc_cbor_put_u8(e, (uint8_t)(m | 27u));
        for (int s = 56; s >= 0; s -= 8) fpc_cbor_put_u8(e, (uint8_t)(val >> s));
    }
}

static void fpc_cbor_put_bstr(FpcCborEnc *e, const uint8_t *data, size_t len)
{
    fpc_cbor_put_head(e, 2u, len);
    if (e->pos + len <= e->cap) {
        memcpy(e->buf + e->pos, data, len);
        e->pos += len;
    } else {
        e->err = 1;
    }
}

typedef struct {
    const uint8_t *buf;
    size_t len;
    size_t pos;
} FpcCborDec;

static int fpc_cbor_read_head(FpcCborDec *d, uint8_t *major_out, uint64_t *val_out)
{
    if (d->pos >= d->len) return -1;
    uint8_t ib = d->buf[d->pos++];
    uint8_t major = ib >> 5;
    uint8_t ai = ib & 0x1fu;
    uint64_t v = 0;
    if (ai < 24u) {
        v = ai;
    } else if (ai == 24u) {
        if (d->pos + 1 > d->len) return -1;
        v = d->buf[d->pos++];
    } else if (ai == 25u) {
        if (d->pos + 2 > d->len) return -1;
        v = ((uint64_t)d->buf[d->pos] << 8) | d->buf[d->pos + 1];
        d->pos += 2;
    } else if (ai == 26u) {
        if (d->pos + 4 > d->len) return -1;
        for (int i = 0; i < 4; ++i) v = (v << 8) | d->buf[d->pos++];
    } else if (ai == 27u) {
        if (d->pos + 8 > d->len) return -1;
        for (int i = 0; i < 8; ++i) v = (v << 8) | d->buf[d->pos++];
    } else {
        return -1;
    }
    *major_out = major;
    *val_out = v;
    return 0;
}

static void fpc_put_le64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (i * 8));
}

static uint64_t fpc_get_le64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= ((uint64_t)p[i]) << (i * 8);
    return v;
}

static int fpc_km_transact(int fd, const uint8_t *req_payload, uint32_t req_len,
                           uint8_t *rsp_buf, uint32_t rsp_cap, uint32_t *rsp_len_out,
                           int32_t *rc_out)
{
    if (fpc_select_ta(fd, SHENG_FP_TA_SEL_KM) != 0) return -1;
    const size_t frame_req_len = SHENG_FP_CTL_REQ_HDR_BYTES + (size_t)req_len;
    const size_t frame_rsp_cap = SHENG_FP_CTL_RSP_HDR_BYTES + (size_t)rsp_cap;
    uint8_t *req = (uint8_t *)malloc(frame_req_len);
    uint8_t *rsp = (uint8_t *)malloc(frame_rsp_cap);
    int ok = 0;
    if (req && rsp) {
        sheng_fp_put_le32(req, req_len);
        memcpy(req + SHENG_FP_CTL_REQ_HDR_BYTES, req_payload, req_len);
        ssize_t s = send(fd, req, frame_req_len, 0);
        ssize_t r = (s == (ssize_t)frame_req_len) ? recv(fd, rsp, frame_rsp_cap, 0) : -1;
        int32_t st_rc = -1;
        uint32_t rlen = 0;
        if (r >= (ssize_t)SHENG_FP_CTL_RSP_HDR_BYTES &&
            sheng_fp_ctl_parse_rsp_hdr(rsp, (size_t)r, &st_rc, &rlen) == 0 &&
            rlen <= rsp_cap) {
            memcpy(rsp_buf, rsp + SHENG_FP_CTL_RSP_HDR_BYTES, rlen);
            if (rsp_len_out) *rsp_len_out = rlen;
            if (rc_out) *rc_out = st_rc;
            ok = 1;
        } else {
            BLOG("km transact reqLen=%u send=%zd recv=%zd parse failed errno=%d", req_len, s, r, errno);
        }
    }
    free(req);
    free(rsp);
    (void)fpc_select_ta(fd, SHENG_FP_TA_SEL_FPC);
    return ok ? 0 : -1;
}

static int fpc_read_file_exact(const char *path, uint8_t *buf, size_t max_len, size_t *out_len)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022) != 0 ||
        st.st_size <= 0 || (size_t)st.st_size > max_len) {
        close(fd);
        return -1;
    }
    ssize_t n = read(fd, buf, (size_t)st.st_size);
    close(fd);
    if (n != (ssize_t)st.st_size) return -1;
    *out_len = (size_t)n;
    return 0;
}

static int fpc_write_file_secure(const char *path, const uint8_t *buf, size_t len)
{
    (void)mkdir(SHENG_FPC_DB_DIR, 0700);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    ssize_t w = write(fd, buf, len);
    int close_rc = close(fd);
    return (w == (ssize_t)len && close_rc == 0) ? 0 : -1;
}

static int fpc_km_negotiate(int fd)
{
    /* liuqin resident keymaster64 needs the OEM 0x200/0x207 handshake before
     * Gatekeeper credential commands (Linux qsee_gatekeeper negotiate_keymaster). */
    uint8_t req[32];
    uint8_t rsp[4096];
    uint32_t rlen = 0;
    int32_t km_rc = -1;
    memset(req, 0, sizeof(req));
    sheng_fp_put_le32(req, 0x200u);
    if (fpc_km_transact(fd, req, 4, rsp, sizeof(rsp), &rlen, &km_rc) != 0 || km_rc != 0 || rlen < 20) {
        BLOG("km negotiate 0x200 failed rc=%d rlen=%u", km_rc, rlen);
        return -1;
    }
    uint32_t st = sheng_fp_get_le32(rsp + 0);
    uint32_t api = sheng_fp_get_le32(rsp + 4);
    uint32_t ta_major = sheng_fp_get_le32(rsp + 8);
    uint32_t ta_minor = sheng_fp_get_le32(rsp + 12);
    uint32_t ta_ver = sheng_fp_get_le32(rsp + 16);
    if (st != 0 || api != 4u || ta_major != 1u || ta_minor != 4u || ta_ver < 540u) {
        BLOG("km negotiate 0x200 bad st=%u api=%u ta=%u.%u.%u", st, api, ta_major, ta_minor, ta_ver);
        return -1;
    }
    memset(req, 0, sizeof(req));
    const uint32_t words[6] = {0x207u, 4u, 5u, 4u, 5u, 0u};
    memcpy(req, words, sizeof(words));
    rlen = 0; km_rc = -1;
    if (fpc_km_transact(fd, req, (uint32_t)sizeof(words), rsp, sizeof(rsp), &rlen, &km_rc) != 0 ||
        km_rc != 0 || rlen < 4 || sheng_fp_get_le32(rsp) != 0) {
        BLOG("km negotiate 0x207 failed rc=%d rlen=%u st=%d", km_rc, rlen,
             rlen >= 4 ? (int32_t)sheng_fp_get_le32(rsp) : -1);
        return -1;
    }
    return 0;
}

static int fpc_ensure_gk_enrolled(int fd, uint8_t secret[32], uint8_t handle[128],
                                  size_t *handle_len_out)
{
    size_t slen = 0, hlen = 0;
    if (fpc_read_file_exact(SHENG_FPC_GK_SECRET, secret, 32, &slen) == 0 && slen == 32 &&
        fpc_read_file_exact(SHENG_FPC_GK_HANDLE, handle, 128, &hlen) == 0 && hlen >= 32) {
        *handle_len_out = hlen;
        return 0;
    }
    arc4random_buf(secret, 32);
    uint8_t req[256];
    sheng_fp_put_le32(req, FPC_KM_CMD_GK_ENROLL);
    FpcCborEnc enc = { req + 4, sizeof(req) - 4, 0, 0 };
    fpc_cbor_put_head(&enc, 5u, 2u);
    fpc_cbor_put_head(&enc, 0u, 3u); fpc_cbor_put_head(&enc, 0u, FPC_GK_MACOS_UID);
    fpc_cbor_put_head(&enc, 0u, 8u); fpc_cbor_put_bstr(&enc, secret, 32);
    if (enc.err) return -1;

    uint8_t rsp[4096];
    uint32_t rlen = 0;
    int32_t km_rc = -1;
    if (fpc_km_transact(fd, req, (uint32_t)(4 + enc.pos), rsp, sizeof(rsp), &rlen, &km_rc) != 0) {
        BLOG("gk_enroll: km transact failed"); return -1;
    }
    int32_t gk_st = (rlen >= 8) ? (int32_t)sheng_fp_get_le32(rsp) : -1;
    uint32_t cbor_len = (rlen >= 8) ? sheng_fp_get_le32(rsp + 4) : 0;
    if (km_rc != 0 || gk_st != 0 || cbor_len == 0 || 8u + cbor_len > rlen) {
        BLOG("gk_enroll: bad response rc=%d st=%d rlen=%u cbor=%u", km_rc, gk_st, rlen, cbor_len);
        return -1;
    }
    FpcCborDec dec = { rsp + 8, cbor_len, 0 };
    uint8_t maj = 0;
    uint64_t n = 0;
    if (fpc_cbor_read_head(&dec, &maj, &n) != 0 || maj != 5u) { BLOG("gk_enroll: cbor map bad maj=%u n=%llu", maj, (unsigned long long)n); return -1; }
    hlen = 0;
    for (uint64_t i = 0; i < n; ++i) {
        uint8_t kmaj = 0, vmaj = 0;
        uint64_t k = 0, v = 0;
        if (fpc_cbor_read_head(&dec, &kmaj, &k) != 0 ||
            fpc_cbor_read_head(&dec, &vmaj, &v) != 0) { BLOG("gk_enroll: cbor item %llu bad", (unsigned long long)i); return -1; }
        if (kmaj == 0u && k == 6u && vmaj == 2u && v <= 128 && dec.pos + v <= dec.len) {
            memcpy(handle, dec.buf + dec.pos, (size_t)v);
            hlen = (size_t)v;
        }
        if (vmaj == 2u || vmaj == 3u) dec.pos += (size_t)v;
    }
    if (hlen < 32) { BLOG("gk_enroll: handle len=%zu", hlen); return -1; }
    if (fpc_write_file_secure(SHENG_FPC_GK_SECRET, secret, 32) != 0 ||
        fpc_write_file_secure(SHENG_FPC_GK_HANDLE, handle, hlen) != 0) { BLOG("gk_enroll: secure file write failed errno=%d", errno); return -1; }
    *handle_len_out = hlen;
    return 0;
}

static int fpc_init_hw_auth(int fd)
{
    uint8_t km_req[16], km_rsp[4096];
    memset(km_req, 0, sizeof(km_req));
    sheng_fp_put_le32(km_req + 0, FPC_KM_CMD_GET_AUTH_KEY);
    sheng_fp_put_le32(km_req + 4, FPC_KM_AUTH_TYPE_FP);
    uint32_t rlen = 0;
    int32_t km_rc = -1;
    if (fpc_km_transact(fd, km_req, 16, km_rsp, sizeof(km_rsp), &rlen, &km_rc) != 0 ||
        km_rc != 0 || rlen < 12) {
        BLOG("hw_auth: km 0x205 failed rc=%d rlen=%u", km_rc, rlen);
        return -1;
    }
    int32_t st0 = (int32_t)sheng_fp_get_le32(km_rsp + 0);
    uint32_t key_off = sheng_fp_get_le32(km_rsp + 4);
    uint32_t key_len = sheng_fp_get_le32(km_rsp + 8);
    if (st0 != 0 || key_len == 0 || key_off + key_len > rlen || key_len > 224) {
        BLOG("hw_auth: km 0x205 bad st=%d off=%u len=%u rlen=%u", st0, key_off, key_len, rlen);
        return -1;
    }
    uint8_t fp_buf[0x140];
    int32_t ta_st = -1;
    memset(fp_buf, 0, sizeof(fp_buf));
    sheng_fp_pack_ta_cmd(fp_buf, sizeof(fp_buf), FPC_HW_AUTH_TARGET, FPC_HW_AUTH_CMD_SET_KEY,
                         sizeof(fp_buf));
    sheng_fp_put_le32(fp_buf + 0x0c, key_len);
    memcpy(fp_buf + 0x10, km_rsp + key_off, key_len);
    if (fpc_fp_send_ta(fd, fp_buf, sizeof(fp_buf), &ta_st) != 0 || ta_st != 0) {
        BLOG("hw_auth: set key ta=%d", ta_st);
        return -1;
    }
    return 0;
}

static int fpc_authorize_challenge(int fd, const uint8_t secret[32],
                                   const uint8_t handle[128], size_t handle_len)
{
    uint8_t chal_buf[0x80];
    int32_t ta_st = -1;
    memset(chal_buf, 0, sizeof(chal_buf));
    if (fpc_ta_cmd(fd, FPC_HW_AUTH_TARGET, FPC_HW_AUTH_CMD_GET_CHAL, chal_buf, sizeof(chal_buf),
                   &ta_st) != 0 || ta_st != 0) {
        BLOG("authorize: get challenge ta=%d", ta_st);
        return -1;
    }
    const uint64_t challenge = fpc_get_le64(chal_buf + 0x08);
    if (!challenge) { BLOG("authorize: zero challenge"); return -1; }

    uint8_t km_req[512], km_rsp[4096];
    memset(km_req, 0, sizeof(km_req));
    sheng_fp_put_le32(km_req, FPC_KM_CMD_GK_VERIFY);
    FpcCborEnc enc = { km_req + 4, sizeof(km_req) - 4, 0, 0 };
    fpc_cbor_put_head(&enc, 5u, 4u);
    fpc_cbor_put_head(&enc, 0u, 3u); fpc_cbor_put_head(&enc, 0u, FPC_GK_MACOS_UID);
    fpc_cbor_put_head(&enc, 0u, 4u); fpc_cbor_put_head(&enc, 0u, challenge);
    fpc_cbor_put_head(&enc, 0u, 6u); fpc_cbor_put_bstr(&enc, handle, handle_len);
    fpc_cbor_put_head(&enc, 0u, 9u); fpc_cbor_put_bstr(&enc, secret, 32);
    if (enc.err) return -1;
    uint32_t rlen = 0;
    int32_t km_rc = -1;
    if (fpc_km_transact(fd, km_req, (uint32_t)(4 + enc.pos), km_rsp, sizeof(km_rsp), &rlen, &km_rc) != 0) {
        BLOG("authorize: km 0x21002 transact failed");
        return -1;
    }
    const int32_t gv_st = (rlen >= 8) ? (int32_t)sheng_fp_get_le32(km_rsp) : -1;
    const uint32_t cbor_len = (rlen >= 8) ? sheng_fp_get_le32(km_rsp + 4) : 0;
    if (km_rc != 0 || gv_st != 0 || cbor_len == 0 || 8u + cbor_len > rlen) {
        BLOG("authorize: km 0x21002 bad rc=%d st=%d rlen=%u cbor=%u", km_rc, gv_st, rlen, cbor_len);
        return -1;
    }

    uint8_t hat[69];
    memset(hat, 0, sizeof(hat));
    unsigned got_mask = 0;
    FpcCborDec dec = { km_rsp + 8, cbor_len, 0 };
    uint8_t maj = 0;
    uint64_t n = 0;
    if (fpc_cbor_read_head(&dec, &maj, &n) != 0 || maj != 5u) {
        BLOG("authorize: hat cbor map bad maj=%u", maj);
        return -1;
    }
    for (uint64_t i = 0; i < n; ++i) {
        uint8_t kmaj = 0, vmaj = 0;
        uint64_t k = 0, v = 0;
        if (fpc_cbor_read_head(&dec, &kmaj, &k) != 0 ||
            fpc_cbor_read_head(&dec, &vmaj, &v) != 0) {
            BLOG("authorize: hat cbor item %llu bad", (unsigned long long)i);
            return -1;
        }
        if (kmaj == 0u && vmaj == 0u) {
            if (k == 11u) { hat[0] = (uint8_t)v; got_mask |= 1u; }
            else if (k == 4u) { fpc_put_le64(hat + 1, v); got_mask |= 2u; }
            else if (k == 12u) { fpc_put_le64(hat + 9, v); got_mask |= 4u; }
            else if (k == 13u) { fpc_put_le64(hat + 17, v); got_mask |= 8u; }
            else if (k == 14u) { sheng_fp_put_le32(hat + 25, (uint32_t)v); got_mask |= 16u; }
            else if (k == 15u) { fpc_put_le64(hat + 29, v); got_mask |= 32u; }
        } else if (kmaj == 0u && k == 16u && vmaj == 2u && v == 32u && dec.pos + 32u <= dec.len) {
            memcpy(hat + 37, dec.buf + dec.pos, 32u);
            got_mask |= 64u;
        }
        if (vmaj == 2u || vmaj == 3u) dec.pos += (size_t)v;
    }
    if (got_mask != 0x7fu || hat[0] != 0 || fpc_get_le64(hat + 1) != challenge) {
        BLOG("authorize: hat invalid mask=0x%x version=%u", got_mask, hat[0]);
        return -1;
    }

    uint8_t hat_buf[0x80];
    memset(hat_buf, 0, sizeof(hat_buf));
    sheng_fp_pack_ta_cmd(hat_buf, sizeof(hat_buf), FPC_HW_AUTH_TARGET, FPC_HW_AUTH_CMD_SET_HAT,
                         sizeof(hat_buf));
    sheng_fp_put_le32(hat_buf + 0x0c, sizeof(hat));
    memcpy(hat_buf + 0x10, hat, sizeof(hat));
    if (fpc_fp_send_ta(fd, hat_buf, sizeof(hat_buf), &ta_st) != 0 || ta_st != 0) {
        BLOG("authorize: set hat ta=%d", ta_st);
        return -1;
    }
    return 0;
}

static int fpc_renew_hat(int fd)
{
    uint8_t secret[32], handle[128];
    size_t handle_len = 0;
    if (fpc_ensure_gk_enrolled(fd, secret, handle, &handle_len) != 0) return -1;
    return fpc_authorize_challenge(fd, secret, handle, handle_len);
}

static int fpc_provision_hat(int fd)
{
    if (fpc_km_negotiate(fd) != 0) { BLOG("provision: keymaster negotiation failed"); return -1; }
    if (fpc_renew_hat(fd) != 0) { BLOG("provision: renew_hat failed"); return -1; }
    return 0;
}

/* ---- public API ---- */
int sheng_fpc_open(sheng_fpc_client *c, const char *db_path)
{
    if (!c) return -1;
    memset(c, 0, sizeof(*c));
    c->fd = -1;
    c->lock_fd = -1;
    const char *path = (db_path && db_path[0]) ? db_path : SHENG_FPC_DB_PATH;
    if (strlen(path) >= sizeof(c->db_path)) return -1;
    strlcpy(c->db_path, path, sizeof(c->db_path));

    int fd = socket(PF_SYSTEM, SOCK_DGRAM, SYSPROTO_CONTROL);
    if (fd < 0) return -1;
    struct ctl_info info;
    memset(&info, 0, sizeof(info));
    strlcpy(info.ctl_name, SHENG_FP_CTL_NAME, sizeof(info.ctl_name));
    if (ioctl(fd, CTLIOCGINFO, &info) < 0) {
        close(fd);
        return -1;
    }
    struct sockaddr_ctl addr;
    memset(&addr, 0, sizeof(addr));
    addr.sc_len = sizeof(addr);
    addr.sc_family = AF_SYSTEM;
    addr.ss_sysaddr = AF_SYS_CONTROL;
    addr.sc_id = info.ctl_id;
    addr.sc_unit = 0;
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    c->fd = fd;
    return 0;
}

void sheng_fpc_close(sheng_fpc_client *c)
{
    if (!c) return;
    if (c->lock_fd >= 0) close(c->lock_fd);
    if (c->fd >= 0) close(c->fd);
    c->lock_fd = -1;
    c->fd = -1;
    c->ready = 0;
}

int sheng_fpc_lock(sheng_fpc_client *c)
{
    if (!c || c->lock_fd >= 0) return -1;
    c->lock_fd = fp_operation_lock();
    c->ready = 0;
    return c->lock_fd >= 0 ? 0 : -1;
}

void sheng_fpc_unlock(sheng_fpc_client *c)
{
    if (!c) return;
    if (c->lock_fd >= 0) close(c->lock_fd);
    c->lock_fd = -1;
    c->ready = 0;
}

int sheng_fpc_cancel(sheng_fpc_client *c)
{
    (void)c;
    return 0;
}

int sheng_fpc_save_db(sheng_fpc_client *c)
{
    if (!c || c->fd < 0) return -1;
    uint8_t buf[SHENG_FP_TA_DB_MIN_SIZE];
    int32_t st = -1;
    if (fpc_ta_cmd(c->fd, SHENG_FP_TA_TARGET_DB, SHENG_FP_TA_DB_GET_WRAPPED_SIZE, buf, sizeof(buf),
                   &st) != 0 || st != 0) return -1;
    uint32_t total = sheng_fp_get_le32(buf + 0x0c);
    if (total == 0 || total > SHENG_FP_DB_MAX_BYTES) return -1;
    uint8_t *blob = (uint8_t *)malloc(total);
    if (!blob) return -1;
    int ok = sheng_fp_db_transfer(c->fd, blob, total, 0, fpc_fp_send_ta);
    if (ok == 0) {
        (void)mkdir(SHENG_FPC_DB_DIR, 0700);
        ok = sheng_fp_db_store(c->db_path, blob, total);
    }
    free(blob);
    return ok == 0 ? 0 : -1;
}

int sheng_fpc_wait_kernel_ready(sheng_fpc_client *c, unsigned timeout_ms,
                                int32_t *stage_out, int32_t *qsee_stage_out,
                                int32_t *last_error_out, int32_t *qsee_error_out)
{
    if (!c || c->fd < 0) return -1;
    const uint64_t started = fpc_monotonic_ms();
    ShengFpCtlStatus st;
    memset(&st, 0, sizeof(st));
    for (;;) {
        if (fpc_get_status(c->fd, &st) == 0 &&
            st.stage == (int32_t)ShengFpStageReady &&
            st.qsee_stage >= (int32_t)ShengFpQseeSensorInit) {
            if (stage_out) *stage_out = st.stage;
            if (qsee_stage_out) *qsee_stage_out = st.qsee_stage;
            if (last_error_out) *last_error_out = (int32_t)st.last_error;
            if (qsee_error_out) *qsee_error_out = st.qsee_err;
            return 0;
        }
        if (fpc_monotonic_ms() - started >= timeout_ms) break;
        usleep(100000u);
    }
    if (stage_out) *stage_out = st.stage;
    if (qsee_stage_out) *qsee_stage_out = st.qsee_stage;
    if (last_error_out) *last_error_out = (int32_t)st.last_error;
    if (qsee_error_out) *qsee_error_out = st.qsee_err;
    return -1;
}

int sheng_fpc_prepare_sensor(sheng_fpc_client *c)
{
    if (!c || c->fd < 0) return -1;
    return sheng_fp_bio_ready(c->fd, fpc_fp_send_ta);
}

static int sheng_fpc_ensure_ready_once(sheng_fpc_client *c)
{
    if (!c || c->fd < 0) { BLOG("ensure_ready: no client"); return -1; }
    if (sheng_fp_bio_ready(c->fd, fpc_fp_send_ta) != 0) { BLOG("ensure_ready: bio_ready failed"); return -1; }

    static int hw_auth_ready = 0;
    if (!hw_auth_ready) {
        if (fpc_init_hw_auth(c->fd) != 0) { BLOG("ensure_ready: init_hw_auth failed"); return -1; }
        hw_auth_ready = 1;
    }

    uint8_t buf[SHENG_FP_TA_BIO_MIN_SIZE];
    int32_t st = -1;
    if (fpc_ta_cmd_param(c->fd, SHENG_FP_TA_TARGET_BIO, FPC_BIO_CMD_SET_GID,
                         0u, buf, sizeof(buf), &st) != 0 || st != 0) {
        BLOG("ensure_ready: set gid failed ta=%d", st);
        return -1;
    }

    struct stat sb;
    int have_db = 0;
    if (stat(c->db_path, &sb) == 0) {
        if (!S_ISREG(sb.st_mode) || sb.st_size <= 0 || sb.st_size > SHENG_FP_DB_MAX_BYTES) {
            BLOG("ensure_ready: db bad size=%lld", (long long)sb.st_size);
            return -1;
        }
        uint32_t total = (uint32_t)sb.st_size;
        uint8_t *blob = (uint8_t *)malloc(total);
        if (!blob) return -1;
        int fd = open(c->db_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        ssize_t n = (fd >= 0) ? read(fd, blob, total) : -1;
        if (fd >= 0) close(fd);
        int ok = (n == (ssize_t)total) &&
                 sheng_fp_db_transfer(c->fd, blob, total, 1, fpc_fp_send_ta) == 0;
        free(blob);
        if (!ok) { BLOG("ensure_ready: db load failed bytes=%u", total); return -1; }
        have_db = 1;
    } else if (errno != ENOENT) {
        BLOG("ensure_ready: db stat failed errno=%d", errno);
        return -1;
    }

    if (!have_db) {
        if (fpc_ta_cmd(c->fd, SHENG_FP_TA_TARGET_BIO, FPC_BIO_CMD_LOAD_EMPTY_DB,
                       buf, sizeof(buf), &st) != 0 || st != 0) {
            BLOG("ensure_ready: load empty db failed ta=%d", st);
            return -1;
        }
    }
    if (fpc_ta_cmd(c->fd, SHENG_FP_TA_TARGET_BIO, FPC_BIO_CMD_SET_ACTIVE_GROUP,
                   buf, sizeof(buf), &st) != 0 || st != 0) {
        BLOG("ensure_ready: set active group failed ta=%d", st);
        return -1;
    }
    if (have_db) {
        if (fpc_ta_cmd(c->fd, SHENG_FP_TA_TARGET_BIO, FPC_BIO_CMD_LOAD_INSTANCE_DATA,
                       buf, sizeof(buf), &st) != 0 || st != 0) {
            BLOG("ensure_ready: load instance data failed ta=%d", st);
            return -1;
        }
    }
    c->ready = 1;
    return 0;
}

int sheng_fpc_ensure_ready(sheng_fpc_client *c)
{
    if (!c) return -1;
    if (c->ready) return 0;
    for (int attempt = 0; attempt < 3; ++attempt) {
        c->ready = 0;
        if (sheng_fpc_ensure_ready_once(c) == 0) return 0;
        if (attempt < 2) {
            BLOG("ensure_ready: retry %d after failure", attempt + 1);
            usleep(200000u);
            (void)sheng_fp_bio_ready(c->fd, fpc_fp_send_ta);
        }
    }
    return -1;
}

int sheng_fpc_wait_finger_ex(sheng_fpc_client *c, unsigned timeout_ms, unsigned poll_ms,
                             sheng_fpc_cancel_cb cancelled, void *cancel_ctx,
                             int32_t *ta_status)
{
    if (!c || c->fd < 0) return -1;
    uint8_t buf[SHENG_FP_TA_SENSOR_MIN_SIZE];
    int32_t st = -1;
    ShengFpCtlStatus st0;
    if (fpc_get_status(c->fd, &st0) != 0) return -1;
    if (fpc_ta_cmd(c->fd, SHENG_FP_TA_TARGET_SENSOR, SHENG_FP_TA_SENSOR_WAKEUP_SETUP, buf,
                   sizeof(buf), &st) != 0 || st != 0) {
        if (ta_status) *ta_status = st;
        return -1;
    }
    const unsigned sleep_ms = poll_ms ? poll_ms : 25u;
    uint64_t started = fpc_monotonic_ms();
    while (fpc_monotonic_ms() - started < timeout_ms) {
        if (cancelled && cancelled(cancel_ctx)) return 1;
        ShengFpCtlStatus cur;
        if (fpc_get_status(c->fd, &cur) == 0 &&
            (cur.irq_level != 0 || cur.irq_edges != st0.irq_edges)) {
            return 0;
        }
        usleep(sleep_ms * 1000u);
    }
    return 1;
}

int sheng_fpc_capture_image(sheng_fpc_client *c, int32_t *ta_status)
{
    if (!c || c->fd < 0) return -1;
    uint8_t buf[SHENG_FP_TA_SENSOR_MIN_SIZE];
    int32_t st = -1;
    if (sheng_fp_pack_ta_cmd(buf, sizeof(buf), SHENG_FP_TA_TARGET_SENSOR,
                             SHENG_FP_TA_SENSOR_CAPTURE_IMAGE, sizeof(buf)) == 0) return -1;
    sheng_fp_put_le32(buf + 0x08, 1u); /* finger wait already completed (HAL capture_image mode 1) */
    if (fpc_fp_send_ta(c->fd, buf, sizeof(buf), &st) != 0) return -1;
    if (ta_status) *ta_status = st;
    return st == 0 ? 0 : 2;
}

int sheng_fpc_wait_touch_ex(sheng_fpc_client *c, unsigned timeout_ms, unsigned poll_ms,
                            sheng_fpc_cancel_cb cancelled, void *cancel_ctx,
                            int32_t *ta_status)
{
    int frc = sheng_fpc_wait_finger_ex(c, timeout_ms, poll_ms, cancelled, cancel_ctx, ta_status);
    if (frc != 0) return frc;
    if (cancelled && cancelled(cancel_ctx)) return 1;
    return sheng_fpc_capture_image(c, ta_status);
}

int sheng_fpc_wait_touch(sheng_fpc_client *c, unsigned timeout_ms, int32_t *ta_status)
{
    return sheng_fpc_wait_touch_ex(c, timeout_ms, 25u, NULL, NULL, ta_status);
}

int sheng_fpc_check_lost(sheng_fpc_client *c, int *lost, int32_t *ta_status)
{
    if (lost) *lost = 0;
    if (!c || c->fd < 0) return -1;
    uint8_t buf[SHENG_FP_TA_SENSOR_MIN_SIZE];
    int32_t st = -1;
    if (fpc_ta_cmd(c->fd, SHENG_FP_TA_TARGET_SENSOR, SHENG_FP_TA_SENSOR_CHECK_LOST, buf,
                   sizeof(buf), &st) != 0) return -1;
    if (ta_status) *ta_status = st;
    /* Linux wait_finger_lost treats any positive CHECK_FINGER_LOST status as lost. */
    if (lost) *lost = (st > 0) ? 1 : 0;
    return 0;
}

int sheng_fpc_wait_release(sheng_fpc_client *c, unsigned max_ms)
{
    if (!c || c->fd < 0) return 1;
    uint64_t started = fpc_monotonic_ms();
    while (fpc_monotonic_ms() - started < max_ms) {
        int lost = 0;
        if (sheng_fpc_check_lost(c, &lost, NULL) == 0 && lost) return 0;
        usleep(50000);
    }
    return 1;
}

int sheng_fpc_prepare_enroll(sheng_fpc_client *c, int32_t *ta_status)
{
    if (sheng_fpc_ensure_ready(c) != 0) { BLOG("prepare_enroll: ensure_ready failed"); return -1; }
    if (fpc_provision_hat(c->fd) != 0) { BLOG("prepare_enroll: provision_hat failed"); return -1; }
    uint8_t buf[SHENG_FP_TA_BIO_MIN_SIZE];
    int32_t st = -1;
    if (fpc_ta_cmd(c->fd, SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_BEGIN_ENROLL, buf, sizeof(buf),
                   &st) != 0) { BLOG("prepare_enroll: begin_enroll send failed"); return -1; }
    if (st != 0) BLOG("prepare_enroll: begin_enroll ta=%d", st);
    if (ta_status) *ta_status = st;
    return 0;
}

int sheng_fpc_enroll_step(sheng_fpc_client *c, uint32_t *remaining, int32_t *ta_status)
{
    if (!c || c->fd < 0) return -1;
    uint8_t buf[SHENG_FP_TA_BIO_MIN_SIZE];
    int32_t st = -1;
    if (fpc_ta_cmd(c->fd, SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_ENROLL, buf, sizeof(buf), &st) != 0)
        return -1;
    if (ta_status) *ta_status = st;
    if (remaining) *remaining = (st == 0) ? 0u : sheng_fp_get_le32(buf + 0x08);
    return 0;
}

int sheng_fpc_end_enroll(sheng_fpc_client *c, uint32_t *fid, int32_t *ta_status)
{
    if (!c || c->fd < 0) return -1;
    /* fpcliu finalizes the enrol algorithm before a fresh signed HAT gate;
     * renew the 3/2 challenge + Gatekeeper 0x21002 + 3/3 HAT before 11/3. */
    if (fpc_renew_hat(c->fd) != 0) { BLOG("end_enroll: fresh HAT failed"); return -1; }
    uint8_t buf[SHENG_FP_TA_BIO_MIN_SIZE];
    int32_t st = -1;
    if (fpc_ta_cmd(c->fd, SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_END_ENROLL, buf, sizeof(buf), &st) != 0)
        return -1;
    if (ta_status) *ta_status = st;
    if (fid) *fid = sheng_fp_get_le32(buf + 0x08);
    if (st != 0) return -2;
    return sheng_fpc_save_db(c);
}

int sheng_fpc_begin_identify(sheng_fpc_client *c, uint32_t *enrolled_count, int32_t *ta_status)
{
    if (sheng_fpc_ensure_ready(c) != 0) return -1;
    uint8_t buf[SHENG_FP_TA_BIO_MIN_SIZE];
    int32_t st = -1;
    if (fpc_ta_cmd_param(c->fd, SHENG_FP_TA_TARGET_BIO, FPC_BIO_CMD_GET_INDICES, 5u, buf,
                         sizeof(buf), &st) != 0) return -1;
    if (st != 0) {
        if (ta_status) *ta_status = st;
        return -1;
    }
    uint32_t count = sheng_fp_get_le32(buf + 0x08);
    if (enrolled_count) *enrolled_count = count;
    if (count == 0) return -2;
    /* liuqin fpcliu match pipeline sends a fresh 3/1 auth challenge before capture. */
    uint64_t challenge = 0;
    arc4random_buf(&challenge, sizeof(challenge));
    if (!challenge) challenge = 1u;
    memset(buf, 0, sizeof(buf));
    sheng_fp_pack_ta_cmd(buf, SHENG_FP_TA_BIO_MIN_SIZE, FPC_HW_AUTH_TARGET, 1u, SHENG_FP_TA_BIO_MIN_SIZE);
    fpc_put_le64(buf + 0x08, challenge);
    if (fpc_fp_send_ta(c->fd, buf, SHENG_FP_TA_BIO_MIN_SIZE, &st) != 0 || st != 0) {
        BLOG("begin_identify: set auth challenge ta=%d", st);
        if (ta_status) *ta_status = st;
        return -1;
    }
    if (ta_status) *ta_status = 0;
    return 0;
}

int sheng_fpc_identify(sheng_fpc_client *c, uint32_t *matched_fid, uint32_t *matched,
                       int32_t *ta_status)
{
    if (!c || c->fd < 0) return -1;
    uint8_t buf[SHENG_FP_TA_BIO_MIN_SIZE];
    int32_t st = -1;
    if (fpc_ta_cmd(c->fd, SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_IDENTIFY, buf, sizeof(buf), &st) != 0)
        return -1;
    if (ta_status) *ta_status = st;
    /* liuqin fpcliu identify response: primary matched ID at +8, aux stats at +12. */
    uint32_t fid = sheng_fp_get_le32(buf + 0x08);
    if (matched_fid) *matched_fid = fid;
    if (matched) *matched = fid != 0 ? 1u : 0u;
    return 0;
}

int sheng_fpc_identify_update(sheng_fpc_client *c, int *updated)
{
    if (!c || c->fd < 0) return -1;
    uint8_t buf[SHENG_FP_TA_BIO_MIN_SIZE];
    int32_t st = -1;
    if (fpc_ta_cmd(c->fd, SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_IDENTIFY_UPDATE, buf, sizeof(buf),
                   &st) != 0) return -1;
    int did_update = (st == 0 && sheng_fp_get_le32(buf + 0x08) == 1);
    if (did_update && sheng_fpc_save_db(c) != 0) return -1;
    if (updated) *updated = did_update;
    return 0;
}

int sheng_fpc_list(sheng_fpc_client *c, sheng_fpc_fid *out, uint32_t max, uint32_t *count,
                   int32_t *ta_status)
{
    if (count) *count = 0;
    if (sheng_fpc_ensure_ready(c) != 0) return -1;
    uint8_t buf[SHENG_FP_TA_BIO_MIN_SIZE];
    int32_t st = -1;
    if (fpc_ta_cmd_param(c->fd, SHENG_FP_TA_TARGET_BIO, FPC_BIO_CMD_GET_INDICES, 5u, buf,
                         sizeof(buf), &st) != 0) return -1;
    if (ta_status) *ta_status = st;
    if (st != 0) return -2;
    uint32_t n = sheng_fp_get_le32(buf + 0x08);
    if (n > SHENG_FPC_MAX_IDENTITIES) n = SHENG_FPC_MAX_IDENTITIES;
    for (uint32_t i = 0; i < n && i < max; ++i) {
        out[i].fid = sheng_fp_get_le32(buf + 0x0c + i * 4u);
        out[i].ta_status = (uint32_t)st;
    }
    if (count) *count = n;
    return 0;
}

int sheng_fpc_delete(sheng_fpc_client *c, uint32_t fid, int32_t *ta_status)
{
    if (sheng_fpc_ensure_ready(c) != 0) return -1;
    uint8_t buf[SHENG_FP_TA_BIO_MIN_SIZE];
    int32_t st = -1;
    if (fpc_ta_cmd_param(c->fd, SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_DELETE_FP, fid, buf,
                         sizeof(buf), &st) != 0) return -1;
    if (ta_status) *ta_status = st;
    if (st != 0) return -2;
    return sheng_fpc_save_db(c);
}

int sheng_fpc_arm_bio_unlock(sheng_fpc_client *c)
{
    if (!c || c->fd < 0) return -1;
    return setsockopt(c->fd, SYSPROTO_CONTROL, SHENG_FP_CTL_BIO_UNLOCKED, NULL, 0) == 0 ? 0 : -1;
}

int sheng_fpc_add_acm_match(sheng_fpc_client *c, const sheng_fpc_acm_match *match)
{
    if (!c || c->fd < 0 || !match) return -1;
    if (match->acm_context_len == 0 || match->acm_context_len > sizeof(match->acm_context)) {
        errno = EINVAL;
        return -1;
    }
    ShengFpAcmMatch req;
    memset(&req, 0, sizeof(req));
    req.user_id = match->user_id;
    req.acm_scope = SHENG_FP_ACM_SCOPE_CONTEXT;
    req.acm_context_len = match->acm_context_len;
    memcpy(req.acm_context, match->acm_context, match->acm_context_len);
    memcpy(req.identity_uuid, match->identity_uuid, sizeof(req.identity_uuid));
    memcpy(req.catacomb_uuid, match->catacomb_uuid, sizeof(req.catacomb_uuid));
    memcpy(req.db_hash, match->db_hash, sizeof(req.db_hash));
    memcpy(req.keybag_uuid, match->keybag_uuid, sizeof(req.keybag_uuid));
    return setsockopt(c->fd, SYSPROTO_CONTROL, SHENG_FP_CTL_ACM_MATCH, &req, sizeof(req)) == 0 ? 0 : -1;
}
