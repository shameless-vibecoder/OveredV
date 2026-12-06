#include "acv_world.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

#ifdef _WIN32
#  include <process.h>
static void set_env_var(const char* k, const char* v)
{
    _putenv_s(k, v ? v : "");
}
static int current_pid() { return _getpid(); }
#else
#  include <unistd.h>
static void set_env_var(const char* k, const char* v)
{
    if (v) setenv(k, v, 1);
    else unsetenv(k);
}
static int current_pid() { return static_cast<int>(getpid()); }
#endif

static void test_parse_endpoint()
{
    std::string host;
    uint16_t port = 0;

    assert(acv::parse_world_server_endpoint("127.0.0.1:50017", host, port));
    assert(host == "127.0.0.1" && port == 50017);

    assert(acv::parse_world_server_endpoint("world.overed.link:50017", host, port));
    assert(host == "world.overed.link" && port == 50017);

    assert(acv::parse_world_server_endpoint("a:1", host, port));
    assert(host == "a" && port == 1);

    assert(acv::parse_world_server_endpoint("example.com:65535", host, port));
    assert(host == "example.com" && port == 65535);

    /* Reject malformed endpoints */
    assert(!acv::parse_world_server_endpoint(nullptr, host, port));
    assert(!acv::parse_world_server_endpoint("", host, port));
    assert(!acv::parse_world_server_endpoint("127.0.0.1", host, port));
    assert(!acv::parse_world_server_endpoint(":50017", host, port));
    assert(!acv::parse_world_server_endpoint("127.0.0.1:", host, port));
    assert(!acv::parse_world_server_endpoint("127.0.0.1:0", host, port));
    assert(!acv::parse_world_server_endpoint("127.0.0.1:65536", host, port));
    assert(!acv::parse_world_server_endpoint("127.0.0.1:05001", host, port));
    assert(!acv::parse_world_server_endpoint("127.0.0.1:50017abc", host, port));
    assert(!acv::parse_world_server_endpoint("[::1]:50017", host, port));
    assert(!acv::parse_world_server_endpoint("bad host:50017", host, port));
    assert(!acv::parse_world_server_endpoint("-bad:50017", host, port));
    assert(!acv::parse_world_server_endpoint(".bad:50017", host, port));
    assert(!acv::parse_world_server_endpoint("bad-:50017", host, port));
    assert(!acv::parse_world_server_endpoint("host:50017\n", host, port));
}

static void test_validate_pem()
{
    const std::string good_spki =
        "-----BEGIN PUBLIC KEY-----\n"
        "MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAtesttesttesttesttest\n"
        "-----END PUBLIC KEY-----\n";
    assert(acv::validate_world_pubkey_pem(good_spki));

    const std::string good_rsa =
        "-----BEGIN RSA PUBLIC KEY-----\n"
        "MIIBCgKCAQEAtesttesttesttesttesttesttesttesttesttesttesttesttest\n"
        "-----END RSA PUBLIC KEY-----\n";
    assert(acv::validate_world_pubkey_pem(good_rsa));

    assert(!acv::validate_world_pubkey_pem(""));
    assert(!acv::validate_world_pubkey_pem("not a key"));
    assert(!acv::validate_world_pubkey_pem(
        "-----BEGIN PRIVATE KEY-----\n"
        "MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQtesttesttest\n"
        "-----END PRIVATE KEY-----\n"));

    std::string with_nul = good_spki;
    with_nul.push_back('\0');
    assert(!acv::validate_world_pubkey_pem(with_nul));

    std::string too_big = "-----BEGIN PUBLIC KEY-----\n" +
                          std::string(5000, 'A') +
                          "\n-----END PUBLIC KEY-----\n";
    assert(!acv::validate_world_pubkey_pem(too_big));

    /* Reversed markers or trailing private-key block must be rejected */
    assert(!acv::validate_world_pubkey_pem(
        "-----END PUBLIC KEY-----\n"
        "MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAtesttesttesttesttest\n"
        "-----BEGIN PUBLIC KEY-----\n"));
    assert(!acv::validate_world_pubkey_pem(
        good_rsa +
        "-----BEGIN PRIVATE KEY-----\nAAAA\n-----END PRIVATE KEY-----\n"));
}

static void test_env_loading()
{
    set_env_var("ACV_WORLD_SERVER", nullptr);
    set_env_var("ACV_WORLD_PUBKEY", nullptr);
    set_env_var("ACV_WORLD_TRACE", nullptr);

    /* Default OFF */
    auto cfg = acv::load_world_config_from_env();
    assert(!cfg.enabled);
    assert(!cfg.trace);

    /* Missing pubkey -> stays OFF */
    set_env_var("ACV_WORLD_SERVER", "127.0.0.1:50017");
    cfg = acv::load_world_config_from_env();
    assert(!cfg.enabled);

    /* Valid server + valid PEM file -> ON */
    const std::string pem_path =
        std::string("test_acv_world_pub_") + std::to_string(current_pid()) + ".pem";
    {
        std::ofstream f(pem_path, std::ios::binary);
        f << "-----BEGIN PUBLIC KEY-----\n"
             "MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAtesttesttesttesttest\n"
             "-----END PUBLIC KEY-----\n";
    }
    set_env_var("ACV_WORLD_PUBKEY", pem_path.c_str());
    set_env_var("ACV_WORLD_TRACE", "1");
    cfg = acv::load_world_config_from_env();
    assert(cfg.enabled);
    assert(cfg.trace);
    assert(cfg.gate_host == "127.0.0.1");
    assert(cfg.gate_port == 50017);
    assert(!cfg.pubkey_pem.empty());

    std::remove(pem_path.c_str());

    /* Missing file -> OFF */
    cfg = acv::load_world_config_from_env();
    assert(!cfg.enabled);

    set_env_var("ACV_WORLD_SERVER", nullptr);
    set_env_var("ACV_WORLD_PUBKEY", nullptr);
    set_env_var("ACV_WORLD_TRACE", nullptr);
}

int main()
{
    test_parse_endpoint();
    test_validate_pem();
    test_env_loading();
    std::printf("[test_acv_world] all tests passed\n");
    return 0;
}
