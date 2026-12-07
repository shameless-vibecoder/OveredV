/*
 * Unit tests for Patch 0065: RPCN cross-subnet RFC 1918 LAN & double-NAT P2P signaling.
 *
 * Includes np_rpcn.c directly to exercise the real peer_ip_allowed(), UDP 3657
 * external-IP learning, and np_rpcn_p2p_filter() SIGN v3 double-NAT / hairpin
 * peer endpoint matching against real ps3_net.c + rpcn.c.
 */
#include "ps3emu/ps3_tls.h"
#include "rpcn/np_rpcn.c"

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

/* Minimal mock rpcn_client internals (matches rpcn.c layout only via public accessors:
 * we stub rpcn_local_ipv4 / rpcn_server_ipv4 via wrapper hooks? No — rpcn.c defines them,
 * so instead we link rpcn_pb + sign helpers directly via stubbed rpcn.h functions!) */
static uint8_t g_mock_local_ip[4]  = { 192, 168, 1, 100 };
static uint8_t g_mock_server_ip[4] = { 198, 51, 100, 10 };
static int     g_dummy_cli_obj     = 1;

void rpcn_local_ipv4(const rpcn_client* c, uint8_t ip[4])
{
    if (c) memcpy(ip, g_mock_local_ip, 4);
    else memset(ip, 0, 4);
}
void rpcn_server_ipv4(const rpcn_client* c, uint8_t ip[4])
{
    if (c) memcpy(ip, g_mock_server_ip, 4);
    else memset(ip, 0, 4);
}
void rpcn_close(rpcn_client* c) { (void)c; }
uint64_t rpcn_send(rpcn_client* c, uint16_t cmd, const void* body, uint32_t len)
{
    (void)c; (void)cmd; (void)body; (void)len;
    return 0;
}
int rpcn_poll(rpcn_client* c, rpcn_msg* out) { (void)c; (void)out; return 0; }
int rpcn_wait_reply(rpcn_client* c, uint64_t id, rpcn_msg* out, int ms)
{
    (void)c; (void)id; (void)out; (void)ms;
    return -1;
}
void rpcn_msg_free(rpcn_msg* m) { (void)m; }
rpcn_client* rpcn_connect_login(const char* host, uint16_t port,
                                const char* u, const char* p, const char* t,
                                int insec, rpcn_login_info* out, char* err, size_t ecap)
{
    (void)host; (void)port; (void)u; (void)p; (void)t; (void)insec; (void)out;
    if (err && ecap) snprintf(err, ecap, "stub");
    return NULL;
}
void rpcn_probe_packet(const rpcn_client* c, uint8_t out[RPCN_UDP_PROBE_LEN])
{
    (void)c;
    memset(out, 0, RPCN_UDP_PROBE_LEN);
}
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

static int      g_sent_count = 0;
static uint32_t g_sent_cmd = 0;
static uint8_t  g_sent_ip[4] = {0};
static uint16_t g_sent_port = 0;

static void mock_p2p_send(const void* data, size_t len, const uint8_t ip[4], uint16_t port)
{
    g_sent_count++;
    memcpy(g_sent_ip, ip, 4);
    g_sent_port = port;
    g_sent_cmd = 0;
    (void)rpcn_parse_sign_packet((const uint8_t*)data, len, &g_sent_cmd, NULL, NULL, NULL, NULL, NULL);
}

static void reset_state(const uint8_t own_ip[4], const char* self_name)
{
    memcpy(g_mock_local_ip, own_ip, 4);
    s_cli = (rpcn_client*)&g_dummy_cli_obj;
    snprintf(s_self_npid, sizeof(s_self_npid), "%s", self_name);
    s_peer_count = 0;
    memset(s_peers, 0, sizeof(s_peers));
    s_probed_ok = 0;
    s_ext_ip_valid = 0;
    memset(s_ext_ip, 0, sizeof(s_ext_ip));
    s_sig_rl_window_ms = 0;
    s_sig_rl_count = 0;
    g_sent_count = 0;
    g_sent_cmd = 0;
}

static void test_cross_subnet_rfc1918_peer_allowance(void)
{
    unsetenv("PS3_NET_LAN");
    unsetenv("PSNR_SERVER");
    unsetenv("PS3_NET_SIGNIN");
    unsetenv("PS3_NET_HOSTS");

    const uint8_t own_lan[4]    = { 192, 168, 1, 50 };
    const uint8_t same_sub[4]   = { 192, 168, 1, 77 };
    const uint8_t other_192[4]  = { 192, 168, 2, 42 };
    const uint8_t other_10[4]   = { 10, 0, 5, 19 };
    const uint8_t other_172[4]  = { 172, 16, 4, 9 };
    const uint8_t pub_ip[4]     = { 203, 0, 113, 25 };
    const uint8_t loopback[4]   = { 127, 0, 0, 1 };
    const uint8_t metadata[4]   = { 169, 254, 169, 254 };
    const uint8_t bcast[4]      = { 192, 168, 2, 255 };
    const uint8_t netaddr[4]    = { 192, 168, 2, 0 };
    const uint8_t mcast[4]      = { 224, 0, 0, 1 };
    const uint8_t cgnat[4]      = { 100, 64, 0, 5 };

    /* Client behind home NAT (192.168.1.50): cross-subnet RFC 1918 peers allowed */
    reset_state(own_lan, "PilotA");
    assert(peer_ip_allowed(same_sub, "same subnet") == 1);
    assert(peer_ip_allowed(other_192, "cross 192.168") == 1);
    assert(peer_ip_allowed(other_10, "cross 10/8") == 1);
    assert(peer_ip_allowed(other_172, "cross 172.16/12") == 1);
    assert(peer_ip_allowed(pub_ip, "public peer") == 1);

    /* SSRF / invalid ranges MUST remain blocked */
    assert(peer_ip_allowed(loopback, "loopback") == 0);
    assert(peer_ip_allowed(metadata, "metadata") == 0);
    assert(peer_ip_allowed(bcast, "broadcast") == 0);
    assert(peer_ip_allowed(netaddr, "netaddr") == 0);
    assert(peer_ip_allowed(mcast, "multicast") == 0);
    assert(peer_ip_allowed(cgnat, "cgnat") == 0);

    /* Direct public-IP client (not behind NAT) MUST still reject RFC 1918 peers */
    reset_state(pub_ip, "PublicHost");
    assert(peer_ip_allowed(other_192, "pub->rfc1918") == 0);
    assert(peer_ip_allowed(other_10, "pub->10/8") == 0);
    assert(peer_ip_allowed(pub_ip, "pub->pub") == 1);

    /* Strict ps3_net_ip_allowed() itself remains unchanged (/24 only for non-RPCN) */
    assert(ps3_net_ip_allowed(same_sub, own_lan, "strict") == 1);
    assert(ps3_net_ip_allowed(other_192, own_lan, "strict") == 0);

    printf("  [PASS] test_cross_subnet_rfc1918_peer_allowance\n");
}

static void test_double_nat_and_hairpin_sign_matching(void)
{
    const uint8_t host_lan[4]       = { 192, 168, 2, 42 };
    const uint8_t guest_inner[4]    = { 192, 168, 1, 50 };
    const uint8_t guest_nat_gw[4]   = { 192, 168, 2, 11 };
    const uint8_t attacker_lan[4]   = { 192, 168, 2, 99 };
    const uint8_t shared_wan[4]     = { 203, 0, 113, 88 };
    const uint8_t random_pub[4]     = { 198, 51, 100, 77 };

    /* 1. Double-NAT: Host on 192.168.2.42 received Guest's inner LAN IP 192.168.1.50 from RPCN;
     *    Guest's SIGN_CONNECT arrives NATted from secondary router WAN 192.168.2.11:41234. */
    reset_state(host_lan, "HostDeck");
    s_peer_count = 1;
    s_peers[0].member_id = 36;
    snprintf(s_peers[0].npid, sizeof(s_peers[0].npid), "GuestPC");
    memcpy(s_peers[0].ip, guest_inner, 4);
    s_peers[0].port = 3658;
    s_peers[0].connected = 0;

    uint8_t pkt[RPCN_SIGN_PKT_LEN];
    rpcn_build_sign_packet(pkt, RPCN_SIG_CONNECT, 12345ull, 0, host_lan, 3658, "GuestPC");
    assert(np_rpcn_p2p_filter(pkt, sizeof(pkt), guest_nat_gw, 41234, mock_p2p_send) == 1);
    assert(g_sent_count == 1 && g_sent_cmd == RPCN_SIG_CONNECT_ACK);
    assert(memcmp(g_sent_ip, guest_nat_gw, 4) == 0 && g_sent_port == 41234);
    assert(np_rpcn_peer_connected(36) == 1);
    uint8_t ep_ip[4] = {0}; uint16_t ep_port = 0;
    assert(np_rpcn_peer_endpoint(36, ep_ip, &ep_port) == 1);
    assert(memcmp(ep_ip, guest_nat_gw, 4) == 0 && ep_port == 41234);
    assert(np_rpcn_peer_known(guest_nat_gw) == 1);

    /* 2. Once connected, another IP claiming the same npid MUST NOT hijack the peer endpoint */
    g_sent_count = 0;
    rpcn_build_sign_packet(pkt, RPCN_SIG_CONNECT, 99999ull, 0, host_lan, 3658, "GuestPC");
    assert(np_rpcn_p2p_filter(pkt, sizeof(pkt), attacker_lan, 55555, mock_p2p_send) == 1);
    assert(g_sent_count == 0);
    assert(np_rpcn_peer_endpoint(36, ep_ip, &ep_port) == 1);
    assert(memcmp(ep_ip, guest_nat_gw, 4) == 0 && ep_port == 41234);

    /* 3. Unknown callsign MUST NOT match even from a valid RFC 1918 address */
    rpcn_build_sign_packet(pkt, RPCN_SIG_CONNECT, 77777ull, 0, host_lan, 3658, "Stranger");
    assert(np_rpcn_p2p_filter(pkt, sizeof(pkt), attacker_lan, 55555, mock_p2p_send) == 1);
    assert(g_sent_count == 0);

    /* 4. Hairpin NAT: learn own external IP via UDP 3657 probe reply; accept initial SIGN
     *    arriving from our own hairpinned WAN IP, but reject unrelated public IPs. */
    reset_state(host_lan, "HostDeck");
    uint8_t probe_rep[9] = { 0, 0, 0, shared_wan[0], shared_wan[1], shared_wan[2], shared_wan[3], 0x0E, 0x4A };
    assert(np_rpcn_p2p_filter(probe_rep, sizeof(probe_rep), g_mock_server_ip, RPCN_SIGNALING_PORT, mock_p2p_send) == 1);
    assert(s_probed_ok == 1 && s_ext_ip_valid == 1 && memcmp(s_ext_ip, shared_wan, 4) == 0);

    s_peer_count = 1;
    s_peers[0].member_id = 40;
    snprintf(s_peers[0].npid, sizeof(s_peers[0].npid), "HairpinPeer");
    memcpy(s_peers[0].ip, guest_inner, 4);
    s_peers[0].port = 3658;
    s_peers[0].connected = 0;

    /* Unrelated public IP must be refused */
    rpcn_build_sign_packet(pkt, RPCN_SIG_CONNECT, 111ull, 0, host_lan, 3658, "HairpinPeer");
    assert(np_rpcn_p2p_filter(pkt, sizeof(pkt), random_pub, 3658, mock_p2p_send) == 1);
    assert(g_sent_count == 0 && np_rpcn_peer_connected(40) == 0);

    /* Own hairpinned WAN IP must succeed */
    assert(np_rpcn_p2p_filter(pkt, sizeof(pkt), shared_wan, 49001, mock_p2p_send) == 1);
    assert(g_sent_count == 1 && g_sent_cmd == RPCN_SIG_CONNECT_ACK);
    assert(np_rpcn_peer_connected(40) == 1);
    assert(np_rpcn_peer_endpoint(40, ep_ip, &ep_port) == 1);
    assert(memcmp(ep_ip, shared_wan, 4) == 0 && ep_port == 49001);

    printf("  [PASS] test_double_nat_and_hairpin_sign_matching\n");
}

int main(void)
{
    printf("Running RPCN cross-subnet LAN & double-NAT P2P unit tests...\n");
    test_cross_subnet_rfc1918_peer_allowance();
    test_double_nat_and_hairpin_sign_matching();
    printf("ALL RPCN CROSS-SUBNET LAN TESTS PASSED!\n");
    return 0;
}
