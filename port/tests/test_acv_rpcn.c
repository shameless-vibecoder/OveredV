/*
 * Standalone unit tests for the clean-room RPCN v34 wire protocol implementation:
 *   - rpcn_pb.h Protobuf3 codec (including 0-value Uint8/Uint16 submessages & bounds safety)
 *   - rpcn.c RPCS3-exact 75-byte VPort-0 Subset-1 SIGN v3 signaling packet build/parse
 *   - rpcn.c endian helpers & human-readable error strings
 */
#include "rpcn/rpcn.h"
#include "rpcn/rpcn_pb.h"
#include "ps3emu/ps3_tls.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Offline stubs for ps3_tls so rpcn.c links standalone with zero external deps. */
ps3_tls* ps3_tls_connect_ex(intptr_t sock, const char* name, int verify, int timeout_ms, char* why, size_t wcap)
{
    (void)sock; (void)name; (void)verify; (void)timeout_ms;
    if (why && wcap) snprintf(why, wcap, "stub");
    return NULL;
}
int ps3_tls_send_all(ps3_tls* t, const void* p, size_t n, int timeout_ms)
{
    (void)t; (void)p; (void)n; (void)timeout_ms;
    return -1;
}
int ps3_tls_recv(ps3_tls* t, void* p, size_t n, int timeout_ms)
{
    (void)t; (void)p; (void)n; (void)timeout_ms;
    return -1;
}
int ps3_tls_pending(ps3_tls* t) { (void)t; return 0; }
void ps3_tls_close(ps3_tls* t) { (void)t; }

static void test_endian_helpers(void)
{
    uint8_t b[8] = {0};
    rpcn_put16(b, 0x1234u);
    assert(b[0] == 0x34u && b[1] == 0x12u);
    assert(rpcn_get16(b) == 0x1234u);

    rpcn_put32(b, 0xDEADBEEFu);
    assert(b[0] == 0xEFu && b[1] == 0xBEu && b[2] == 0xADu && b[3] == 0xDEu);
    assert(rpcn_get32(b) == 0xDEADBEEFu);

    rpcn_put64(b, 0x0123456789ABCDEFull);
    assert(rpcn_get64(b) == 0x0123456789ABCDEFull);
    printf("  [PASS] test_endian_helpers\n");
}

static void test_protobuf_roundtrip_and_zero_uint_wrappers(void)
{
    pb_w w;
    pb_w_init(&w);
    pb_w_u32(&w, 1, 65537u);
    pb_w_u32(&w, 2, 0xFFFFFFFFu);
    pb_w_u64(&w, 3, 0x0011223344556677ull);
    pb_w_i64(&w, 4, -9001);
    pb_w_str(&w, 5, "NPWR03050_00");
    /* CRITICAL: 0-value uint8/uint16 MUST emit a length-delimited empty submessage so
     * RipleyTom/rpcn's Option<Uint8/Uint16>::get_verified() sees Some(0) instead of None! */
    pb_w_uint8_msg(&w, 6, 0);
    pb_w_uint16_msg(&w, 7, 0);
    pb_w_uint8_msg(&w, 8, 255);
    pb_w_uint16_msg(&w, 9, 0x004Cu);
    const uint8_t blob[4] = { 0xAA, 0xBB, 0xCC, 0xDD };
    pb_w_bytes(&w, 10, blob, sizeof(blob));
    assert(!w.oom && w.len > 0);

    pb_r r;
    pb_r_init(&r, w.data, w.len);
    uint32_t f = 0, wt = 0;
    uint32_t got_u32_1 = 0, got_u32_2 = 0;
    uint64_t got_u64_3 = 0;
    int64_t  got_i64_4 = 0;
    char     got_str_5[32] = {0};
    int      saw_u8_zero = 0, saw_u16_zero = 0;
    uint32_t got_u8_zero = 99, got_u16_zero = 99, got_u8_max = 0, got_u16_id = 0;
    uint8_t  got_blob[4] = {0};
    size_t   got_blob_len = 0;

    while (pb_r_next(&r, &f, &wt)) {
        if (f == 1 && wt == PB_WT_VARINT) { uint64_t v = 0; assert(pb_r_varint(&r, &v)); got_u32_1 = (uint32_t)v; }
        else if (f == 2 && wt == PB_WT_VARINT) { uint64_t v = 0; assert(pb_r_varint(&r, &v)); got_u32_2 = (uint32_t)v; }
        else if (f == 3 && wt == PB_WT_VARINT) { assert(pb_r_varint(&r, &got_u64_3)); }
        else if (f == 4 && wt == PB_WT_VARINT) { uint64_t v = 0; assert(pb_r_varint(&r, &v)); got_i64_4 = (int64_t)v; }
        else if (f == 5 && wt == PB_WT_LEN) { assert(pb_r_str(&r, got_str_5, sizeof(got_str_5))); }
        else if (f == 6 && wt == PB_WT_LEN) { saw_u8_zero = 1; assert(pb_r_uint_msg(&r, &got_u8_zero)); }
        else if (f == 7 && wt == PB_WT_LEN) { saw_u16_zero = 1; assert(pb_r_uint_msg(&r, &got_u16_zero)); }
        else if (f == 8 && wt == PB_WT_LEN) { assert(pb_r_uint_msg(&r, &got_u8_max)); }
        else if (f == 9 && wt == PB_WT_LEN) { assert(pb_r_uint_msg(&r, &got_u16_id)); }
        else if (f == 10 && wt == PB_WT_LEN) {
            const uint8_t* bp = NULL;
            assert(pb_r_bytes(&r, &bp, &got_blob_len));
            assert(got_blob_len == 4);
            memcpy(got_blob, bp, 4);
        } else {
            assert(pb_r_skip(&r, wt));
        }
    }
    assert(!r.err);
    assert(got_u32_1 == 65537u);
    assert(got_u32_2 == 0xFFFFFFFFu);
    assert(got_u64_3 == 0x0011223344556677ull);
    assert(got_i64_4 == -9001);
    assert(strcmp(got_str_5, "NPWR03050_00") == 0);
    assert(saw_u8_zero && got_u8_zero == 0);
    assert(saw_u16_zero && got_u16_zero == 0);
    assert(got_u8_max == 255u);
    assert(got_u16_id == 0x004Cu);
    assert(memcmp(got_blob, blob, 4) == 0);
    pb_w_free(&w);

    /* Truncated / malformed protobuf inputs must fail cleanly without OOB reads */
    const uint8_t bad_trunc[] = { 0x0A, 0x10, 0x01, 0x02 }; /* field 1 LEN=16, only 2 bytes present */
    pb_r br;
    pb_r_init(&br, bad_trunc, sizeof(bad_trunc));
    assert(pb_r_next(&br, &f, &wt) && f == 1 && wt == PB_WT_LEN);
    const uint8_t* bp = NULL; size_t bl = 0;
    assert(!pb_r_bytes(&br, &bp, &bl) && br.err);

    const uint8_t bad_varint[] = { 0x08, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80 };
    pb_r_init(&br, bad_varint, sizeof(bad_varint));
    assert(pb_r_next(&br, &f, &wt));
    uint64_t dummy = 0;
    assert(!pb_r_varint(&br, &dummy) && br.err);
    printf("  [PASS] test_protobuf_roundtrip_and_zero_uint_wrappers\n");
}

static void test_rpcs3_sign_v3_packet(void)
{
    assert(RPCN_SIGN_PKT_LEN == 75u);

    uint8_t pkt[RPCN_SIGN_PKT_LEN];
    const uint8_t ip[4] = { 192, 0, 2, 42 };
    rpcn_build_sign_packet(pkt, RPCN_SIG_CONNECT, 0x1122334455667788ull, 0x99AABBCCDDEEFF00ull,
                           ip, 3658u, "EnkiduRaven");

    /* Verify exact RPCS3 VPort-0 Subset-1 framing and SIGN v3 header */
    assert(pkt[0] == 0x00 && pkt[1] == 0x00 && pkt[2] == 0x01);
    assert(memcmp(pkt + 3, "SIGN", 4) == 0);
    /* Version 3 little-endian u32 at offset +7 */
    assert(pkt[7] == 3 && pkt[8] == 0 && pkt[9] == 0 && pkt[10] == 0);
    /* Align-to-8 tail padding bytes at +73..+74 must be zero */
    assert(pkt[73] == 0 && pkt[74] == 0);

    uint32_t cmd = 0;
    uint64_t ts_s = 0, ts_r = 0;
    uint8_t  out_ip[4] = {0};
    uint16_t out_port = 0;
    char     out_npid[17] = {0};
    assert(rpcn_parse_sign_packet(pkt, sizeof(pkt), &cmd, &ts_s, &ts_r, out_ip, &out_port, out_npid));
    assert(cmd == RPCN_SIG_CONNECT);
    assert(ts_s == 0x1122334455667788ull);
    assert(ts_r == 0x99AABBCCDDEEFF00ull);
    assert(memcmp(out_ip, ip, 4) == 0);
    assert(out_port == 3658u);
    assert(strcmp(out_npid, "EnkiduRaven") == 0);

    /* Reject truncated, wrong vport, wrong magic, wrong version */
    assert(!rpcn_parse_sign_packet(pkt, sizeof(pkt) - 1, &cmd, &ts_s, &ts_r, out_ip, &out_port, out_npid));
    uint8_t bad[RPCN_SIGN_PKT_LEN];
    memcpy(bad, pkt, sizeof(bad)); bad[2] = 0x02;
    assert(!rpcn_parse_sign_packet(bad, sizeof(bad), &cmd, &ts_s, &ts_r, out_ip, &out_port, out_npid));
    memcpy(bad, pkt, sizeof(bad)); bad[3] = 'X';
    assert(!rpcn_parse_sign_packet(bad, sizeof(bad), &cmd, &ts_s, &ts_r, out_ip, &out_port, out_npid));
    memcpy(bad, pkt, sizeof(bad)); bad[7] = 2; /* old v2 rejected */
    assert(!rpcn_parse_sign_packet(bad, sizeof(bad), &cmd, &ts_s, &ts_r, out_ip, &out_port, out_npid));
    /* Verify exact RPCS3 signaling_handler 3-way RTT timestamp echo wire layout:
     *   CONNECT(ts_s, 0) -> CONNECT_ACK(ts_s, ts_r) -> CONFIRM(ts_s, ts_r)
     * Swapping ts_s/ts_r in CONNECT_ACK or CONFIRM breaks RPCS3 RTT validation. */
    uint8_t ack[RPCN_SIGN_PKT_LEN], cfm[RPCN_SIGN_PKT_LEN];
    const uint64_t ts_s0 = 1000001ull, ts_r0 = 2000002ull;
    rpcn_build_sign_packet(ack, RPCN_SIG_CONNECT_ACK, ts_s0, ts_r0, ip, 3659u, "HostRaven");
    assert(rpcn_parse_sign_packet(ack, sizeof(ack), &cmd, &ts_s, &ts_r, out_ip, &out_port, out_npid));
    assert(cmd == RPCN_SIG_CONNECT_ACK && ts_s == ts_s0 && ts_r == ts_r0 && out_port == 3659u);
    rpcn_build_sign_packet(cfm, RPCN_SIG_CONFIRM, ts_s, ts_r, ip, 3658u, "GuestRaven");
    assert(rpcn_parse_sign_packet(cfm, sizeof(cfm), &cmd, &ts_s, &ts_r, out_ip, &out_port, out_npid));
    assert(cmd == RPCN_SIG_CONFIRM && ts_s == ts_s0 && ts_r == ts_r0 && strcmp(out_npid, "GuestRaven") == 0);
    printf("  [PASS] test_rpcs3_sign_v3_packet\n");
}

static void test_rpcs3_password_kdf(void)
{
    char hex[65];
    rpcn_derive_password("password", hex);
    assert(strcmp(hex, "B09A048D27C3129F9AF3023CCECCB4C42ADAD43C10B50B22277DF68F83C9D9F7") == 0);

    rpcn_derive_password("TestPass123!", hex);
    assert(strcmp(hex, "C7FDB24398678D24CB1662F3FB162DE1E0C570732D3053ED8823606F3C44CCA3") == 0);

    char a64[65];
    memset(a64, 'A', 64);
    a64[64] = '\0';
    rpcn_derive_password(a64, hex);
    assert(strcmp(hex, "26076E00A0B59BD0417C964ABD62D50D5AA6BA0E08196EEE62D0F5FAF238606F") == 0);
    printf("  [PASS] test_rpcs3_password_kdf\n");
}

static void test_error_strings(void)
{
    assert(rpcn_error_str(RPCN_ERR_NO_ERROR) != NULL);
    assert(rpcn_error_str(RPCN_ERR_CREATION_EXISTING_USERNAME) != NULL);
    assert(rpcn_error_str(RPCN_ERR_LOGIN_INVALID_PASSWORD) != NULL);
    assert(rpcn_error_str(RPCN_ERR_ROOM_FULL) != NULL);
    assert(rpcn_error_str(255) != NULL);
    printf("  [PASS] test_error_strings\n");
}

int main(void)
{
    printf("Running RPCN v34 wire protocol & RPCS3 SIGN v3 unit tests...\n");
    test_endian_helpers();
    test_protobuf_roundtrip_and_zero_uint_wrappers();
    test_rpcs3_sign_v3_packet();
    test_rpcs3_password_kdf();
    test_error_strings();
    printf("ALL RPCN WIRE PROTOCOL TESTS PASSED!\n");
    return 0;
}
