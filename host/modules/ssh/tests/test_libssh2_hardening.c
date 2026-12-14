/*
 * Regression tests for the security fixes applied to the vendored libssh2
 * 1.11.1 (vendor/PATCHES, "Security fixes"). They drive libssh2's packet
 * reader directly: a session is given real negotiated methods with fixed
 * keys, and the "server" is a receive callback that hands over crafted bytes,
 * the same bytes a hostile server (or a man in the middle before the host key
 * is checked) can send before authentication.
 *
 * Built against libssh2's private headers (src/libssh2_priv.h), like
 * libssh2's own unit tests; run by `make test` and, under ASan, `make SAN=1
 * test`. Without the fixes the ETM test writes past a heap buffer (ASan
 * stops the run) and the EXT_INFO test spins for billions of iterations.
 */

#include "libssh2_priv.h"
#include "mac.h"
#include "transport.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static int checks, failures;

#define CHECK(cond, ...)                                                                           \
    do {                                                                                           \
        checks++;                                                                                  \
        if (!(cond)) {                                                                             \
            failures++;                                                                            \
            fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);                        \
            fprintf(stderr, " " __VA_ARGS__);                                                      \
            fprintf(stderr, "\n");                                                                 \
        }                                                                                          \
    } while (0)

/* ---- the scripted server ------------------------------------------------------------------- */

static unsigned char wire[256];
static size_t wire_len, wire_pos;

static LIBSSH2_RECV_FUNC(scripted_recv)
{
    (void)socket;
    (void)flags;
    (void)abstract;
    if (wire_pos == wire_len)
        return -EAGAIN;
    size_t n = wire_len - wire_pos < length ? wire_len - wire_pos : length;
    memcpy(buffer, wire + wire_pos, n);
    wire_pos += n;
    return (ssize_t)n;
}

static void script(const unsigned char *bytes, size_t len)
{
    memcpy(wire, bytes, len);
    wire_len = len;
    wire_pos = 0;
}

static LIBSSH2_SESSION *scripted_session(void)
{
    LIBSSH2_SESSION *session = libssh2_session_init();
    if (session) {
        libssh2_session_callback_set2(session, LIBSSH2_CALLBACK_RECV,
                                      (libssh2_cb_generic *)scripted_recv);
        libssh2_session_set_blocking(session, 0);
    }
    return session;
}

static const LIBSSH2_CRYPT_METHOD *crypt_method(const char *name)
{
    for (const LIBSSH2_CRYPT_METHOD **m = libssh2_crypt_methods(); *m; m++)
        if (strcmp((*m)->name, name) == 0)
            return *m;
    return NULL;
}

static const LIBSSH2_MAC_METHOD *mac_method(const char *name)
{
    for (const LIBSSH2_MAC_METHOD **m = _libssh2_mac_methods(); *m; m++)
        if (strcmp((*m)->name, name) == 0)
            return *m;
    return NULL;
}

/* Key material as kex.c hands it over: allocated by the session, and owned by
 * the method afterwards unless it sets the free flag. */
static unsigned char *key_material(LIBSSH2_SESSION *session, int byte)
{
    unsigned char *k = LIBSSH2_ALLOC(session, 64);
    if (k)
        memset(k, byte, 64);
    return k;
}

static void release(LIBSSH2_SESSION *session, unsigned char *k, int free_it)
{
    if (k && free_it)
        LIBSSH2_FREE(session, k);
}

/* Installs `name` as the negotiated server-to-client cipher, keyed with a
 * fixed IV and secret, as kex.c does after NEWKEYS. */
static int use_remote_crypt(LIBSSH2_SESSION *session, const char *name)
{
    const LIBSSH2_CRYPT_METHOD *method = crypt_method(name);
    if (!method)
        return -1;
    unsigned char *iv = key_material(session, 0x11), *secret = key_material(session, 0x22);
    int free_iv = 1, free_secret = 1;
    int rc = iv && secret ? method->init(session, method, iv, &free_iv, secret, &free_secret, 0,
                                         &session->remote.crypt_abstract)
                          : -1;
    release(session, iv, free_iv);
    release(session, secret, free_secret);
    if (rc)
        return -1;
    session->remote.crypt = method;
    session->state |= LIBSSH2_STATE_NEWKEYS;
    return 0;
}

static int use_remote_mac(LIBSSH2_SESSION *session, const char *name)
{
    const LIBSSH2_MAC_METHOD *method = mac_method(name);
    if (!method)
        return -1;
    unsigned char *key = key_material(session, 0x33);
    int free_key = 1;
    int rc = key ? method->init(session, key, &free_key, &session->remote.mac_abstract) : -1;
    release(session, key, free_key);
    if (rc)
        return -1;
    session->remote.mac = method;
    return 0;
}

static void store_u32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

/* ---- tests ---------------------------------------------------------------------------------- */

/* CVE-2026-66035: with an encrypt-then-MAC MAC the server authenticates the
 * ciphertext, so a packet_length shorter than one cipher block passes the MAC
 * check; libssh2 then decrypted a whole block into a buffer of
 * packet_length bytes. The packet must be refused instead. */
static void test_etm_packet_shorter_than_a_block(void)
{
    LIBSSH2_SESSION *session = scripted_session();
    CHECK(session != NULL);
    if (!session)
        return;
    CHECK(use_remote_crypt(session, "aes128-ctr") == 0);
    CHECK(use_remote_mac(session, "hmac-sha2-256-etm@openssh.com") == 0);
    if (!session->remote.crypt || !session->remote.mac) {
        libssh2_session_free(session);
        return;
    }

    /* uint32 packet_length = 1, one byte of "ciphertext", then the MAC the
     * server computes over both (sequence number 0) */
    const LIBSSH2_MAC_METHOD *mac = session->remote.mac;
    unsigned char packet[4 + 1 + MAX_MACSIZE];
    store_u32(packet, 1);
    packet[4] = 0x5a;
    CHECK(mac->hash(session, packet + 5, 0, packet, 5, NULL, 0,
                    &session->remote.mac_abstract) == 0);
    script(packet, 5 + mac->mac_len);
    /* libssh2 1.11.1 range-checks an ETM packet against the packet_length of
     * the packet before it (it reads the new one just after the check); in a
     * real session that is SSH_MSG_NEWKEYS, 12 bytes */
    session->packet.packet_length = 12;

    int rc = _libssh2_transport_read(session);
    CHECK(rc == LIBSSH2_ERROR_DECRYPT, "rc %d", rc);
    libssh2_session_free(session);
}

/* CVE-2026-55200: with chacha20-poly1305 (a cipher that needs the whole
 * packet) the packet_length the server sends was used before any upper
 * bound; a length above LIBSSH2_PACKET_MAXPAYLOAD must be refused before
 * libssh2 sizes a buffer from it. */
static void test_full_packet_cipher_length_above_the_cap(void)
{
    static const uint32_t lengths[] = {LIBSSH2_PACKET_MAXPAYLOAD + 1, 0xfffffff0u, 0xffffffffu};
    for (size_t i = 0; i < sizeof lengths / sizeof lengths[0]; i++) {
        LIBSSH2_SESSION *session = scripted_session();
        CHECK(session != NULL);
        if (!session)
            return;
        CHECK(use_remote_crypt(session, "chacha20-poly1305@openssh.com") == 0);
        if (!session->remote.crypt) {
            libssh2_session_free(session);
            return;
        }

        /* the length field is a ChaCha20 stream under the header key: find
         * the keystream for sequence number 0 by decrypting zeros, then
         * encrypt the length the "server" wants */
        unsigned char zeros[4] = {0}, packet[64];
        unsigned int keystream = 0;
        CHECK(session->remote.crypt->get_len(session, 0, zeros, sizeof zeros, &keystream,
                                             &session->remote.crypt_abstract) == 0);
        store_u32(packet, lengths[i] ^ keystream);
        memset(packet + 4, 0, sizeof packet - 4);
        script(packet, sizeof packet);

        int rc = _libssh2_transport_read(session);
        CHECK(rc == LIBSSH2_ERROR_OUT_OF_BOUNDARY, "length %u: rc %d", lengths[i], rc);
        CHECK(session->packet.payload == NULL || session->packet.total_num == 0,
              "length %u: a buffer was sized from it", lengths[i]);
        libssh2_session_free(session);
    }
}

/* CVE-2026-55199: an SSH_MSG_EXT_INFO that announces 0xffffffff extensions
 * but carries none made libssh2 loop over the missing strings 4 billion
 * times, before authentication. Parsing must stop at the end of the data. */
static void test_ext_info_with_missing_extensions(void)
{
    LIBSSH2_SESSION *session = scripted_session();
    CHECK(session != NULL);
    if (!session)
        return;
    unsigned char *data = LIBSSH2_ALLOC(session, 5);
    CHECK(data != NULL);
    if (!data) {
        libssh2_session_free(session);
        return;
    }
    data[0] = SSH_MSG_EXT_INFO;
    store_u32(data + 1, 0xffffffffu);

    clock_t start = clock();
    int rc = _libssh2_packet_add(session, data, 5, LIBSSH2_MAC_CONFIRMED, 0); /* frees data */
    double seconds = (double)(clock() - start) / CLOCKS_PER_SEC;
    CHECK(rc == 0, "rc %d", rc);
    CHECK(seconds < 0.5, "%.2f s of CPU", seconds);
    CHECK(session->server_sign_algorithms == NULL);
    libssh2_session_free(session);
}

int main(int argc, char **argv)
{
    struct {
        const char *name;
        void (*run)(void);
    } tests[] = {
        {"etm_packet_shorter_than_a_cipher_block_is_refused", test_etm_packet_shorter_than_a_block},
        {"full_packet_cipher_length_above_the_cap_is_refused",
         test_full_packet_cipher_length_above_the_cap},
        {"ext_info_announcing_missing_extensions_stops_at_the_data",
         test_ext_info_with_missing_extensions},
    };
    if (libssh2_init(0) != 0) {
        fprintf(stderr, "libssh2_init failed\n");
        return 1;
    }
    int passed = 0, total = 0;
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (argc > 1 && !strstr(tests[i].name, argv[1]))
            continue;
        int before = failures;
        tests[i].run();
        total++;
        if (failures == before)
            passed++;
        fprintf(stderr, "%s %s\n", failures == before ? "ok  " : "FAIL", tests[i].name);
    }
    fprintf(stderr, "%d/%d libssh2 hardening tests passed (%d checks, %d failed)\n", passed, total,
            checks, failures);
    libssh2_exit();
    return failures ? 1 : 0;
}
