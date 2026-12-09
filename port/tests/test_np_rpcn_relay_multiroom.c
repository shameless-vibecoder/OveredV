/*
 * Unit tests for Patch 0066:
 *   - Multi-room peer scoping (Team Room + Sortie Room concurrently)
 *   - Reconnect cooldown (no permanent s_tried lock)
 *   - Virtual 198.18.x.y fallback & stable sig_ip/sig_port vs live ip/port translation
 *   - OVRL v1 authenticated UDP P2P relay handshake, room binding, data wrap/unwrap,
 *     spoof rejection, and automatic upgrade back to direct P2P
 *   - RPCN_CMD_REQUEST_SIGNALING_INFOS refresh & SignalingHelper live endpoint update
 */
#include "ps3emu/ps3_tls.h"
#define NP_RPCN_UNIT_TEST 1 /* background reconnect runs inline so tests stay deterministic */
#include "rpcn/np_rpcn.c"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Offline stubs for ps3_tls */
ps3_tls* ps3_tls_connect_ex(intptr_t sock, const char* name, int verify, int timeout_ms, char* why, size_t wcap)
{
    (void)sock; (void)name; (void)verify; (void)timeout_ms;
    if (why && wcap) snprintf(why, wcap, "stub");
    return NULL;
}
int ps3_tls_send_all(ps3_tls* t, const void* p, size_t n, int timeout_ms)
{ (void)t; (void)p; (void)n; (void)timeout_ms; return -1; }
int ps3_tls_recv(ps3_tls* t, void* p, size_t n, int timeout_ms)
{ (void)t; (void)p; (void)n; (void)timeout_ms; return -1; }
int ps3_tls_pending(ps3_tls* t) { (void)t; return 0; }
void ps3_tls_close(ps3_tls* t) { (void)t; }

/* Mock rpcn_client layer */
static uint8_t  g_local_ip[4]  = { 192, 168, 8, 50 };
static uint8_t  g_server_ip[4] = { 198, 51, 100, 10 };
static int      g_dummy_cli    = 1;
static int      g_login_calls  = 0;
static int      g_login_ok     = 0; /* 1 = rpcn_connect_login succeeds */
static int      g_login_disconnects = 0; /* 1 = np_rpcn_disconnect() races the login */
static uint64_t g_next_pkt_id  = 100;

typedef struct {
    uint64_t pkt_id;
    uint16_t cmd;
    uint8_t  body[256];
    uint32_t len;
} sent_rpcn_cmd;

static sent_rpcn_cmd g_cmds[32];
static int           g_cmd_count = 0;

static rpcn_msg g_poll_q[16];
static int      g_poll_head = 0;
static int      g_poll_count = 0;
static int      g_force_poll_err = 0;

static void push_poll_msg(uint8_t pkt_type, uint16_t cmd, uint64_t pkt_id, uint8_t err,
                          const void* data, uint32_t len)
{
    assert(g_poll_count < 16);
    int idx = (g_poll_head + g_poll_count) % 16;
    rpcn_msg* m = &g_poll_q[idx];
    memset(m, 0, sizeof(*m));
    m->pkt_type = pkt_type;
    m->cmd = cmd;
    m->pkt_id = pkt_id;
    m->err = err;
    if (len && data) {
        m->data = (uint8_t*)malloc(len);
        memcpy(m->data, data, len);
        m->len = len;
    }
    g_poll_count++;
}

void rpcn_local_ipv4(const rpcn_client* c, uint8_t ip[4])
{
    if (c) memcpy(ip, g_local_ip, 4); else memset(ip, 0, 4);
}
void rpcn_server_ipv4(const rpcn_client* c, uint8_t ip[4])
{
    if (c) memcpy(ip, g_server_ip, 4); else memset(ip, 0, 4);
}
void rpcn_close(rpcn_client* c) { (void)c; }
uint64_t rpcn_send(rpcn_client* c, uint16_t cmd, const void* body, uint32_t len)
{
    if (!c) return 0;
    uint64_t id = g_next_pkt_id++;
    if (g_cmd_count < 32) {
        sent_rpcn_cmd* sc = &g_cmds[g_cmd_count++];
        memset(sc, 0, sizeof(*sc));
        sc->pkt_id = id;
        sc->cmd = cmd;
        sc->len = len > sizeof(sc->body) ? (uint32_t)sizeof(sc->body) : len;
        if (body && sc->len) memcpy(sc->body, body, sc->len);
    }
    return id;
}
int rpcn_poll(rpcn_client* c, rpcn_msg* out)
{
    (void)c;
    if (g_force_poll_err) { g_force_poll_err = 0; return -1; }
    if (g_poll_count <= 0) return 0;
    *out = g_poll_q[g_poll_head];
    memset(&g_poll_q[g_poll_head], 0, sizeof(rpcn_msg));
    g_poll_head = (g_poll_head + 1) % 16;
    g_poll_count--;
    return 1;
}
int rpcn_wait_reply(rpcn_client* c, uint64_t id, rpcn_msg* out, int ms)
{ (void)c; (void)id; (void)out; (void)ms; return -1; }
void rpcn_msg_free(rpcn_msg* m) { if (m) { free(m->data); m->data = NULL; m->len = 0; } }
void psnr_msg_free(psnr_msg* m) { if (m) { free(m->data); m->data = NULL; m->len = 0; } }
rpcn_client* rpcn_connect_login(const char* host, uint16_t port,
                                const char* u, const char* p, const char* t,
                                int insec, rpcn_login_info* out, char* err, size_t ecap)
{
    (void)host; (void)port; (void)p; (void)t; (void)insec;
    g_login_calls++;
    if (g_login_disconnects) np_rpcn_disconnect();
    if (g_login_ok) {
        memset(out, 0, sizeof(*out));
        out->user_id = 42;
        snprintf(out->npid, sizeof(out->npid), "%s", u);
        return (rpcn_client*)&g_dummy_cli;
    }
    if (err && ecap) snprintf(err, ecap, "simulated offline");
    return NULL;
}
void rpcn_probe_packet(const rpcn_client* c, uint8_t out[RPCN_UDP_PROBE_LEN])
{ (void)c; memset(out, 0, RPCN_UDP_PROBE_LEN); out[0] = 0xAA; }

void rpcn_build_sign_packet(uint8_t out[RPCN_SIGN_PKT_LEN], uint32_t cmd,
                            uint64_t ts_sender, uint64_t ts_receiver,
                            const uint8_t peer_ip[4], uint16_t peer_port,
                            const char* self_npid)
{
    memset(out, 0, RPCN_SIGN_PKT_LEN);
    out[0] = 0; out[1] = 0; out[2] = 1;
    uint8_t* sp = out + 3;
    memcpy(sp, "SIGN", 4);
    rpcn_put32(sp + 4, 3u);
    rpcn_put64(sp + 8, ts_sender);
    rpcn_put64(sp + 16, ts_receiver);
    rpcn_put32(sp + 24, cmd);
    if (peer_ip) memcpy(sp + 28, peer_ip, 4);
    rpcn_put16(sp + 32, peer_port);
    if (self_npid) {
        size_t n = strlen(self_npid);
        if (n > 16) n = 16;
        memcpy(sp + 34, self_npid, n);
    }
}
int rpcn_parse_sign_packet(const uint8_t* pkt, size_t len,
                           uint32_t* out_cmd, uint64_t* out_ts_sender, uint64_t* out_ts_receiver,
                           uint8_t out_sent_ip[4], uint16_t* out_sent_port, char out_npid[17])
{
    if (!pkt || len != RPCN_SIGN_PKT_LEN) return 0;
    if (pkt[0] != 0 || pkt[1] != 0 || pkt[2] != 1) return 0;
    const uint8_t* sp = pkt + 3;
    if (memcmp(sp, "SIGN", 4) != 0 || rpcn_get32(sp + 4) != 3u) return 0;
    if (out_ts_sender)   *out_ts_sender   = rpcn_get64(sp + 8);
    if (out_ts_receiver) *out_ts_receiver = rpcn_get64(sp + 16);
    if (out_cmd)         *out_cmd         = rpcn_get32(sp + 24);
    if (out_sent_ip)     memcpy(out_sent_ip, sp + 28, 4);
    if (out_sent_port)   *out_sent_port   = rpcn_get16(sp + 32);
    if (out_npid) { memcpy(out_npid, sp + 34, 16); out_npid[16] = '\0'; }
    return 1;
}

/* Captured outbound UDP packets */
typedef struct {
    uint8_t  data[1600];
    size_t   len;
    uint8_t  ip[4];
    uint16_t port;
} sent_udp;

static sent_udp g_udps[32];
static int      g_udp_count = 0;

static void mock_p2p_send(const void* data, size_t len, const uint8_t ip[4], uint16_t port)
{
    if (g_udp_count < 32) {
        sent_udp* u = &g_udps[g_udp_count++];
        u->len = len > sizeof(u->data) ? sizeof(u->data) : len;
        memcpy(u->data, data, u->len);
        memcpy(u->ip, ip, 4);
        u->port = port;
    }
}

static void reset_all(const char* self_name)
{
    while (g_poll_count > 0) {
        rpcn_msg m;
        rpcn_poll(NULL, &m);
        rpcn_msg_free(&m);
    }
    np_rpcn_disconnect();
    s_cli = (rpcn_client*)&g_dummy_cli;
    snprintf(s_self_npid, sizeof(s_self_npid), "%s", self_name);
    s_next_probe_ms = r_now_ms() + 60000ull; /* suppress unrelated 3657 probes during tests */
    g_cmd_count = 0;
    g_udp_count = 0;
    g_login_calls = 0;
    g_login_ok = 0;
    g_login_disconnects = 0;
    g_force_poll_err = 0;
    s_last_tcp_rx_ms = r_now_ms();
    s_last_pump_ms = 0;
    s_drop_count = 0;
    unsetenv("RPCN_RELAY_PORT");
}

/* Build a minimal synthetic RPCN ticket reply matching ver_nibble=3, sec_len=tlen-8 */
static void make_ticket_reply(uint8_t* out, uint32_t* out_len, uint32_t tlen)
{
    assert(tlen >= 16u && tlen <= 256u);
    rpcn_put32(out, tlen);
    uint8_t* tb = out + 4;
    memset(tb, 0x55, tlen);
    tb[0] = 0x31; tb[1] = 0; tb[2] = 0; tb[3] = 0;
    psnr_put32(tb + 4, tlen - 8u);
    *out_len = 4u + tlen;
}

static void test_ovrl_handshake_relay_and_direct_upgrade(void)
{
    reset_all("Gilgamesh");

    /* 1. First pump kicks off async RPCN_CMD_REQUEST_TICKET for UP0700-BLUS30516_00 with 16B nonce */
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    assert(s_ovrl_state == 1);
    assert(g_cmd_count == 1 && g_cmds[0].cmd == RPCN_CMD_REQUEST_TICKET);
    const char* svc = "UP0700-BLUS30516_00";
    size_t slen = strlen(svc);
    assert(g_cmds[0].len == slen + 21u);
    assert(strcmp((const char*)g_cmds[0].body, svc) == 0);
    assert(rpcn_get32(g_cmds[0].body + slen + 1u) == 16u);
    assert(memcmp(g_cmds[0].body + slen + 5u, s_ovrl_nonce, 16) == 0);
    /* Patch 0068: OVRL ticket cookie MUST carry the "OVRL1" domain separation prefix. */
    assert(memcmp(s_ovrl_nonce, "OVRL1", 5) == 0);
    {
        uint8_t acc = 0;
        for (int i = 5; i < 16; i++) acc |= s_ovrl_nonce[i];
        assert(acc != 0);
    }

    /* 2. Deliver ticket reply -> pump sends OVRL_REG to server_ip:36100 */
    uint8_t trep[128];
    uint32_t trep_len = 0;
    make_ticket_reply(trep, &trep_len, 48u);
    push_poll_msg(RPCN_PKT_REPLY, RPCN_CMD_REQUEST_TICKET, g_cmds[0].pkt_id, RPCN_ERR_NO_ERROR, trep, trep_len);
    g_udp_count = 0;
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    assert(s_ovrl_state == 2);
    assert(g_udp_count == 0); /* REG goes out on next pump once state == 2 */
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    assert(g_udp_count == 1);
    assert(memcmp(g_udps[0].ip, g_server_ip, 4) == 0 && g_udps[0].port == OVRL_DEFAULT_PORT);
    assert(g_udps[0].len == OVRL_REG_HDR_LEN + 48u);
    assert(memcmp(g_udps[0].data, "OVRL", 4) == 0 && g_udps[0].data[4] == 1 && g_udps[0].data[5] == OVRL_TYPE_REG);
    assert(memcmp(g_udps[0].data + 14, s_ovrl_nonce, 16) == 0);
    assert(psnr_get16(g_udps[0].data + 30) == 48u);

    /* 3. Spoofed REG_ACK (wrong source IP or wrong nonce) MUST be ignored */
    uint8_t rack[OVRL_REG_ACK_LEN];
    memcpy(rack, "OVRL", 4);
    rack[4] = 1; rack[5] = OVRL_TYPE_REG_ACK;
    psnr_put64(rack + 6, 0xCAFEBABE12345678ull);
    memcpy(rack + 14, s_ovrl_nonce, 16);
    uint8_t bad_ip[4] = { 203, 0, 113, 99 };
    uint32_t rlen = sizeof(rack);
    uint16_t rport = OVRL_DEFAULT_PORT;
    assert(np_rpcn_p2p_filter_rw(rack, &rlen, bad_ip, &rport, mock_p2p_send) == 1);
    assert(s_ovrl_state == 2 && s_ovrl_token == 0);

    rack[14] ^= 0xFF; /* bad nonce */
    uint8_t srv_ip[4]; memcpy(srv_ip, g_server_ip, 4);
    assert(np_rpcn_p2p_filter_rw(rack, &rlen, srv_ip, &rport, mock_p2p_send) == 1);
    assert(s_ovrl_state == 2 && s_ovrl_token == 0);

    /* Valid REG_ACK transitions state -> 3 */
    rack[14] ^= 0xFF;
    memcpy(srv_ip, g_server_ip, 4);
    assert(np_rpcn_p2p_filter_rw(rack, &rlen, srv_ip, &rport, mock_p2p_send) == 1);
    assert(s_ovrl_state == 3 && s_ovrl_token == 0xCAFEBABE12345678ull);

    /* 4. Add a room (100) with peer Enkidu who initially had 0.0.0.0:0 (virtual 198.18.x.y fallback!) */
    RLOCK();
    room_upsert_locked(100, 1, 1);
    r_peer raw_peer;
    memset(&raw_peer, 0, sizeof(raw_peer));
    raw_peer.member_id = 2;
    snprintf(raw_peer.npid, sizeof(raw_peer.npid), "Enkidu");
    peer_init_entry_locked(&s_peers[0], &raw_peer, 100, 0, r_now_ms() - 1500ull);
    s_peer_count = 1;
    RUNLOCK();

    uint8_t sig_ip[4] = {0}; uint16_t sig_port = 0;
    assert(np_rpcn_freeze_peer_endpoint(100, 2, sig_ip, &sig_port) == 1);
    assert(is_virtual_peer_ip(sig_ip) && sig_port == 3658);
    assert(np_rpcn_peer_known(sig_ip) == 1);

    /* Pump sends OVRL_BIND(JOIN, 100) AND RPCN_CMD_REQUEST_SIGNALING_INFOS("Enkidu") */
    g_udp_count = 0;
    g_cmd_count = 0;
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    assert(g_cmd_count == 1 && g_cmds[0].cmd == RPCN_CMD_REQUEST_SIGNALING_INFOS);
    assert(strcmp((const char*)g_cmds[0].body, "Enkidu") == 0);
    assert(g_udp_count >= 1);
    assert(g_udps[0].len == OVRL_BIND_LEN && g_udps[0].data[5] == OVRL_TYPE_BIND);
    assert(g_udps[0].data[14] == OVRL_BIND_JOIN && psnr_get64(g_udps[0].data + 15) == 100ull);

    /* Deliver BIND_ACK(JOIN, 100) */
    uint8_t back[OVRL_BIND_LEN];
    memcpy(back, "OVRL", 4);
    back[4] = 1; back[5] = OVRL_TYPE_BIND_ACK;
    psnr_put64(back + 6, 0xCAFEBABE12345678ull);
    back[14] = OVRL_BIND_JOIN;
    psnr_put64(back + 15, 100ull);
    uint32_t blen = sizeof(back);
    memcpy(srv_ip, g_server_ip, 4); rport = OVRL_DEFAULT_PORT;
    assert(np_rpcn_p2p_filter_rw(back, &blen, srv_ip, &rport, mock_p2p_send) == 1);
    assert(s_rooms[0].relay_bound == 1);

    /* Next pump sends relayed SIGN_CONNECT via OVRL_DATA to Enkidu in room 100 */
    g_udp_count = 0;
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    assert(g_udp_count == 1);
    assert(g_udps[0].len == OVRL_DATA_OUT_HDR_LEN + RPCN_SIGN_PKT_LEN);
    assert(g_udps[0].data[5] == OVRL_TYPE_DATA);
    assert(psnr_get64(g_udps[0].data + 14) == 100ull);
    assert(strcmp((const char*)(g_udps[0].data + 22), "Enkidu") == 0);
    uint32_t scmd = 0;
    assert(rpcn_parse_sign_packet(g_udps[0].data + OVRL_DATA_OUT_HDR_LEN, RPCN_SIGN_PKT_LEN,
                                  &scmd, NULL, NULL, NULL, NULL, NULL) == 1);
    assert(scmd == RPCN_SIG_CONNECT);

    /* 5. Receive relayed SIGN_CONNECT_ACK from Enkidu -> marks relay_connected + use_relay, replies CONFIRM */
    uint8_t in_ovrl[OVRL_DATA_IN_HDR_LEN + RPCN_SIGN_PKT_LEN];
    memcpy(in_ovrl, "OVRL", 4);
    in_ovrl[4] = 1; in_ovrl[5] = OVRL_TYPE_DATA;
    psnr_put64(in_ovrl + 6, 100ull);
    memset(in_ovrl + 14, 0, 16);
    memcpy(in_ovrl + 14, "Enkidu", 6);
    rpcn_build_sign_packet(in_ovrl + OVRL_DATA_IN_HDR_LEN, RPCN_SIG_CONNECT_ACK,
                           111ull, 222ull, g_server_ip, OVRL_DEFAULT_PORT, "Enkidu");
    g_udp_count = 0;
    uint32_t ilen = sizeof(in_ovrl);
    memcpy(srv_ip, g_server_ip, 4); rport = OVRL_DEFAULT_PORT;
    assert(np_rpcn_p2p_filter_rw(in_ovrl, &ilen, srv_ip, &rport, mock_p2p_send) == 1);
    assert(np_rpcn_peer_connected_in_room(100, 2) == 1);
    assert(s_peers[0].relay_connected == 1 && s_peers[0].use_relay == 1 && s_peers[0].direct_connected == 0);
    assert(g_udp_count == 1 && g_udps[0].data[5] == OVRL_TYPE_DATA);
    assert(rpcn_parse_sign_packet(g_udps[0].data + OVRL_DATA_OUT_HDR_LEN, RPCN_SIGN_PKT_LEN,
                                  &scmd, NULL, NULL, NULL, NULL, NULL) == 1 && scmd == RPCN_SIG_CONFIRM);

    /* 6. Outbound game packet to virtual sig_ip:sig_port wraps cleanly in OVRL_DATA */
    const uint8_t game_tx[] = { 0x5D, 0x1B, 0x5D, 0x1B, 0x01, 0x00, 'H', 'I', '!' };
    g_udp_count = 0;
    assert(np_rpcn_p2p_route(game_tx, sizeof(game_tx), sig_ip, sig_port, mock_p2p_send) == 1);
    assert(g_udp_count == 1);
    assert(g_udps[0].len == OVRL_DATA_OUT_HDR_LEN + sizeof(game_tx));
    assert(memcmp(g_udps[0].data + OVRL_DATA_OUT_HDR_LEN, game_tx, sizeof(game_tx)) == 0);

    /* 7. Inbound relayed game packet unwraps in place and reports stable virtual sig_ip:sig_port */
    uint8_t game_rx[128];
    memcpy(game_rx, "OVRL", 4);
    game_rx[4] = 1; game_rx[5] = OVRL_TYPE_DATA;
    psnr_put64(game_rx + 6, 100ull);
    memset(game_rx + 14, 0, 16);
    memcpy(game_rx + 14, "Enkidu", 6);
    memcpy(game_rx + OVRL_DATA_IN_HDR_LEN, game_tx, sizeof(game_tx));
    uint32_t rxlen = OVRL_DATA_IN_HDR_LEN + (uint32_t)sizeof(game_tx);
    memcpy(srv_ip, g_server_ip, 4); rport = OVRL_DEFAULT_PORT;
    assert(np_rpcn_p2p_filter_rw(game_rx, &rxlen, srv_ip, &rport, mock_p2p_send) == 0);
    assert(rxlen == sizeof(game_tx) && memcmp(game_rx, game_tx, sizeof(game_tx)) == 0);
    assert(memcmp(srv_ip, sig_ip, 4) == 0 && rport == sig_port);

    /* Spoofed OVRL_DATA for wrong room (999) MUST be dropped */
    uint8_t spoof[128];
    memcpy(spoof, "OVRL", 4);
    spoof[4] = 1; spoof[5] = OVRL_TYPE_DATA;
    psnr_put64(spoof + 6, 999ull);
    memset(spoof + 14, 0, 16);
    memcpy(spoof + 14, "Enkidu", 6);
    memcpy(spoof + OVRL_DATA_IN_HDR_LEN, game_tx, sizeof(game_tx));
    rxlen = OVRL_DATA_IN_HDR_LEN + (uint32_t)sizeof(game_tx);
    memcpy(srv_ip, g_server_ip, 4); rport = OVRL_DEFAULT_PORT;
    assert(np_rpcn_p2p_filter_rw(spoof, &rxlen, srv_ip, &rport, mock_p2p_send) == 1);

    /* 8. Direct upgrade! Peer sends direct SIGN_CONNECT from 203.0.113.55:44556 ->
     *    direct_connected=1, use_relay=0, outbound translates virtual->direct, inbound translates direct->virtual! */
    uint8_t direct_ip[4] = { 203, 0, 113, 55 };
    uint16_t direct_port = 44556;
    uint8_t dsign[RPCN_SIGN_PKT_LEN];
    rpcn_build_sign_packet(dsign, RPCN_SIG_CONNECT, 999ull, 0, g_local_ip, 3658, "Enkidu");
    uint32_t dlen = sizeof(dsign);
    uint8_t dip_mut[4]; memcpy(dip_mut, direct_ip, 4); uint16_t dport_mut = direct_port;
    assert(np_rpcn_p2p_filter_rw(dsign, &dlen, dip_mut, &dport_mut, mock_p2p_send) == 1);
    assert(s_peers[0].direct_connected == 1 && s_peers[0].use_relay == 0);

    /* Outbound to frozen virtual sig_ip:sig_port now goes DIRECTLY to 203.0.113.55:44556! */
    g_udp_count = 0;
    assert(np_rpcn_p2p_route(game_tx, sizeof(game_tx), sig_ip, sig_port, mock_p2p_send) == 1);
    assert(g_udp_count == 1);
    assert(memcmp(g_udps[0].ip, direct_ip, 4) == 0 && g_udps[0].port == direct_port);
    assert(g_udps[0].len == sizeof(game_tx) && memcmp(g_udps[0].data, game_tx, sizeof(game_tx)) == 0);

    /* Inbound direct game packet from 203.0.113.55:44556 rewrites source back to frozen sig_ip:sig_port! */
    uint8_t direct_rx[32];
    memcpy(direct_rx, game_tx, sizeof(game_tx));
    rxlen = sizeof(game_tx);
    memcpy(dip_mut, direct_ip, 4); dport_mut = direct_port;
    assert(np_rpcn_p2p_filter_rw(direct_rx, &rxlen, dip_mut, &dport_mut, mock_p2p_send) == 0);
    assert(memcmp(dip_mut, sig_ip, 4) == 0 && dport_mut == sig_port);

    printf("  [PASS] test_ovrl_handshake_relay_and_direct_upgrade\n");
}

static void test_multiroom_team_plus_sortie_isolation(void)
{
    reset_all("Gilgamesh");
    s_ovrl_state = 3;
    s_ovrl_token = 0x1122334455667788ull;

    const uint8_t enkidu_ip[4]  = { 198, 51, 100, 41 };
    const uint8_t humbaba_ip[4] = { 198, 51, 100, 42 };

    /* Team Room 100: Gilgamesh(1) + Enkidu(2) */
    RLOCK();
    room_upsert_locked(100, 1, 1);
    r_peer p1 = {0};
    p1.member_id = 2; snprintf(p1.npid, sizeof(p1.npid), "Enkidu");
    memcpy(p1.ip, enkidu_ip, 4); p1.port = 3658;
    peer_init_entry_locked(&s_peers[0], &p1, 100, 0, r_now_ms());
    s_peers[0].direct_connected = 1; s_peers[0].connected = 1;
    s_peer_count = 1;
    RUNLOCK();

    uint8_t team_ip[4]; uint16_t team_port = 0;
    assert(np_rpcn_freeze_peer_endpoint(100, 2, team_ip, &team_port) == 1);
    assert(memcmp(team_ip, enkidu_ip, 4) == 0 && team_port == 3658);

    /* Sortie Room 200 joins concurrently: Enkidu(10) + Humbaba(11) */
    RLOCK();
    room_upsert_locked(200, 9, 10);
    r_peer p2 = {0}, p3 = {0};
    p2.member_id = 10; snprintf(p2.npid, sizeof(p2.npid), "Enkidu");
    memcpy(p2.ip, enkidu_ip, 4); p2.port = 3658;
    peer_init_entry_locked(&s_peers[s_peer_count++], &p2, 200, 0, r_now_ms());
    p3.member_id = 11; snprintf(p3.npid, sizeof(p3.npid), "Humbaba");
    memcpy(p3.ip, humbaba_ip, 4); p3.port = 3658;
    peer_init_entry_locked(&s_peers[s_peer_count++], &p3, 200, 0, r_now_ms());
    RUNLOCK();

    /* Enkidu inherited direct_connected + sig_ip from Team Room into Sortie Room! */
    assert(np_rpcn_peer_connected_in_room(100, 2) == 1);
    assert(np_rpcn_peer_connected_in_room(200, 10) == 1);
    assert(np_rpcn_peer_connected_in_room(200, 11) == 0);

    /* Destroy Sortie Room 200 -> Team Room 100 + Enkidu(2) MUST survive untouched, OVRL_BIND(LEAVE, 200) sent! */
    uint8_t destroy_ntf[8];
    rpcn_put64(destroy_ntf, 200ull);
    rpcn_msg ntf = { RPCN_PKT_NOTIFICATION, RPCN_NTF_ROOM_DESTROYED, 0, 0, destroy_ntf, 8 };
    g_udp_count = 0;
    handle_notification(&ntf, NULL, NULL, mock_p2p_send);

    assert(s_peer_count == 1 && s_peers[0].room_id == 100 && s_peers[0].member_id == 2);
    assert(np_rpcn_peer_connected_in_room(100, 2) == 1);
    assert(np_rpcn_peer_endpoint_in_room(200, 11, team_ip, &team_port) == 0);
    assert(g_udp_count == 1 && g_udps[0].data[5] == OVRL_TYPE_BIND &&
           g_udps[0].data[14] == OVRL_BIND_LEAVE && psnr_get64(g_udps[0].data + 15) == 200ull);

    printf("  [PASS] test_multiroom_team_plus_sortie_isolation\n");
}

static void test_reconnect_cooldown_and_drop_recovery(void)
{
    reset_all("Gilgamesh");
    np_rpcn_disconnect();

    setenv("PS3_NET_ONLINE", "1", 1);
    setenv("RPCN_SERVER", "198.51.100.10:31313", 1);
    np_rpcn_set_credentials("Gilgamesh", "secret", "");

    /* 1. First connect fails -> sets cooldown */
    assert(np_rpcn_connect("NPWR03050_00") == -1);
    assert(g_login_calls == 1);

    /* 2. Immediate retry within 3s is rate-limited (no reconnect storm) */
    assert(np_rpcn_connect("NPWR03050_00") == -1);
    assert(g_login_calls == 1);

    /* 3. After cooldown expires (>3s), reconnect is attempted again (NOT permanently locked!) */
    s_last_connect_fail_ms = r_now_ms() - RPCN_RECONNECT_COOLDOWN_MS - 10ull;
    assert(np_rpcn_connect("NPWR03050_00") == -1);
    assert(g_login_calls == 2);

    /* 4. Dropping an active connection via rpcn_poll() < 0 resets state & allows immediate reconnect */
    s_cli = (rpcn_client*)&g_dummy_cli;
    s_ovrl_state = 3;
    s_ovrl_token = 0x9999ull;
    s_last_connect_fail_ms = r_now_ms();
    g_force_poll_err = 1;
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    assert(s_cli == NULL && s_ovrl_state == 0 && s_ovrl_token == 0 && s_last_connect_fail_ms == 0);
    assert(np_rpcn_connect("NPWR03050_00") == -1);
    assert(g_login_calls == 3);

    unsetenv("RPCN_SERVER");
    unsetenv("PS3_NET_ONLINE");
    printf("  [PASS] test_reconnect_cooldown_and_drop_recovery\n");
}

static uint16_t g_last_left_owner = 0;
static void capture_left_push(const psnr_msg* m)
{
    if (m && m->type == PSNR_MEMBER_LEFT && m->len >= 12) {
        g_last_left_owner = psnr_get16(m->data + 10);
    }
}

static void test_relay_inheritance_scoring_and_owner_migration(void)
{
    reset_all("Gilgamesh");
    uint64_t now = r_now_ms();
    RLOCK();
    s_cli = (rpcn_client*)&g_dummy_cli;
    s_ovrl_state = 3;
    s_ovrl_token = 0x5555666677778888ull;
    s_ovrl_last_ack_ms = now;
    s_ovrl_next_keepalive_ms = now + 60000ull;
    s_next_probe_ms = now + 60000ull;
    s_ext_ip[0] = 203; s_ext_ip[1] = 0; s_ext_ip[2] = 113; s_ext_ip[3] = 55;
    s_ext_ip_valid = 1;
    snprintf(s_self_npid, sizeof(s_self_npid), "Gilgamesh");

    /* 1. Same-WAN (hairpin) peer starts OVRL after RPCN_RELAY_FAST_MS (200ms), not 1000ms */
    r_room* rm1 = room_upsert_locked(500, 16, 16);
    rm1->relay_bound = 1;
    r_peer raw;
    memset(&raw, 0, sizeof(raw));
    raw.member_id = 33;
    snprintf(raw.npid, sizeof(raw.npid), "Enkidu");
    memcpy(raw.ip, s_ext_ip, 4);
    raw.port = 7424;
    peer_init_entry_locked(&s_peers[0], &raw, 500, 0, now - RPCN_RELAY_FAST_MS - 10ull);
    s_peer_count = 1;
    RUNLOCK();

    g_udp_count = 0;
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    int saw_ovrl_sign = 0;
    for (int i = 0; i < g_udp_count; i++) {
        if (g_udps[i].port == OVRL_DEFAULT_PORT && g_udps[i].len == OVRL_DATA_OUT_HDR_LEN + RPCN_SIGN_PKT_LEN)
            saw_ovrl_sign = 1;
    }
    assert(saw_ovrl_sign);

    /* 2. Receiving OVRL_TYPE_DATA on room 500 even if relay_bound was 0 (lost BIND_ACK) sets relay_bound=1 */
    RLOCK();
    rm1->relay_bound = 0;
    RUNLOCK();
    {
        uint8_t spkt[RPCN_SIGN_PKT_LEN];
        rpcn_build_sign_packet(spkt, RPCN_SIG_CONNECT_ACK, 1, 2, g_server_ip, OVRL_DEFAULT_PORT, "Enkidu");
        uint8_t pkt[OVRL_DATA_IN_HDR_LEN + RPCN_SIGN_PKT_LEN];
        memcpy(pkt, "OVRL", 4); pkt[4] = 1; pkt[5] = OVRL_TYPE_DATA;
        psnr_put64(pkt + 6, 500ull);
        memset(pkt + 14, 0, 16); memcpy(pkt + 14, "Enkidu", 6);
        memcpy(pkt + OVRL_DATA_IN_HDR_LEN, spkt, sizeof(spkt));
        uint32_t plen = sizeof(pkt);
        uint8_t fip[4]; memcpy(fip, g_server_ip, 4);
        uint16_t fport = OVRL_DEFAULT_PORT;
        assert(np_rpcn_p2p_filter_rw(pkt, &plen, fip, &fport, mock_p2p_send) == 1);
    }
    RLOCK();
    assert(rm1->relay_bound == 1);
    assert(s_peers[0].relay_connected == 1 && s_peers[0].use_relay == 1);
    RUNLOCK();

    /* 3. Joining room 501 inherits use_relay=1 AND starts OVRL SIGN immediately (elapsed=0) */
    RLOCK();
    r_room* rm2 = room_upsert_locked(501, 16, 16);
    rm2->relay_bound = 1;
    peer_init_entry_locked(&s_peers[1], &raw, 501, 0, r_now_ms());
    s_peer_count = 2;
    assert(s_peers[1].use_relay == 1 && s_peers[1].relay_connected == 0);
    RUNLOCK();

    g_udp_count = 0;
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    int saw_r501_sign = 0;
    for (int i = 0; i < g_udp_count; i++) {
        if (g_udps[i].port == OVRL_DEFAULT_PORT && g_udps[i].len == OVRL_DATA_OUT_HDR_LEN + RPCN_SIGN_PKT_LEN &&
            psnr_get64(g_udps[i].data + 14) == 501ull)
            saw_r501_sign = 1;
    }
    assert(saw_r501_sign);

    /* 4. np_rpcn_p2p_route prefers OVRL-connected room even when an unconnected bound room sits at index 0 */
    RLOCK();
    r_peer tmp = s_peers[0];
    s_peers[0] = s_peers[1]; /* index 0: room 501, relay_bound=1, relay_connected=0, use_relay=0 */
    s_peers[0].use_relay = 0;
    s_peers[1] = tmp;        /* index 1: room 500, relay_bound=1, relay_connected=1, use_relay=1 */
    RUNLOCK();
    g_udp_count = 0;
    const uint8_t game_payload[4] = { 0xDE, 0xAD, 0xBE, 0xEF };
    assert(np_rpcn_p2p_route(game_payload, sizeof(game_payload), s_ext_ip, 7424, mock_p2p_send) == 1);
    assert(g_udp_count == 1 && g_udps[0].port == OVRL_DEFAULT_PORT);
    assert(psnr_get64(g_udps[0].data + 14) == 500ull);

    /* 5. Direct game datagram upgrades ALL concurrent rooms sharing that peer */
    {
        uint8_t dgram[16] = { 1, 2, 3, 4, 5, 6, 7, 8 };
        uint32_t dlen = 8;
        uint8_t fip[4]; memcpy(fip, s_ext_ip, 4);
        uint16_t fport = 7424;
        assert(np_rpcn_p2p_filter_rw(dgram, &dlen, fip, &fport, mock_p2p_send) == 0);
        RLOCK();
        assert(s_peers[0].direct_connected == 1 && s_peers[0].use_relay == 0);
        assert(s_peers[1].direct_connected == 1 && s_peers[1].use_relay == 0);
        RUNLOCK();
    }

    /* 6. RPCN_NTF_USER_LEFT_ROOM when owner leaves picks MINIMUM remaining member_id (matching BTreeMap) */
    RLOCK();
    memset(s_peers, 0, sizeof(s_peers));
    s_peer_count = 0;
    r_room* rm3 = room_upsert_locked(600, 33, 16);
    (void)rm3;
    s_peers[0].room_id = 600; s_peers[0].member_id = 16; snprintf(s_peers[0].npid, 17, "Owner");
    s_peers[1].room_id = 600; s_peers[1].member_id = 40; snprintf(s_peers[1].npid, 17, "Peer40");
    s_peers[2].room_id = 600; s_peers[2].member_id = 22; snprintf(s_peers[2].npid, 17, "Peer22");
    s_peers[3].room_id = 600; s_peers[3].member_id = 33; snprintf(s_peers[3].npid, 17, "Gilgamesh");
    s_peer_count = 4;
    RUNLOCK();
    {
        /* Build RPCN_NTF_USER_LEFT_ROOM: room_id(8 LE) | pb_len(4 LE) | { 1: { 3: member_id=16 } } */
        uint8_t mem_pb[2] = { (3u << 3) | 0u, 16u };
        uint8_t upd_pb[8] = { (1u << 3) | 2u, 2u, mem_pb[0], mem_pb[1] };
        uint8_t ntf_buf[32];
        rpcn_put64(ntf_buf, 600ull);
        rpcn_put32(ntf_buf + 8, 4u);
        memcpy(ntf_buf + 12, upd_pb, 4);
        rpcn_msg ntf;
        memset(&ntf, 0, sizeof(ntf));
        ntf.pkt_type = RPCN_PKT_NOTIFICATION;
        ntf.cmd = RPCN_NTF_USER_LEFT_ROOM;
        ntf.data = ntf_buf;
        ntf.len = 16u;
        g_last_left_owner = 0;
        handle_notification(&ntf, capture_left_push, NULL, mock_p2p_send);
        assert(g_last_left_owner == 22u); /* minimum remaining member_id, NOT array-first 40! */
    }

    printf("  [PASS] test_relay_inheritance_scoring_and_owner_migration\n");
}

/* ---- Link health: RTT, liveness, resume detection, auto-reconnect ---- */

static uint64_t g_kicked[8];
static int      g_kicked_count = 0;
static void capture_push(const psnr_msg* m)
{
    if (m->type == PSNR_KICKED && m->len == 8 && g_kicked_count < 8) {
        g_kicked[g_kicked_count++] = psnr_get64(m->data);
    }
}

/* Advance time in steps small enough that the pump never sees a stall. */
static void run_for(uint64_t ms, np_rpcn_push_fn push)
{
    while (ms > 0) {
        uint64_t step = ms > 4000ull ? 4000ull : ms;
        s_test_skew_ms += step;
        ms -= step;
        np_rpcn_pump(push, NULL, mock_p2p_send);
    }
}

/* Pump in small steps until the next UDP 3657 probe goes out; returns the time waited. */
static uint64_t wait_next_probe(void)
{
    int before = g_udp_count;
    uint64_t waited = 0;
    while (g_udp_count == before) {
        assert(waited < 20000ull);
        s_test_skew_ms += 250ull;
        waited += 250ull;
        np_rpcn_pump(NULL, NULL, mock_p2p_send);
    }
    return waited;
}

static void feed_probe_reply(void)
{
    uint8_t rep[9] = { 0, 0, 0, 203, 0, 113, 7, 0x0E, 0x4A };
    uint8_t from[4];
    uint32_t len = sizeof(rep);
    uint16_t port = RPCN_SIGNALING_PORT;
    memcpy(from, g_server_ip, 4);
    assert(np_rpcn_p2p_filter_rw(rep, &len, from, &port, mock_p2p_send) == 1);
}

static int count_cmd(uint16_t cmd)
{
    int n = 0;
    for (int i = 0; i < g_cmd_count; i++) if (g_cmds[i].cmd == cmd) n++;
    return n;
}

static void test_rtt_from_udp_probe(void)
{
    reset_all("Gilgamesh");
    setenv("RPCN_RELAY_PORT", "0", 1);
    np_rpcn_net_status st;
    np_rpcn_get_net_status(&st);
    assert(st.connected && st.rtt_ms == -1 && st.rtt_last_ms == -1 && st.reply_age_ms == -1);

    /* Probes on the 1 s retry schedule (server not heard yet) are not timed: a reply
     * cannot be matched to the probe that caused it. */
    s_next_probe_ms = 0;
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    assert(g_udp_count == 1 && g_udps[0].port == RPCN_SIGNALING_PORT && g_udps[0].data[0] == 0xAA);
    s_test_skew_ms += 900;
    feed_probe_reply();
    np_rpcn_get_net_status(&st);
    assert(s_probed_ok == 1 && st.rtt_ms == -1 && st.rtt_last_ms == -1);
    assert(st.reply_age_ms >= 0 && st.reply_age_ms < 50);

    /* An untimed immediate probe (np_rpcn_send_probe_now) is not a sample either. */
    np_rpcn_send_probe_now(mock_p2p_send);
    s_test_skew_ms += 700;
    feed_probe_reply();
    np_rpcn_get_net_status(&st);
    assert(st.rtt_ms == -1);

    /* First steady-state probe: the reply lands 37 ms later. */
    (void)wait_next_probe();
    s_test_skew_ms += 37;
    feed_probe_reply();
    np_rpcn_get_net_status(&st);
    assert(st.rtt_last_ms >= 37 && st.rtt_last_ms < 80 && st.rtt_ms == st.rtt_last_ms);

    /* A stray duplicate reply is not a new sample. */
    s_test_skew_ms += 400;
    feed_probe_reply();
    np_rpcn_get_net_status(&st);
    assert(st.rtt_last_ms < 80 && s_rtt_count == 1);

    /* A slow sample raises "last" but the reported RTT stays the best recent one. */
    (void)wait_next_probe();
    s_test_skew_ms += 180;
    feed_probe_reply();
    np_rpcn_get_net_status(&st);
    assert(st.rtt_last_ms >= 180 && st.rtt_last_ms < 230 && st.rtt_ms < 80 && s_rtt_count == 2);

    /* Four slow samples push the fast one out of the window. */
    for (int i = 0; i < RPCN_RTT_SAMPLES; i++) {
        /* Once answered, probes settle on RPCN_PROBE_INTERVAL_MS (the RTT sample rate). */
        uint64_t waited = wait_next_probe();
        assert(waited + 400ull >= RPCN_PROBE_INTERVAL_MS && waited <= RPCN_PROBE_INTERVAL_MS);
        s_test_skew_ms += 150;
        feed_probe_reply();
    }
    np_rpcn_get_net_status(&st);
    assert(st.rtt_ms >= 150 && st.rtt_ms < 200);
    unsetenv("RPCN_RELAY_PORT");
    printf("  [PASS] test_rtt_from_udp_probe\n");
}

static void test_liveness_check_and_silent_link_drop(void)
{
    reset_all("Gilgamesh");
    setenv("RPCN_RELAY_PORT", "0", 1);
    np_rpcn_net_status st;

    /* Quiet but recent: nothing is sent. */
    run_for(RPCN_LIVE_IDLE_MS - 4000ull, NULL);
    assert(count_cmd(RPCN_CMD_GET_WORLD_LIST) == 0);

    /* Silent past the idle limit: exactly one liveness request, link marked suspect. */
    run_for(8000ull, NULL);
    assert(count_cmd(RPCN_CMD_GET_WORLD_LIST) == 1);
    np_rpcn_get_net_status(&st);
    assert(st.connected && st.link_suspect && !st.reconnecting);

    /* The reply clears suspicion and is swallowed (no handler ever sees it). */
    uint8_t wl[8] = { 0, 0, 0, 1, 0, 1, 0, 1 };
    push_poll_msg(RPCN_PKT_REPLY, RPCN_CMD_GET_WORLD_LIST, s_live_pkt_id, 0, wl, sizeof(wl));
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    np_rpcn_get_net_status(&st);
    assert(st.connected && !st.link_suspect && s_live_swallow_id == 0 && g_poll_count == 0);

    /* Silent again and this time no reply: the session is dropped after the timeout. */
    g_cmd_count = 0;
    run_for(RPCN_LIVE_IDLE_MS + 2000ull, NULL);
    assert(count_cmd(RPCN_CMD_GET_WORLD_LIST) == 1 && s_cli != NULL);
    run_for(RPCN_LIVE_TIMEOUT_MS - 4000ull, NULL);
    assert(s_cli != NULL);
    run_for(8000ull, NULL);
    np_rpcn_get_net_status(&st);
    assert(s_cli == NULL && !st.connected && st.reconnecting && st.drops == 1 && st.rtt_ms == -1);
    np_rpcn_disconnect();
    unsetenv("RPCN_RELAY_PORT");
    printf("  [PASS] test_liveness_check_and_silent_link_drop\n");
}

static int g_dead_replies = 0;
static void count_dead_reply(void* user, const psnr_msg* reply)
{
    (void)user;
    if (reply && reply->type == 0 && reply->len == 0) g_dead_replies++;
}

static void test_stall_with_reply_waiting_keeps_session(void)
{
    reset_all("Gilgamesh");
    setenv("RPCN_RELAY_PORT", "0", 1);
    np_rpcn_pump(NULL, NULL, mock_p2p_send);

    /* A long load stalls the pump: the link is checked with the short resume timeout. */
    s_test_skew_ms += RPCN_PUMP_GAP_MS + 1000ull;
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    assert(count_cmd(RPCN_CMD_GET_WORLD_LIST) == 1 && s_live_pkt_id != 0);

    /* The server answers at once, but a second hitch keeps the pump away for longer than
     * that timeout. The reply waiting in the socket must win over the stale clock. */
    uint8_t wl[8] = { 0, 0, 0, 1, 0, 1, 0, 1 };
    push_poll_msg(RPCN_PKT_REPLY, RPCN_CMD_GET_WORLD_LIST, s_live_pkt_id, 0, wl, sizeof(wl));
    s_test_skew_ms += RPCN_LIVE_RESUME_TIMEOUT_MS + 1000ull;
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    np_rpcn_net_status st;
    np_rpcn_get_net_status(&st);
    assert(s_cli != NULL && st.connected && st.drops == 0 && !st.link_suspect);
    np_rpcn_disconnect();
    unsetenv("RPCN_RELAY_PORT");
    printf("  [PASS] test_stall_with_reply_waiting_keeps_session\n");
}

static void test_silent_drop_fails_pending_requests_and_kicks_rooms(void)
{
    reset_all("Gilgamesh");
    setenv("RPCN_RELAY_PORT", "0", 1);
    g_kicked_count = 0;
    g_dead_replies = 0;

    /* In a room with two requests in flight when the link goes silently dead. */
    RLOCK();
    room_upsert_locked(0x3333ull, 1, 1);
    assert(alloc_pend_locked(7001, PSNR_LEAVE_ROOM, count_dead_reply, NULL, NULL) >= 0);
    assert(alloc_pend_locked(7002, PSNR_LEAVE_ROOM, count_dead_reply, NULL, NULL) >= 0);
    RUNLOCK();
    run_for(RPCN_LIVE_IDLE_MS + 2000ull, capture_push);
    assert(s_cli != NULL && g_dead_replies == 0);
    run_for(RPCN_LIVE_TIMEOUT_MS + 4000ull, capture_push);
    assert(s_cli == NULL);

    /* Both requests fail promptly (not after the 30 s expiry), nothing stays in the table
     * for a later session's packet IDs to collide with, and the room is reported gone. */
    np_rpcn_pump(capture_push, NULL, mock_p2p_send);
    assert(g_dead_replies == 2 && s_dead_count == 0);
    for (int i = 0; i < RPCN_PENDING_MAX; i++) assert(s_pend[i].pkt_id == 0);
    assert(g_kicked_count == 1 && g_kicked[0] == 0x3333ull);
    np_rpcn_disconnect();
    unsetenv("RPCN_RELAY_PORT");
    printf("  [PASS] test_silent_drop_fails_pending_requests_and_kicks_rooms\n");
}

static void test_resume_from_sleep_checks_link_immediately(void)
{
    reset_all("Gilgamesh");
    setenv("RPCN_RELAY_PORT", "0", 1);
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    assert(count_cmd(RPCN_CMD_GET_WORLD_LIST) == 0);

    /* Machine suspended for 10 minutes: the monotonic clock barely moves, the wall clock jumps. */
    s_test_suspend_ms += 600000ull;
    s_test_skew_ms += 16;
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    assert(count_cmd(RPCN_CMD_GET_WORLD_LIST) == 1);
    assert(s_live_timeout_ms == RPCN_LIVE_RESUME_TIMEOUT_MS && s_cli != NULL);

    /* A second pump right after must not see another "resume". */
    s_test_skew_ms += 16;
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    assert(count_cmd(RPCN_CMD_GET_WORLD_LIST) == 1);

    /* Dead link: dropped after the short resume timeout rather than 20 s + 10 s. */
    run_for(RPCN_LIVE_RESUME_TIMEOUT_MS + 1000ull, NULL);
    assert(s_cli == NULL && s_auto_reconnect == 1);
    np_rpcn_disconnect();

    /* A long pump stall (no suspend) is treated the same way. */
    reset_all("Gilgamesh");
    setenv("RPCN_RELAY_PORT", "0", 1);
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    s_test_skew_ms += RPCN_PUMP_GAP_MS + 500ull;
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    assert(count_cmd(RPCN_CMD_GET_WORLD_LIST) == 1 && s_cli != NULL);
    np_rpcn_disconnect();
    unsetenv("RPCN_RELAY_PORT");
    printf("  [PASS] test_resume_from_sleep_checks_link_immediately\n");
}

static void test_drop_kicks_rooms_and_reconnects_in_background(void)
{
    reset_all("Gilgamesh");
    setenv("RPCN_RELAY_PORT", "0", 1);
    setenv("PS3_NET_ONLINE", "1", 1);
    setenv("RPCN_SERVER", "198.51.100.10:31313", 1);
    np_rpcn_set_credentials("Gilgamesh", "secret", "");
    g_kicked_count = 0;
    np_rpcn_net_status st;

    /* In a Team Room and a Sortie Room when the transport dies. */
    RLOCK();
    room_upsert_locked(0x1111ull, 1, 1);
    room_upsert_locked(0x2222ull, 2, 1);
    RUNLOCK();
    g_force_poll_err = 1;
    np_rpcn_pump(capture_push, NULL, mock_p2p_send);
    np_rpcn_get_net_status(&st);
    assert(s_cli == NULL && st.reconnecting && st.drops == 1);

    /* The title hears about both rooms exactly once. */
    np_rpcn_pump(capture_push, NULL, mock_p2p_send);
    np_rpcn_pump(capture_push, NULL, mock_p2p_send);
    assert(g_kicked_count == 2);
    assert((g_kicked[0] == 0x1111ull && g_kicked[1] == 0x2222ull) ||
           (g_kicked[0] == 0x2222ull && g_kicked[1] == 0x1111ull));

    /* Server unreachable: attempts back off (4 s, 8 s, ...) and never storm. */
    assert(g_login_calls == 0);
    run_for(1200ull, capture_push);
    assert(g_login_calls == 1);
    run_for(3000ull, capture_push);
    assert(g_login_calls == 1);
    run_for(1500ull, capture_push);
    assert(g_login_calls == 2);
    run_for(7000ull, capture_push);
    assert(g_login_calls == 2);
    np_rpcn_get_net_status(&st);
    assert(st.reconnecting && st.reconnect_attempts == 2 && !st.connected);

    /* Server back: the next attempt lands and everything is clean again. */
    g_login_ok = 1;
    run_for(2000ull, capture_push);
    np_rpcn_get_net_status(&st);
    assert(g_login_calls == 3 && st.connected && !st.reconnecting && st.reconnect_attempts == 0);
    assert(strcmp(s_self_npid, "Gilgamesh") == 0 && s_peer_count == 0 && g_kicked_count == 2);
    char err[64];
    np_rpcn_last_error(err, sizeof(err));
    assert(err[0] == '\0');

    /* No further logins once connected. */
    run_for(12000ull, capture_push);
    assert(g_login_calls == 3);

    np_rpcn_disconnect();
    unsetenv("RPCN_SERVER");
    unsetenv("PS3_NET_ONLINE");
    unsetenv("RPCN_RELAY_PORT");
    printf("  [PASS] test_drop_kicks_rooms_and_reconnects_in_background\n");
}

static void test_requested_disconnect_is_final(void)
{
    reset_all("Gilgamesh");
    setenv("RPCN_RELAY_PORT", "0", 1);
    setenv("PS3_NET_ONLINE", "1", 1);
    setenv("RPCN_SERVER", "198.51.100.10:31313", 1);
    np_rpcn_set_credentials("Gilgamesh", "secret", "");
    np_rpcn_net_status st;

    /* Lost, then the user signs out: no background reconnect afterwards. */
    g_force_poll_err = 1;
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    assert(s_auto_reconnect == 1);
    np_rpcn_disconnect();
    g_login_ok = 1;
    run_for(40000ull, NULL);
    np_rpcn_get_net_status(&st);
    assert(g_login_calls == 0 && !st.connected && !st.reconnecting);

    /* A disconnect that lands while a connect is in flight wins: the late session is discarded. */
    g_login_disconnects = 1;
    assert(np_rpcn_connect("NPWR03050_00") == -1);
    assert(g_login_calls == 1 && s_cli == NULL && s_auto_reconnect == 0);
    g_login_disconnects = 0;

    /* A background reconnect that only gets going after the sign-out does nothing. */
    assert(np_rpcn_connect(NULL) == -1 && g_login_calls == 1 && s_connecting == 0);

    /* A superseded connect that then FAILS must not touch the newer state: no cooldown,
     * no error text, and it must not clear another attempt's "connecting" flag. */
    g_login_ok = 0;
    g_login_disconnects = 1;
    s_last_connect_fail_ms = 0;
    s_last_err[0] = '\0';
    assert(np_rpcn_connect("NPWR03050_00") == -1);
    assert(g_login_calls == 2 && s_last_connect_fail_ms == 0 && s_last_err[0] == '\0');
    g_login_disconnects = 0;
    g_login_ok = 1;

    /* After giving up (attempt cap), auto-reconnect stops but a title-driven connect still works. */
    g_login_ok = 0;
    s_cli = (rpcn_client*)&g_dummy_cli;
    s_last_tcp_rx_ms = r_now_ms();
    g_force_poll_err = 1;
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    g_login_calls = 0;
    run_for((uint64_t)(RPCN_AUTO_RECONNECT_MAX + 4) * 30000ull, NULL);
    np_rpcn_get_net_status(&st);
    assert(g_login_calls == RPCN_AUTO_RECONNECT_MAX && !st.reconnecting && !st.connected);
    g_login_ok = 1;
    s_last_connect_fail_ms = 0;
    assert(np_rpcn_connect("NPWR03050_00") == 0);
    np_rpcn_disconnect();

    unsetenv("RPCN_SERVER");
    unsetenv("PS3_NET_ONLINE");
    unsetenv("RPCN_RELAY_PORT");
    printf("  [PASS] test_requested_disconnect_is_final\n");
}

int main(void)
{
    printf("Running RPCN multi-room, reconnect & OVRL v1 relay unit tests...\n");
    test_ovrl_handshake_relay_and_direct_upgrade();
    test_multiroom_team_plus_sortie_isolation();
    test_reconnect_cooldown_and_drop_recovery();
    test_relay_inheritance_scoring_and_owner_migration();
    test_rtt_from_udp_probe();
    test_liveness_check_and_silent_link_drop();
    test_resume_from_sleep_checks_link_immediately();
    test_stall_with_reply_waiting_keeps_session();
    test_silent_drop_fails_pending_requests_and_kicks_rooms();
    test_drop_kicks_rooms_and_reconnects_in_background();
    test_requested_disconnect_is_final();
    printf("ALL RPCN MULTI-ROOM & OVRL RELAY TESTS PASSED!\n");
    return 0;
}
