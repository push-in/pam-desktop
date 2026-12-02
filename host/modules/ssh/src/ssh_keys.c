/* User keys, as russh 0.65 decode_secret_key (src/keys/format/mod.rs) and
 * ssh-key 0.7 read them, and their signatures for libssh2. */
#include "ssh_keys.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <mbedtls/aes.h>
#include <mbedtls/asn1.h>
#include <mbedtls/base64.h>
#include <mbedtls/bignum.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/des.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/entropy.h>
#include <mbedtls/gcm.h>
#include <mbedtls/md.h>
#include <mbedtls/md5.h>
#include <mbedtls/oid.h>
#include <mbedtls/pk.h>
#include <mbedtls/pkcs5.h>
#include <mbedtls/rsa.h>
#include <mbedtls/sha1.h>
#include <mbedtls/sha256.h>
#include <mbedtls/sha512.h>

#include "monocypher-ed25519.h"
#include "monocypher.h"

/* libssh2 (bcrypt_pbkdf.c) and mbedTLS (rsa_internal.h) internals */
int _libssh2_bcrypt_pbkdf(const char *pass, size_t passlen, const uint8_t *salt, size_t saltlen,
                          uint8_t *key, size_t keylen, unsigned int rounds);
int mbedtls_rsa_parse_key(mbedtls_rsa_context *rsa, const unsigned char *key, size_t keylen);

typedef enum { KEY_OK = 0, KEY_ENCRYPTED, KEY_UNREADABLE } key_status;
typedef enum { KIND_ED25519 = 1, KIND_ECDSA, KIND_RSA } key_kind;

struct ssh_key {
    key_kind kind;
    char type[24];
    uint8_t *blob;
    size_t blob_length;
    uint8_t ed25519[64]; /* seed || public */
    mbedtls_pk_context pk;
    bool has_pk;
    mbedtls_ecp_group_id curve;
};

/* ---- randomness for RSA blinding and ECDSA -------------------------------------- */

static pthread_mutex_t rng_lock = PTHREAD_MUTEX_INITIALIZER;
static mbedtls_entropy_context entropy;
static mbedtls_ctr_drbg_context drbg;
static bool rng_ready;

static int rng(void *context, unsigned char *out, size_t length)
{
    (void)context;
    pthread_mutex_lock(&rng_lock);
    int rc = -1;
    if (!rng_ready) {
        mbedtls_entropy_init(&entropy);
        mbedtls_ctr_drbg_init(&drbg);
        static const char personal[] = "pam-ssh-keys";
        if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
                                  (const unsigned char *)personal, sizeof(personal) - 1) == 0)
            rng_ready = true;
    }
    if (rng_ready)
        rc = mbedtls_ctr_drbg_random(&drbg, out, length);
    pthread_mutex_unlock(&rng_lock);
    return rc;
}

/* ---- SSH wire reading and writing -------------------------------------------------- */

typedef struct reader {
    const uint8_t *at;
    size_t left;
} reader;

static bool read_u32(reader *r, uint32_t *out)
{
    if (r->left < 4)
        return false;
    *out = ((uint32_t)r->at[0] << 24) | ((uint32_t)r->at[1] << 16) | ((uint32_t)r->at[2] << 8) |
           r->at[3];
    r->at += 4;
    r->left -= 4;
    return true;
}

static bool read_string(reader *r, const uint8_t **out, size_t *length)
{
    uint32_t n;
    if (!read_u32(r, &n) || n > r->left)
        return false;
    *out = r->at;
    *length = n;
    r->at += n;
    r->left -= n;
    return true;
}

static bool read_bytes(reader *r, size_t n, const uint8_t **out)
{
    if (n > r->left)
        return false;
    *out = r->at;
    r->at += n;
    r->left -= n;
    return true;
}

static bool string_is(const uint8_t *s, size_t n, const char *text)
{
    return n == strlen(text) && memcmp(s, text, n) == 0;
}

/* An mpint as ssh-encoding decodes it (no unnecessary leading zero), raw. */
static bool read_mpint_raw(reader *r, const uint8_t **out, size_t *length)
{
    if (!read_string(r, out, length))
        return false;
    if (*length >= 1 && (*out)[0] == 0 && (*length == 1 || (*out)[1] < 0x80))
        return false;
    return true;
}

/* A positive mpint (Mpint::as_positive_bytes): its magnitude. */
static bool read_mpint(reader *r, const uint8_t **out, size_t *length)
{
    if (!read_mpint_raw(r, out, length))
        return false;
    if (*length && ((*out)[0] & 0x80))
        return false;
    if (*length && (*out)[0] == 0) {
        (*out)++;
        (*length)--;
    }
    return true;
}

typedef struct buffer {
    uint8_t *data;
    size_t length, capacity;
    bool failed;
} buffer;

static void put(buffer *b, const void *bytes, size_t n)
{
    if (b->failed)
        return;
    if (b->length + n > b->capacity) {
        size_t capacity = b->capacity ? b->capacity : 128;
        while (capacity < b->length + n)
            capacity *= 2;
        uint8_t *grown = realloc(b->data, capacity);
        if (!grown) {
            b->failed = true;
            return;
        }
        b->data = grown;
        b->capacity = capacity;
    }
    if (n)
        memcpy(b->data + b->length, bytes, n);
    b->length += n;
}

static void put_u32(buffer *b, uint32_t v)
{
    uint8_t bytes[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
    put(b, bytes, 4);
}

static void put_string(buffer *b, const void *bytes, size_t n)
{
    put_u32(b, (uint32_t)n);
    put(b, bytes, n);
}

static void put_text(buffer *b, const char *text) { put_string(b, text, strlen(text)); }

static void put_mpint(buffer *b, const uint8_t *bytes, size_t n)
{
    while (n && bytes[0] == 0) {
        bytes++;
        n--;
    }
    bool pad = n && (bytes[0] & 0x80);
    put_u32(b, (uint32_t)(n + (pad ? 1 : 0)));
    if (pad)
        put(b, "", 1);
    put(b, bytes, n);
}

static void wipe_buffer(buffer *b)
{
    if (b->data) {
        crypto_wipe(b->data, b->capacity);
        free(b->data);
    }
    memset(b, 0, sizeof(*b));
}

/* ---- keys from their parts ------------------------------------------------------------ */

static ssh_key *key_new(key_kind kind)
{
    ssh_key *key = calloc(1, sizeof(*key));
    if (key)
        key->kind = kind;
    return key;
}

void ssh_key_free(ssh_key *key)
{
    if (!key)
        return;
    if (key->has_pk)
        mbedtls_pk_free(&key->pk);
    free(key->blob);
    crypto_wipe(key, sizeof(*key));
    free(key);
}

static bool take_blob(ssh_key *key, buffer *b)
{
    if (b->failed) {
        free(b->data);
        return false;
    }
    key->blob = b->data;
    key->blob_length = b->length;
    return true;
}

static ssh_key *ed25519_key(const uint8_t seed[32], const uint8_t *expected_public)
{
    ssh_key *key = key_new(KIND_ED25519);
    if (!key)
        return NULL;
    uint8_t copy[32], public_key[32];
    memcpy(copy, seed, 32);
    crypto_ed25519_key_pair(key->ed25519, public_key, copy);
    if (expected_public && memcmp(expected_public, public_key, 32) != 0) {
        ssh_key_free(key);
        return NULL;
    }
    snprintf(key->type, sizeof(key->type), "ssh-ed25519");
    buffer b = {0};
    put_text(&b, "ssh-ed25519");
    put_string(&b, public_key, 32);
    if (!take_blob(key, &b)) {
        ssh_key_free(key);
        return NULL;
    }
    return key;
}

static const char *curve_name(mbedtls_ecp_group_id id)
{
    switch (id) {
    case MBEDTLS_ECP_DP_SECP256R1: return "nistp256";
    case MBEDTLS_ECP_DP_SECP384R1: return "nistp384";
    case MBEDTLS_ECP_DP_SECP521R1: return "nistp521";
    default: return NULL;
    }
}

static size_t field_size(mbedtls_ecp_group_id id)
{
    return id == MBEDTLS_ECP_DP_SECP256R1 ? 32 : id == MBEDTLS_ECP_DP_SECP384R1 ? 48 : 66;
}

/* the blob of a parsed EC or RSA key in key->pk; false when unsupported */
static bool pk_blob(ssh_key *key)
{
    buffer b = {0};
    if (mbedtls_pk_get_type(&key->pk) == MBEDTLS_PK_RSA) {
        mbedtls_rsa_context *rsa = mbedtls_pk_rsa(key->pk);
        mbedtls_mpi n, e;
        mbedtls_mpi_init(&n);
        mbedtls_mpi_init(&e);
        bool ok = mbedtls_rsa_export(rsa, &n, NULL, NULL, NULL, &e) == 0;
        size_t nl = mbedtls_mpi_size(&n), el = mbedtls_mpi_size(&e);
        uint8_t *nb = malloc(nl ? nl : 1), *eb = malloc(el ? el : 1);
        ok = ok && nb && eb && mbedtls_mpi_write_binary(&n, nb, nl) == 0 &&
             mbedtls_mpi_write_binary(&e, eb, el) == 0;
        if (ok) {
            key->kind = KIND_RSA;
            snprintf(key->type, sizeof(key->type), "ssh-rsa");
            put_text(&b, "ssh-rsa");
            put_mpint(&b, eb, el);
            put_mpint(&b, nb, nl);
        }
        free(nb);
        free(eb);
        mbedtls_mpi_free(&n);
        mbedtls_mpi_free(&e);
        if (!ok)
            return false;
        return take_blob(key, &b);
    }
    if (mbedtls_pk_get_type(&key->pk) != MBEDTLS_PK_ECKEY)
        return false;
    mbedtls_ecp_keypair *ec = mbedtls_pk_ec(key->pk);
    mbedtls_ecp_group_id id = mbedtls_ecp_keypair_get_group_id(ec);
    const char *name = curve_name(id);
    if (!name)
        return false;
    uint8_t point[1 + 2 * 66];
    size_t length = 0;
    if (mbedtls_ecp_write_public_key(ec, MBEDTLS_ECP_PF_UNCOMPRESSED, &length, point,
                                     sizeof(point)) != 0)
        return false;
    key->kind = KIND_ECDSA;
    key->curve = id;
    snprintf(key->type, sizeof(key->type), "ecdsa-sha2-%s", name);
    put_text(&b, key->type);
    put_text(&b, name);
    put_string(&b, point, length);
    return take_blob(key, &b);
}

static ssh_key *ecdsa_key(mbedtls_ecp_group_id id, const uint8_t *d, size_t d_length,
                          const uint8_t *expected_point, size_t expected_length)
{
    if (d_length > field_size(id))
        return NULL;
    ssh_key *key = key_new(KIND_ECDSA);
    if (!key)
        return NULL;
    mbedtls_pk_init(&key->pk);
    key->has_pk = true;
    uint8_t scalar[66] = {0};
    size_t size = field_size(id);
    memcpy(scalar + size - d_length, d, d_length);
    bool ok = mbedtls_pk_setup(&key->pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) == 0 &&
              mbedtls_ecp_read_key(id, mbedtls_pk_ec(key->pk), scalar, size) == 0 &&
              mbedtls_ecp_keypair_calc_public(mbedtls_pk_ec(key->pk), rng, NULL) == 0 && pk_blob(key);
    crypto_wipe(scalar, sizeof(scalar));
    if (ok && expected_point) {
        /* the point in the blob: string type, string curve, string point */
        reader r = {key->blob, key->blob_length};
        const uint8_t *s, *point;
        size_t n, point_length;
        ok = read_string(&r, &s, &n) && read_string(&r, &s, &n) &&
             read_string(&r, &point, &point_length) && point_length == expected_length &&
             memcmp(point, expected_point, point_length) == 0;
    }
    if (!ok) {
        ssh_key_free(key);
        return NULL;
    }
    return key;
}

static ssh_key *rsa_key(const uint8_t *n, size_t nl, const uint8_t *e, size_t el, const uint8_t *d,
                        size_t dl, const uint8_t *p, size_t pl, const uint8_t *q, size_t ql)
{
    ssh_key *key = key_new(KIND_RSA);
    if (!key)
        return NULL;
    mbedtls_pk_init(&key->pk);
    key->has_pk = true;
    bool ok = mbedtls_pk_setup(&key->pk, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA)) == 0;
    if (ok) {
        mbedtls_rsa_context *rsa = mbedtls_pk_rsa(key->pk);
        ok = mbedtls_rsa_import_raw(rsa, n, nl, p, pl, q, ql, d, dl, e, el) == 0 &&
             mbedtls_rsa_complete(rsa) == 0 && mbedtls_rsa_check_privkey(rsa) == 0 && pk_blob(key);
    }
    if (!ok) {
        ssh_key_free(key);
        return NULL;
    }
    return key;
}

/* ---- OpenSSH (ssh-key PrivateKey::from_bytes + decrypt) ---------------------------------- */

typedef struct cipher_info {
    const char *name;
    size_t key, iv, block, tag;
} cipher_info;

static const cipher_info CIPHERS[] = {
    {"none", 0, 0, 8, 0},
    {"aes128-cbc", 16, 16, 16, 0},
    {"aes192-cbc", 24, 16, 16, 0},
    {"aes256-cbc", 32, 16, 16, 0},
    {"aes128-ctr", 16, 16, 16, 0},
    {"aes192-ctr", 24, 16, 16, 0},
    {"aes256-ctr", 32, 16, 16, 0},
    {"aes128-gcm@openssh.com", 16, 12, 16, 16},
    {"aes256-gcm@openssh.com", 32, 12, 16, 16},
    {"chacha20-poly1305@openssh.com", 64, 0, 8, 16},
    {"3des-cbc", 24, 8, 8, 0},
};

static const cipher_info *find_cipher(const uint8_t *name, size_t length)
{
    for (size_t i = 0; i < sizeof(CIPHERS) / sizeof(CIPHERS[0]); i++)
        if (string_is(name, length, CIPHERS[i].name))
            return &CIPHERS[i];
    return NULL;
}

static bool decrypt(const cipher_info *c, const uint8_t *key, const uint8_t *iv, uint8_t *data,
                    size_t length, const uint8_t *tag)
{
    const char *name = c->name;
    bool ok = false;
    if (strstr(name, "-cbc") && name[0] == 'a') {
        mbedtls_aes_context aes;
        mbedtls_aes_init(&aes);
        uint8_t v[16];
        memcpy(v, iv, 16);
        ok = mbedtls_aes_setkey_dec(&aes, key, (unsigned)c->key * 8) == 0 &&
             mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_DECRYPT, length, v, data, data) == 0;
        mbedtls_aes_free(&aes);
    } else if (strstr(name, "-ctr")) {
        mbedtls_aes_context aes;
        mbedtls_aes_init(&aes);
        uint8_t counter[16], stream[16];
        size_t offset = 0;
        memcpy(counter, iv, 16);
        ok = mbedtls_aes_setkey_enc(&aes, key, (unsigned)c->key * 8) == 0 &&
             mbedtls_aes_crypt_ctr(&aes, length, &offset, counter, stream, data, data) == 0;
        mbedtls_aes_free(&aes);
    } else if (strstr(name, "-gcm")) {
        mbedtls_gcm_context gcm;
        mbedtls_gcm_init(&gcm);
        ok = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, (unsigned)c->key * 8) == 0 &&
             mbedtls_gcm_auth_decrypt(&gcm, length, iv, c->iv, NULL, 0, tag, 16, data, data) == 0;
        mbedtls_gcm_free(&gcm);
    } else if (strncmp(name, "chacha20", 8) == 0) {
        /* OpenSSH cipher-chachapoly with sequence number 0: the Poly1305 key
         * is the first ChaCha20 block, the payload starts at block 1 */
        uint8_t nonce[8] = {0}, poly_key[64] = {0}, mac[16];
        crypto_chacha20_djb(poly_key, poly_key, sizeof(poly_key), key, nonce, 0);
        crypto_poly1305(mac, data, length, poly_key);
        ok = crypto_verify16(mac, tag) == 0;
        if (ok)
            crypto_chacha20_djb(data, data, length, key, nonce, 1);
        crypto_wipe(poly_key, sizeof(poly_key));
    } else if (strcmp(name, "3des-cbc") == 0) {
        mbedtls_des3_context des;
        mbedtls_des3_init(&des);
        uint8_t v[8];
        memcpy(v, iv, 8);
        ok = mbedtls_des3_set3key_dec(&des, key) == 0 &&
             mbedtls_des3_crypt_cbc(&des, MBEDTLS_DES_DECRYPT, length, v, data, data) == 0;
        mbedtls_des3_free(&des);
    }
    return ok;
}

/* KeypairData::decode, checkints, comment and padding; the public key in
 * front of it must be the same key. */
static ssh_key *private_section(const uint8_t *data, size_t length, size_t block,
                                size_t max_padding, const uint8_t *public_blob, size_t public_length)
{
    if (length % block != 0)
        return NULL;
    reader r = {data, length};
    uint32_t check1, check2;
    const uint8_t *type;
    size_t type_length;
    if (!read_u32(&r, &check1) || !read_u32(&r, &check2) || check1 != check2 ||
        !read_string(&r, &type, &type_length))
        return NULL;
    ssh_key *key = NULL;
    if (string_is(type, type_length, "ssh-ed25519")) {
        const uint8_t *pub, *secret;
        size_t pl, sl;
        if (read_string(&r, &pub, &pl) && pl == 32 && read_string(&r, &secret, &sl) && sl == 64 &&
            memcmp(secret + 32, pub, 32) == 0)
            key = ed25519_key(secret, pub);
    } else if (type_length > 11 && memcmp(type, "ecdsa-sha2-", 11) == 0) {
        const uint8_t *curve, *point, *d;
        size_t cl, ql, dl;
        mbedtls_ecp_group_id id = MBEDTLS_ECP_DP_NONE;
        if (read_string(&r, &curve, &cl) && read_string(&r, &point, &ql) &&
            read_mpint(&r, &d, &dl)) {
            if (string_is(curve, cl, "nistp256"))
                id = MBEDTLS_ECP_DP_SECP256R1;
            else if (string_is(curve, cl, "nistp384"))
                id = MBEDTLS_ECP_DP_SECP384R1;
            else if (string_is(curve, cl, "nistp521"))
                id = MBEDTLS_ECP_DP_SECP521R1;
            if (id != MBEDTLS_ECP_DP_NONE && type_length - 11 == cl &&
                memcmp(type + 11, curve, cl) == 0)
                key = ecdsa_key(id, d, dl, point, ql);
        }
    } else if (string_is(type, type_length, "ssh-rsa")) {
        const uint8_t *n, *e, *d, *iqmp, *p, *q;
        size_t nl, el, dl, il, pl, ql;
        if (read_mpint(&r, &n, &nl) && read_mpint(&r, &e, &el) && read_mpint(&r, &d, &dl) &&
            read_mpint(&r, &iqmp, &il) && read_mpint(&r, &p, &pl) && read_mpint(&r, &q, &ql))
            key = rsa_key(n, nl, e, el, d, dl, p, pl, q, ql);
    }
    if (!key)
        return NULL;
    const uint8_t *comment;
    size_t comment_length;
    bool ok = read_string(&r, &comment, &comment_length) && r.left <= max_padding;
    for (size_t i = 0; ok && i < r.left; i++)
        if (r.at[i] != (uint8_t)(i + 1))
            ok = false;
    if (ok && (key->blob_length != public_length || memcmp(key->blob, public_blob, public_length) != 0))
        ok = false;
    if (!ok) {
        ssh_key_free(key);
        return NULL;
    }
    return key;
}

static key_status decode_openssh(const uint8_t *data, size_t length, const char *pass,
                                 size_t pass_length, ssh_key **out)
{
    static const char MAGIC[] = "openssh-key-v1";
    if (length < sizeof(MAGIC) || memcmp(data, MAGIC, sizeof(MAGIC)) != 0)
        return KEY_UNREADABLE;
    reader r = {data + sizeof(MAGIC), length - sizeof(MAGIC)};
    const uint8_t *cipher_name, *kdf_name, *kdf_options, *public_blob, *secret;
    size_t cn, kn, ko, pn, sn;
    uint32_t count;
    if (!read_string(&r, &cipher_name, &cn) || !read_string(&r, &kdf_name, &kn) ||
        !read_string(&r, &kdf_options, &ko) || !read_u32(&r, &count) || count != 1 ||
        !read_string(&r, &public_blob, &pn))
        return KEY_UNREADABLE;
    const cipher_info *cipher = find_cipher(cipher_name, cn);
    if (!cipher)
        return KEY_UNREADABLE;
    bool bcrypt = string_is(kdf_name, kn, "bcrypt");
    if (!bcrypt && !(string_is(kdf_name, kn, "none") && ko == 0))
        return KEY_UNREADABLE;
    const uint8_t *salt = NULL;
    size_t salt_length = 0;
    uint32_t rounds = 0;
    if (bcrypt) {
        reader options = {kdf_options, ko};
        if (!read_string(&options, &salt, &salt_length) || !read_u32(&options, &rounds) ||
            options.left != 0)
            return KEY_UNREADABLE;
    }
    if (!read_string(&r, &secret, &sn))
        return KEY_UNREADABLE;
    if (strcmp(cipher->name, "none") == 0) {
        if (bcrypt || r.left != 0)
            return KEY_UNREADABLE;
        *out = private_section(secret, sn, 8, 16, public_blob, pn);
        return *out ? KEY_OK : KEY_UNREADABLE;
    }
    if (sn % cipher->block != 0)
        return KEY_UNREADABLE;
    const uint8_t *tag = NULL;
    if (cipher->tag && !read_bytes(&r, cipher->tag, &tag))
        return KEY_UNREADABLE;
    if (r.left != 0)
        return KEY_UNREADABLE;
    if (!pass)
        return KEY_ENCRYPTED;
    if (!bcrypt || rounds == 0)
        return KEY_UNREADABLE;
    uint8_t derived[64 + 16];
    size_t derived_length = cipher->key + cipher->iv;
    uint8_t *plain = malloc(sn ? sn : 1);
    if (!plain)
        return KEY_UNREADABLE;
    memcpy(plain, secret, sn);
    bool ok = _libssh2_bcrypt_pbkdf(pass, pass_length, salt, salt_length, derived, derived_length,
                                    rounds) == 0 &&
              decrypt(cipher, derived, derived + cipher->key, plain, sn, tag);
    crypto_wipe(derived, sizeof(derived));
    if (ok)
        *out = private_section(plain, sn, cipher->block, cipher->block - 1, public_blob, pn);
    crypto_wipe(plain, sn);
    free(plain);
    return ok && *out ? KEY_OK : KEY_UNREADABLE;
}

/* ---- PKCS#1, PKCS#5, PKCS#8, SEC1 ------------------------------------------------------- */

static ssh_key *from_pk(mbedtls_pk_context *pk)
{
    ssh_key *key = key_new(KIND_RSA);
    if (!key) {
        mbedtls_pk_free(pk);
        return NULL;
    }
    key->pk = *pk;
    key->has_pk = true;
    if (!pk_blob(key)) {
        ssh_key_free(key);
        return NULL;
    }
    return key;
}

static ssh_key *decode_pkcs1(const uint8_t *der, size_t length)
{
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    if (mbedtls_pk_setup(&pk, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA)) != 0 ||
        mbedtls_rsa_parse_key(mbedtls_pk_rsa(pk), der, length) != 0 ||
        mbedtls_rsa_check_privkey(mbedtls_pk_rsa(pk)) != 0) {
        mbedtls_pk_free(&pk);
        return NULL;
    }
    return from_pk(&pk);
}

/* PKCS#8 Ed25519 (RFC 8410): SEQUENCE { INTEGER, SEQUENCE { OID 1.3.101.112 },
 * OCTET STRING { OCTET STRING seed }, ... } */
static ssh_key *decode_pkcs8_ed25519(const uint8_t *der, size_t length)
{
    static const uint8_t OID[] = {0x2B, 0x65, 0x70};
    unsigned char *p = (unsigned char *)der, *end = p + length, *sequence_end;
    size_t n;
    int version;
    if (mbedtls_asn1_get_tag(&p, end, &n, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) != 0)
        return NULL;
    end = p + n;
    if (mbedtls_asn1_get_int(&p, end, &version) != 0 || version < 0 || version > 1)
        return NULL;
    if (mbedtls_asn1_get_tag(&p, end, &n, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) != 0)
        return NULL;
    sequence_end = p + n;
    if (mbedtls_asn1_get_tag(&p, sequence_end, &n, MBEDTLS_ASN1_OID) != 0 || n != sizeof(OID) ||
        memcmp(p, OID, sizeof(OID)) != 0)
        return NULL;
    p = sequence_end;
    if (mbedtls_asn1_get_tag(&p, end, &n, MBEDTLS_ASN1_OCTET_STRING) != 0)
        return NULL;
    unsigned char *inner_end = p + n;
    if (mbedtls_asn1_get_tag(&p, inner_end, &n, MBEDTLS_ASN1_OCTET_STRING) != 0 || n != 32 ||
        p + n != inner_end)
        return NULL;
    return ed25519_key(p, NULL);
}

static ssh_key *decode_plain_der(const uint8_t *der, size_t length)
{
    ssh_key *key = decode_pkcs8_ed25519(der, length);
    if (key)
        return key;
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    if (mbedtls_pk_parse_key(&pk, der, length, NULL, 0, rng, NULL) != 0) {
        mbedtls_pk_free(&pk);
        return NULL;
    }
    return from_pk(&pk);
}

/* EncryptedPrivateKeyInfo with PBES2, as the pkcs8 crate decrypts it. */
static ssh_key *decode_pkcs8_encrypted(const uint8_t *der, size_t length, const char *pass,
                                       size_t pass_length)
{
    unsigned char *p = (unsigned char *)der, *end = p + length;
    size_t n;
    if (mbedtls_asn1_get_tag(&p, end, &n, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) != 0)
        return NULL;
    end = p + n;
    mbedtls_asn1_buf oid, params;
    if (mbedtls_asn1_get_alg(&p, end, &oid, &params) != 0)
        return NULL;
    if (oid.len != MBEDTLS_OID_SIZE(MBEDTLS_OID_PKCS5_PBES2) ||
        memcmp(oid.p, MBEDTLS_OID_PKCS5_PBES2, oid.len) != 0)
        return NULL;
    if (mbedtls_asn1_get_tag(&p, end, &n, MBEDTLS_ASN1_OCTET_STRING) != 0 || p + n != end)
        return NULL;
    uint8_t *plain = malloc(n ? n : 1);
    if (!plain)
        return NULL;
    size_t plain_length = 0;
    ssh_key *key = NULL;
    if (mbedtls_pkcs5_pbes2_ext(&params, MBEDTLS_PKCS5_DECRYPT, (const unsigned char *)pass,
                                pass_length, p, n, plain, n, &plain_length) == 0)
        key = decode_plain_der(plain, plain_length);
    crypto_wipe(plain, n);
    free(plain);
    return key;
}

static bool encrypted_info(const uint8_t *der, size_t length)
{
    /* EncryptedPrivateKeyInfo starts with a SEQUENCE (the algorithm), the
     * plain forms with an INTEGER (the version) */
    unsigned char *p = (unsigned char *)der, *end = p + length;
    size_t n;
    return mbedtls_asn1_get_tag(&p, end, &n, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) == 0 &&
           p < end && *p == (MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
}

static ssh_key *decode_pkcs8(const uint8_t *der, size_t length, const char *pass, size_t pass_length)
{
    if (pass)
        return encrypted_info(der, length) ? decode_pkcs8_encrypted(der, length, pass, pass_length)
                                           : NULL;
    if (encrypted_info(der, length))
        return NULL;
    return decode_plain_der(der, length);
}

static ssh_key *decode_pkcs5(const uint8_t *der, size_t length, const char *pass,
                             size_t pass_length, const uint8_t iv[16])
{
    if (length == 0 || length % 16 != 0)
        return NULL;
    uint8_t key[16];
    mbedtls_md5_context md5;
    mbedtls_md5_init(&md5);
    bool ok = mbedtls_md5_starts(&md5) == 0 &&
              mbedtls_md5_update(&md5, (const unsigned char *)pass, pass_length) == 0 &&
              mbedtls_md5_update(&md5, iv, 8) == 0 && mbedtls_md5_finish(&md5, key) == 0;
    mbedtls_md5_free(&md5);
    uint8_t *plain = malloc(length);
    ssh_key *result = NULL;
    if (ok && plain) {
        memcpy(plain, der, length);
        mbedtls_aes_context aes;
        mbedtls_aes_init(&aes);
        uint8_t v[16];
        memcpy(v, iv, 16);
        ok = mbedtls_aes_setkey_dec(&aes, key, 128) == 0 &&
             mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_DECRYPT, length, v, plain, plain) == 0;
        mbedtls_aes_free(&aes);
        uint8_t pad = ok ? plain[length - 1] : 0;
        ok = ok && pad >= 1 && pad <= 16;
        for (size_t i = 0; ok && i < pad; i++)
            if (plain[length - 1 - i] != pad)
                ok = false;
        if (ok)
            result = decode_pkcs1(plain, length - pad);
        crypto_wipe(plain, length);
    }
    free(plain);
    crypto_wipe(key, sizeof(key));
    return result;
}

/* ---- PuTTY (ssh-key ppk.rs) ---------------------------------------------------------------- */

typedef struct line {
    const char *text;
    size_t length;
} line;

/* str::lines: split at \n, a \r before it dropped, no last empty line */
static size_t split_lines(const char *text, size_t length, line **out)
{
    size_t count = 0, capacity = 0;
    line *lines = NULL;
    size_t at = 0;
    while (at < length) {
        size_t end = at;
        while (end < length && text[end] != '\n')
            end++;
        size_t stop = end;
        if (stop > at && text[stop - 1] == '\r' && end < length)
            stop--; /* a \r without \n after it stays, as in Rust */
        if (count == capacity) {
            capacity = capacity ? capacity * 2 : 32;
            line *grown = realloc(lines, capacity * sizeof(*lines));
            if (!grown) {
                free(lines);
                *out = NULL;
                return (size_t)-1;
            }
            lines = grown;
        }
        lines[count].text = text + at;
        lines[count].length = stop - at;
        count++;
        at = end + 1;
    }
    *out = lines;
    return count;
}

static bool split_value(const line *l, const char **key, size_t *key_length, const char **value,
                        size_t *value_length)
{
    for (size_t i = 0; i + 1 < l->length; i++)
        if (l->text[i] == ':' && l->text[i + 1] == ' ') {
            *key = l->text;
            *key_length = i;
            *value = l->text + i + 2;
            *value_length = l->length - i - 2;
            return true;
        }
    return false;
}

static bool equals(const char *a, size_t n, const char *b) { return n == strlen(b) && memcmp(a, b, n) == 0; }

static bool parse_u32(const char *text, size_t n, uint32_t *out)
{
    /* str::parse::<u32>: an optional '+', digits */
    size_t i = 0;
    if (n && text[0] == '+')
        i = 1;
    if (i == n)
        return false;
    uint64_t value = 0;
    for (; i < n; i++) {
        if (text[i] < '0' || text[i] > '9')
            return false;
        value = value * 10 + (uint64_t)(text[i] - '0');
        if (value > UINT32_MAX)
            return false;
    }
    *out = (uint32_t)value;
    return true;
}

static uint8_t *hex_decode(const char *text, size_t n, size_t *length)
{
    if (n % 2)
        return NULL;
    uint8_t *out = malloc(n / 2 + 1);
    if (!out)
        return NULL;
    for (size_t i = 0; i < n; i += 2) {
        int v[2];
        for (int j = 0; j < 2; j++) {
            char c = text[i + j];
            v[j] = c >= '0' && c <= '9'   ? c - '0'
                   : c >= 'a' && c <= 'f' ? c - 'a' + 10
                   : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                          : -1;
        }
        if (v[0] < 0 || v[1] < 0) {
            free(out);
            return NULL;
        }
        out[i / 2] = (uint8_t)(v[0] * 16 + v[1]);
    }
    *length = n / 2;
    return out;
}

static uint8_t *base64_decode(const char *text, size_t n, size_t *length)
{
    size_t needed = 0;
    if (n == 0) {
        *length = 0;
        return malloc(1);
    }
    if (n % 4 != 0)
        return NULL;
    if (mbedtls_base64_decode(NULL, 0, &needed, (const unsigned char *)text, n) ==
        MBEDTLS_ERR_BASE64_INVALID_CHARACTER)
        return NULL;
    uint8_t *out = malloc(needed ? needed : 1);
    if (!out)
        return NULL;
    if (mbedtls_base64_decode(out, needed, length, (const unsigned char *)text, n) != 0) {
        free(out);
        return NULL;
    }
    return out;
}

enum { V_ENCRYPTION, V_COMMENT, V_MAC, V_KDF, V_MEMORY, V_PASSES, V_PARALLELISM, V_SALT, V_COUNT };
static const char *const VALUE_KEYS[V_COUNT] = {"Encryption",    "Comment",       "Private-MAC",
                                                "Key-Derivation", "Argon2-Memory", "Argon2-Passes",
                                                "Argon2-Parallelism", "Argon2-Salt"};

static void hmac(mbedtls_md_type_t type, const uint8_t *key, size_t key_length, const uint8_t *data,
                 size_t length, uint8_t *out)
{
    mbedtls_md_hmac(mbedtls_md_info_from_type(type), key, key_length, data, length, out);
}

static key_status decode_ppk(const char *text, size_t length, const char *pass, size_t pass_length,
                             ssh_key **out)
{
    static const char PREFIX[] = "PuTTY-User-Key-File-";
    line *lines = NULL;
    size_t count = split_lines(text, length, &lines);
    if (count == (size_t)-1 || count == 0) {
        free(lines);
        return KEY_UNREADABLE;
    }
    key_status status = KEY_UNREADABLE;
    uint8_t *public_blob = NULL, *private_blob = NULL, *mac = NULL;
    size_t public_length = 0, private_length = 0, mac_length = 0;
    const char *values[V_COUNT] = {0};
    size_t value_lengths[V_COUNT] = {0};
    buffer content = {0}, mac_data = {0};
    uint8_t derived[80];
    uint8_t mac_key[32];
    size_t mac_key_length = 0;
    void *work = NULL;
    size_t work_size = 0;

    const line *header = &lines[0];
    size_t prefix = sizeof(PREFIX) - 1;
    if (header->length < prefix || memcmp(header->text, PREFIX, prefix) != 0)
        goto done;
    line rest = {header->text + prefix, header->length - prefix};
    const char *version_text, *algorithm;
    size_t version_length, algorithm_length;
    uint32_t version;
    if (!split_value(&rest, &version_text, &version_length, &algorithm, &algorithm_length) ||
        !parse_u32(version_text, version_length, &version) || (version != 2 && version != 3))
        goto done;
    if (!equals(algorithm, algorithm_length, "ssh-ed25519") &&
        !equals(algorithm, algorithm_length, "ssh-rsa") &&
        !equals(algorithm, algorithm_length, "ecdsa-sha2-nistp256") &&
        !equals(algorithm, algorithm_length, "ecdsa-sha2-nistp384") &&
        !equals(algorithm, algorithm_length, "ecdsa-sha2-nistp521"))
        goto done;
    for (size_t i = 1; i < count; i++) {
        const char *key, *value;
        size_t key_length, value_length;
        if (!split_value(&lines[i], &key, &key_length, &value, &value_length))
            goto done;
        if (key_length >= 6 && memcmp(key + key_length - 6, "-Lines", 6) == 0) {
            uint32_t n;
            if (!parse_u32(value, value_length, &n) || n > count - i - 1)
                goto done;
            content.length = 0;
            for (uint32_t j = 0; j < n; j++) {
                i++;
                put(&content, lines[i].text, lines[i].length);
            }
            size_t decoded_length;
            uint8_t *decoded = base64_decode(content.data ? (const char *)content.data : "",
                                             content.length, &decoded_length);
            if (!decoded || content.failed) {
                free(decoded);
                goto done;
            }
            if (equals(key, key_length, "Public-Lines")) {
                free(public_blob);
                public_blob = decoded;
                public_length = decoded_length;
            } else if (equals(key, key_length, "Private-Lines")) {
                if (private_blob) {
                    crypto_wipe(private_blob, private_length);
                    free(private_blob);
                }
                private_blob = decoded;
                private_length = decoded_length;
            } else {
                free(decoded);
                goto done;
            }
            continue;
        }
        int which = -1;
        for (int k = 0; k < V_COUNT; k++)
            if (equals(key, key_length, VALUE_KEYS[k]))
                which = k;
        if (which < 0)
            goto done;
        values[which] = value;
        value_lengths[which] = value_length;
    }
    bool encrypted = false;
    if (values[V_ENCRYPTION] && !equals(values[V_ENCRYPTION], value_lengths[V_ENCRYPTION], "none")) {
        if (!equals(values[V_ENCRYPTION], value_lengths[V_ENCRYPTION], "aes256-cbc"))
            goto done;
        if (!pass)
            goto done; /* ssh-key: Encrypted, not KeyIsEncrypted */
        encrypted = true;
    }
    uint8_t aes_key[32], iv[16];
    if (encrypted && version == 3) {
        if (!values[V_KDF])
            goto done;
        uint32_t algorithm_id, memory, passes, lanes;
        if (equals(values[V_KDF], value_lengths[V_KDF], "Argon2i"))
            algorithm_id = CRYPTO_ARGON2_I;
        else if (equals(values[V_KDF], value_lengths[V_KDF], "Argon2d"))
            algorithm_id = CRYPTO_ARGON2_D;
        else if (equals(values[V_KDF], value_lengths[V_KDF], "Argon2id"))
            algorithm_id = CRYPTO_ARGON2_ID;
        else
            goto done;
        size_t salt_length;
        if (!values[V_MEMORY] || !values[V_PASSES] || !values[V_PARALLELISM] || !values[V_SALT] ||
            !parse_u32(values[V_MEMORY], value_lengths[V_MEMORY], &memory) ||
            !parse_u32(values[V_PASSES], value_lengths[V_PASSES], &passes) ||
            !parse_u32(values[V_PARALLELISM], value_lengths[V_PARALLELISM], &lanes))
            goto done;
        /* argon2 Params::new; memory bounded here at 1 GiB */
        if (passes < 1 || lanes < 1 || lanes > 0xFFFFFF || memory < 8 * lanes ||
            memory > 1024 * 1024)
            goto done;
        uint8_t *salt = hex_decode(values[V_SALT], value_lengths[V_SALT], &salt_length);
        if (!salt)
            goto done;
        work_size = (size_t)memory * 1024;
        work = malloc(work_size);
        if (!work || salt_length < 8) {
            free(salt);
            goto done;
        }
        crypto_argon2_config config = {algorithm_id, memory, passes, lanes};
        crypto_argon2_inputs inputs = {(const uint8_t *)pass, salt, (uint32_t)pass_length,
                                       (uint32_t)salt_length};
        crypto_argon2(derived, 80, work, config, inputs, crypto_argon2_no_extras);
        free(salt);
        memcpy(aes_key, derived, 32);
        memcpy(iv, derived + 32, 16);
        memcpy(mac_key, derived + 48, 32);
        mac_key_length = 32;
    } else if (version == 2) {
        uint8_t first[20], second[20];
        static const uint8_t ZERO[4] = {0, 0, 0, 0}, ONE[4] = {0, 0, 0, 1};
        static const char MAC_PREFIX[] = "putty-private-key-file-mac-key";
        const char *p = encrypted ? pass : "";
        size_t pl = encrypted ? pass_length : 0;
        mbedtls_sha1_context sha;
        mbedtls_sha1_init(&sha);
        mbedtls_sha1_starts(&sha);
        mbedtls_sha1_update(&sha, ZERO, 4);
        mbedtls_sha1_update(&sha, (const unsigned char *)p, pl);
        mbedtls_sha1_finish(&sha, first);
        mbedtls_sha1_starts(&sha);
        mbedtls_sha1_update(&sha, ONE, 4);
        mbedtls_sha1_update(&sha, (const unsigned char *)p, pl);
        mbedtls_sha1_finish(&sha, second);
        mbedtls_sha1_starts(&sha);
        mbedtls_sha1_update(&sha, (const unsigned char *)MAC_PREFIX, sizeof(MAC_PREFIX) - 1);
        mbedtls_sha1_update(&sha, (const unsigned char *)p, pl);
        mbedtls_sha1_finish(&sha, mac_key);
        mbedtls_sha1_free(&sha);
        memcpy(aes_key, first, 20);
        memcpy(aes_key + 20, second, 12);
        memset(iv, 0, 16);
        mac_key_length = 20;
        crypto_wipe(first, sizeof(first));
        crypto_wipe(second, sizeof(second));
    }
    if (!values[V_MAC] || !(mac = hex_decode(values[V_MAC], value_lengths[V_MAC], &mac_length)))
        goto done;
    if (!public_blob || !private_blob)
        goto done;
    if (encrypted) {
        if (private_length % 16 != 0) {
            crypto_wipe(aes_key, sizeof(aes_key));
            goto done;
        }
        mbedtls_aes_context aes;
        mbedtls_aes_init(&aes);
        bool ok = mbedtls_aes_setkey_dec(&aes, aes_key, 256) == 0 &&
                  mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_DECRYPT, private_length, iv, private_blob,
                                        private_blob) == 0;
        mbedtls_aes_free(&aes);
        crypto_wipe(aes_key, sizeof(aes_key));
        if (!ok)
            goto done;
    }
    put_string(&mac_data, algorithm, algorithm_length);
    put_string(&mac_data, values[V_ENCRYPTION] ? values[V_ENCRYPTION] : "",
               values[V_ENCRYPTION] ? value_lengths[V_ENCRYPTION] : 0);
    put_string(&mac_data, values[V_COMMENT] ? values[V_COMMENT] : "",
               values[V_COMMENT] ? value_lengths[V_COMMENT] : 0);
    put_string(&mac_data, public_blob, public_length);
    put_string(&mac_data, private_blob, private_length);
    if (mac_data.failed)
        goto done;
    uint8_t expected[32];
    size_t expected_length = version == 3 ? 32 : 20;
    hmac(version == 3 ? MBEDTLS_MD_SHA256 : MBEDTLS_MD_SHA1, mac_key, mac_key_length,
         mac_data.data, mac_data.length, expected);
    if (mac_length != expected_length || crypto_verify16(expected, mac) != 0 ||
        (expected_length == 32 && crypto_verify16(expected + 16, mac + 16) != 0) ||
        (expected_length == 20 && memcmp(expected + 16, mac + 16, 4) != 0))
        goto done;
    /* the public key, then the private parts it lacks */
    reader pub = {public_blob, public_length};
    reader secret = {private_blob, private_length};
    const uint8_t *type;
    size_t type_length;
    if (!read_string(&pub, &type, &type_length) ||
        !(type_length == algorithm_length && memcmp(type, algorithm, type_length) == 0))
        goto done;
    ssh_key *key = NULL;
    if (equals(algorithm, algorithm_length, "ssh-ed25519")) {
        const uint8_t *point, *d;
        size_t pl, dl;
        if (read_string(&pub, &point, &pl) && pl == 32 && pub.left == 0 &&
            read_mpint_raw(&secret, &d, &dl) && dl <= 32) {
            uint8_t seed[32] = {0};
            memcpy(seed + 32 - dl, d, dl);
            key = ed25519_key(seed, NULL);
            crypto_wipe(seed, sizeof(seed));
            if (key) {
                /* the public key is the file's, as ssh-key keeps it */
                memcpy(key->ed25519 + 32, point, 32);
                free(key->blob);
                key->blob = NULL;
                buffer b = {0};
                put_text(&b, "ssh-ed25519");
                put_string(&b, point, 32);
                if (!take_blob(key, &b)) {
                    ssh_key_free(key);
                    key = NULL;
                }
            }
        }
    } else if (equals(algorithm, algorithm_length, "ssh-rsa")) {
        const uint8_t *e, *n, *d, *p, *q, *iqmp;
        size_t el, nl, dl, pl, ql, il;
        if (read_mpint(&pub, &e, &el) && read_mpint(&pub, &n, &nl) && pub.left == 0 &&
            read_mpint(&secret, &d, &dl) && read_mpint(&secret, &p, &pl) &&
            read_mpint(&secret, &q, &ql) && read_mpint(&secret, &iqmp, &il))
            key = rsa_key(n, nl, e, el, d, dl, p, pl, q, ql);
    } else {
        const uint8_t *curve, *point, *d;
        size_t cl, ql, dl;
        mbedtls_ecp_group_id id = equals(algorithm, algorithm_length, "ecdsa-sha2-nistp256")
                                      ? MBEDTLS_ECP_DP_SECP256R1
                                  : equals(algorithm, algorithm_length, "ecdsa-sha2-nistp384")
                                      ? MBEDTLS_ECP_DP_SECP384R1
                                      : MBEDTLS_ECP_DP_SECP521R1;
        if (read_string(&pub, &curve, &cl) && string_is(curve, cl, curve_name(id)) &&
            read_string(&pub, &point, &ql) && pub.left == 0 && read_mpint(&secret, &d, &dl))
            key = ecdsa_key(id, d, dl, point, ql);
    }
    if (key) {
        *out = key;
        status = KEY_OK;
    }
done:
    free(lines);
    free(public_blob);
    if (private_blob) {
        crypto_wipe(private_blob, private_length);
        free(private_blob);
    }
    free(mac);
    if (work) {
        crypto_wipe(work, work_size);
        free(work);
    }
    free(content.data);
    wipe_buffer(&mac_data);
    crypto_wipe(derived, sizeof(derived));
    crypto_wipe(mac_key, sizeof(mac_key));
    return status;
}

/* ---- decode_secret_key ------------------------------------------------------------------- */

typedef enum { F_NONE, F_OPENSSH, F_RSA, F_PKCS5, F_PKCS8_ENCRYPTED, F_PKCS8 } pem_format;

static bool base64_line(const char *text, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char c = text[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '/' || c == '+' || c == '='))
            return false;
    }
    return true;
}

static key_status decode(const char *text, size_t length, const char *pass, size_t pass_length,
                         ssh_key **out)
{
    /* secret.trim().starts_with("PuTTY-User-Key-File-") */
    size_t start = 0;
    while (start < length && (text[start] == ' ' || text[start] == '\t' || text[start] == '\n' ||
                              text[start] == '\r' || text[start] == '\f' || text[start] == '\v'))
        start++;
    if (length - start >= 20 && memcmp(text + start, "PuTTY-User-Key-File-", 20) == 0)
        return decode_ppk(text, length, pass, pass_length, out);
    line *lines = NULL;
    size_t count = split_lines(text, length, &lines);
    if (count == (size_t)-1)
        return KEY_UNREADABLE;
    pem_format format = F_NONE;
    uint8_t iv[16];
    buffer collected = {0};
    bool started = false;
    key_status status = KEY_UNREADABLE;
    static const char DEK[] = "DEK-Info: AES-128-CBC,";
    for (size_t i = 0; i < count; i++) {
        const line *l = &lines[i];
        if (started) {
            if (l->length >= 9 && memcmp(l->text, "-----END ", 9) == 0)
                break;
            if (base64_line(l->text, l->length)) {
                put(&collected, l->text, l->length);
            } else if (l->length >= sizeof(DEK) - 1 && memcmp(l->text, DEK, sizeof(DEK) - 1) == 0) {
                size_t n;
                uint8_t *bytes = hex_decode(l->text + sizeof(DEK) - 1, l->length - (sizeof(DEK) - 1), &n);
                if (!bytes || n != 16) {
                    free(bytes);
                    goto done;
                }
                memcpy(iv, bytes, 16);
                free(bytes);
                format = F_PKCS5;
            }
        }
        if (equals(l->text, l->length, "-----BEGIN OPENSSH PRIVATE KEY-----")) {
            started = true;
            format = F_OPENSSH;
        } else if (equals(l->text, l->length, "-----BEGIN RSA PRIVATE KEY-----")) {
            started = true;
            format = F_RSA;
        } else if (equals(l->text, l->length, "-----BEGIN ENCRYPTED PRIVATE KEY-----")) {
            started = true;
            format = F_PKCS8_ENCRYPTED;
        } else if (equals(l->text, l->length, "-----BEGIN PRIVATE KEY-----") ||
                   equals(l->text, l->length, "-----BEGIN EC PRIVATE KEY-----")) {
            started = true;
            format = F_PKCS8;
        }
    }
    if (collected.failed)
        goto done;
    size_t der_length;
    uint8_t *der = base64_decode(collected.data ? (const char *)collected.data : "", collected.length,
                                 &der_length);
    if (!der)
        goto done;
    switch (format) {
    case F_OPENSSH: status = decode_openssh(der, der_length, pass, pass_length, out); break;
    case F_RSA:
        *out = decode_pkcs1(der, der_length);
        status = *out ? KEY_OK : KEY_UNREADABLE;
        break;
    case F_PKCS5:
        if (!pass) {
            status = KEY_ENCRYPTED;
            break;
        }
        *out = decode_pkcs5(der, der_length, pass, pass_length, iv);
        status = *out ? KEY_OK : KEY_UNREADABLE;
        break;
    case F_PKCS8:
    case F_PKCS8_ENCRYPTED:
        *out = decode_pkcs8(der, der_length, pass, pass_length);
        status = *out ? KEY_OK : KEY_UNREADABLE;
        break;
    default: break;
    }
    crypto_wipe(der, der_length);
    free(der);
done:
    wipe_buffer(&collected);
    free(lines);
    return status;
}

ssh_key *ssh_key_decode(const char *text, size_t length, const char *passphrase,
                        size_t passphrase_length, const char **error)
{
    ssh_key *key = NULL;
    key_status status = decode(text, length, passphrase, passphrase_length, &key);
    if (status == KEY_OK && key)
        return key;
    ssh_key_free(key);
    *error = status == KEY_ENCRYPTED ? SSH_KEY_ENCRYPTED : SSH_KEY_UNREADABLE;
    return NULL;
}

const uint8_t *ssh_key_public_blob(const ssh_key *key, size_t *length)
{
    *length = key->blob_length;
    return key->blob;
}

const char *ssh_key_type(const ssh_key *key) { return key->type; }

/* ---- signatures ----------------------------------------------------------------------------- */

static bool hash(mbedtls_md_type_t type, const uint8_t *data, size_t length, uint8_t *out,
                 size_t *out_length)
{
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(type);
    if (!info || mbedtls_md(info, data, length, out) != 0)
        return false;
    *out_length = mbedtls_md_get_size(info);
    return true;
}

int ssh_key_sign(const ssh_key *key, const char *algorithm, size_t algorithm_length,
                 const uint8_t *data, size_t length, uint8_t **signature, size_t *signature_length)
{
    *signature = NULL;
    *signature_length = 0;
    if (key->kind == KIND_ED25519) {
        uint8_t *sig = malloc(64);
        if (!sig)
            return -1;
        crypto_ed25519_sign(sig, key->ed25519, data, length);
        *signature = sig;
        *signature_length = 64;
        return 0;
    }
    uint8_t digest[64];
    size_t digest_length;
    if (key->kind == KIND_RSA) {
        mbedtls_md_type_t type = MBEDTLS_MD_SHA1;
        if (algorithm && string_is((const uint8_t *)algorithm, algorithm_length, "rsa-sha2-512"))
            type = MBEDTLS_MD_SHA512;
        else if (algorithm && string_is((const uint8_t *)algorithm, algorithm_length, "rsa-sha2-256"))
            type = MBEDTLS_MD_SHA256;
        if (!hash(type, data, length, digest, &digest_length))
            return -1;
        mbedtls_rsa_context *rsa = mbedtls_pk_rsa(key->pk);
        size_t size = mbedtls_rsa_get_len(rsa);
        uint8_t *sig = malloc(size);
        if (!sig)
            return -1;
        if (mbedtls_rsa_pkcs1_sign(rsa, rng, NULL, type, (unsigned int)digest_length, digest, sig) !=
            0) {
            free(sig);
            return -1;
        }
        *signature = sig;
        *signature_length = size;
        return 0;
    }
    mbedtls_md_type_t type = key->curve == MBEDTLS_ECP_DP_SECP256R1   ? MBEDTLS_MD_SHA256
                             : key->curve == MBEDTLS_ECP_DP_SECP384R1 ? MBEDTLS_MD_SHA384
                                                                      : MBEDTLS_MD_SHA512;
    if (!hash(type, data, length, digest, &digest_length))
        return -1;
    uint8_t der[MBEDTLS_ECDSA_MAX_LEN];
    size_t der_length = 0;
    if (mbedtls_ecdsa_write_signature(mbedtls_pk_ec(key->pk), type, digest, digest_length, der,
                                      sizeof(der), &der_length, rng, NULL) != 0)
        return -1;
    /* SEQUENCE { INTEGER r, INTEGER s } -> mpint r, mpint s */
    unsigned char *p = der, *end = der + der_length;
    size_t n;
    mbedtls_mpi r, s;
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);
    int rc = -1;
    if (mbedtls_asn1_get_tag(&p, end, &n, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) == 0 &&
        mbedtls_asn1_get_mpi(&p, end, &r) == 0 && mbedtls_asn1_get_mpi(&p, end, &s) == 0) {
        uint8_t rb[66], sb[66];
        size_t rl = mbedtls_mpi_size(&r), sl = mbedtls_mpi_size(&s);
        if (rl <= sizeof(rb) && sl <= sizeof(sb) && mbedtls_mpi_write_binary(&r, rb, rl) == 0 &&
            mbedtls_mpi_write_binary(&s, sb, sl) == 0) {
            buffer b = {0};
            put_mpint(&b, rb, rl);
            put_mpint(&b, sb, sl);
            if (!b.failed) {
                *signature = b.data;
                *signature_length = b.length;
                rc = 0;
            } else {
                free(b.data);
            }
        }
    }
    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&s);
    return rc;
}
