#!/usr/bin/env python3
"""Makes the user keys of the end-to-end and parity tests, in every format the
module reads, with a keys.txt manifest and the authorized_keys of the test
server.

    python3 make_test_keys.py <dir> <argon2_helper>

Formats: OpenSSH (plain; aes256-ctr, aes128-cbc, aes256-gcm and
chacha20-poly1305 with bcrypt-pbkdf), PKCS#1, PKCS#5 (DEK-Info AES-128-CBC),
PKCS#8 (plain and PBES2), SEC1, PuTTY v2 and v3 (plain and aes256-cbc). Uses
ssh-keygen and openssl."""

import base64
import hashlib
import hmac
import os
import struct
import subprocess
import sys

PASS = "pw"


def run(*args, data=None):
    return subprocess.run(args, input=data, capture_output=True, check=True).stdout


def ssh_string(b):
    return struct.pack(">I", len(b)) + b


def read_string(buf, at):
    (n,) = struct.unpack(">I", buf[at:at + 4])
    return buf[at + 4:at + 4 + n], at + 4 + n


def keygen(path, *args):
    if os.path.exists(path):
        os.remove(path)
    run("ssh-keygen", "-q", "-N", "", "-C", "pam-test", "-f", path, *args)


def convert(source, target, *args, passphrase=""):
    with open(source, "rb") as f:
        data = f.read()
    with open(target, "wb") as f:
        f.write(data)
    os.chmod(target, 0o600)
    run("ssh-keygen", "-q", "-p", "-P", "", "-N", passphrase, "-f", target, *args)


def openssh_private(path):
    """(type, fields...) of a plain OpenSSH key file."""
    text = open(path).read()
    body = "".join(l for l in text.splitlines() if not l.startswith("-----"))
    data = base64.b64decode(body)
    at = len(b"openssh-key-v1\0")
    cipher, at = read_string(data, at)
    assert cipher == b"none"
    _, at = read_string(data, at)
    _, at = read_string(data, at)
    at += 4
    public, at = read_string(data, at)
    private, at = read_string(data, at)
    p = 8
    kind, p = read_string(private, p)
    fields = []
    count = {b"ssh-ed25519": 2, b"ssh-rsa": 6}.get(kind, 3)
    for _ in range(count):
        value, p = read_string(private, p)
        fields.append(value)
    return kind.decode(), public, fields


def aes256_cbc(key, iv, data, decrypt=False):
    args = ["openssl", "enc", "-aes-256-cbc", "-nopad", "-K", key.hex(), "-iv", iv.hex()]
    if decrypt:
        args.append("-d")
    return run(*args, data=data)


def ppk(source, target, version, passphrase=None, helper=None):
    kind, public, fields = openssh_private(source)
    if kind == "ssh-ed25519":
        seed = fields[1][:32]
        private = ssh_string(seed)
    elif kind == "ssh-rsa":
        n, e, d, iqmp, p, q = fields
        private = ssh_string(d) + ssh_string(p) + ssh_string(q) + ssh_string(iqmp)
    else:
        private = ssh_string(fields[2])
    encryption = "aes256-cbc" if passphrase else "none"
    comment = "pam-test"
    lines = []
    if passphrase:
        pad = 16 - len(private) % 16
        private += hashlib.sha1(private).digest()[:pad] if pad != 16 else b""
    extra = []
    if version == 2:
        secret = (passphrase or "").encode()
        mac_key = hashlib.sha1(b"putty-private-key-file-mac-key" + secret).digest()
        if passphrase:
            key = (hashlib.sha1(b"\0\0\0\0" + secret).digest() +
                   hashlib.sha1(b"\0\0\0\1" + secret).digest())[:32]
            iv = bytes(16)
    else:
        mac_key = b""
        if passphrase:
            salt = os.urandom(16)
            derived = bytes.fromhex(run(helper, "id", "8192", "3", "1", salt.hex(),
                                        passphrase).decode().strip())
            key, iv, mac_key = derived[:32], derived[32:48], derived[48:80]
            extra = ["Key-Derivation: Argon2id", "Argon2-Memory: 8192", "Argon2-Passes: 3",
                     "Argon2-Parallelism: 1", "Argon2-Salt: " + salt.hex()]
    mac_data = (ssh_string(kind.encode()) + ssh_string(encryption.encode()) +
                ssh_string(comment.encode()) + ssh_string(public) + ssh_string(private))
    digest = hashlib.sha256 if version == 3 else hashlib.sha1
    mac = hmac.new(mac_key, mac_data, digest).hexdigest()
    stored = aes256_cbc(key, iv, private) if passphrase else private

    def wrapped(b):
        text = base64.b64encode(b).decode()
        return [text[i:i + 64] for i in range(0, len(text), 64)]

    pub_lines = wrapped(public)
    priv_lines = wrapped(stored)
    lines = [f"PuTTY-User-Key-File-{version}: {kind}", f"Encryption: {encryption}",
             f"Comment: {comment}", f"Public-Lines: {len(pub_lines)}", *pub_lines, *extra,
             f"Private-Lines: {len(priv_lines)}", *priv_lines, f"Private-MAC: {mac}"]
    with open(target, "w") as f:
        f.write("\n".join(lines) + "\n")


def ed25519_pkcs8(target_plain, target_encrypted):
    pem = run("openssl", "genpkey", "-algorithm", "ed25519")
    with open(target_plain, "wb") as f:
        f.write(pem)
    run("openssl", "pkcs8", "-topk8", "-v2", "aes-256-cbc", "-passout", "pass:" + PASS,
        "-in", target_plain, "-out", target_encrypted)
    der = run("openssl", "pkey", "-in", target_plain, "-pubout", "-outform", "DER")
    blob = ssh_string(b"ssh-ed25519") + ssh_string(der[-32:])
    return "ssh-ed25519 " + base64.b64encode(blob).decode() + " pam-test"


def main():
    out, helper = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    j = lambda name: os.path.join(out, name)
    authorized = []
    manifest = []

    def pub(path):
        authorized.append(run("ssh-keygen", "-y", "-f", path).decode().strip())

    def entry(name, passphrase, expect):
        manifest.append(f"{name} {passphrase or '-'} {expect}")

    # The main key (PAM_SSH_TEST_KEY) and its encrypted copies.
    while True:
        keygen(j("id_ed25519"), "-t", "ed25519")
        _, _, fields = openssh_private(j("id_ed25519"))
        seed = fields[1][:32]
        if not (seed[0] == 0 and seed[1] < 0x80):
            break
    pub(j("id_ed25519"))
    entry("id_ed25519", None, "ok")
    for cipher, name in [("aes256-ctr", "ed25519_aes256ctr"), ("aes128-cbc", "ed25519_aes128cbc"),
                         ("aes256-gcm@openssh.com", "ed25519_aes256gcm"),
                         ("chacha20-poly1305@openssh.com", "ed25519_chacha")]:
        convert(j("id_ed25519"), j(name), "-Z", cipher, passphrase=PASS)
        entry(name, PASS, "ok")
    entry("ed25519_aes256ctr", None, "invalid-key: passphrase required")
    entry("ed25519_aes256ctr", "wrong", "invalid-key: wrong passphrase or unsupported format")

    for bits in ("256", "384", "521"):
        keygen(j(f"ecdsa{bits}"), "-t", "ecdsa", "-b", bits)
        pub(j(f"ecdsa{bits}"))
        entry(f"ecdsa{bits}", None, "ok")
    convert(j("ecdsa256"), j("ecdsa256_pkcs8"), "-m", "PKCS8")
    entry("ecdsa256_pkcs8", None, "ok")
    entry("ecdsa256_pkcs8", PASS, "invalid-key: wrong passphrase or unsupported format")
    run("openssl", "ec", "-in", j("ecdsa256_pkcs8"), "-out", j("ecdsa256_sec1"))
    entry("ecdsa256_sec1", None, "ok")
    run("openssl", "pkcs8", "-topk8", "-v2", "aes-256-cbc", "-passout", "pass:" + PASS,
        "-in", j("ecdsa256_pkcs8"), "-out", j("ecdsa256_pkcs8_enc"))
    entry("ecdsa256_pkcs8_enc", PASS, "ok")
    entry("ecdsa256_pkcs8_enc", None, "invalid-key: wrong passphrase or unsupported format")
    # One PBKDF2 iteration more than Mbed TLS accepts (MBEDTLS_PK_DECRYPT_MAX_ITERATIONS,
    # 10,000,000): refused before deriving anything. OpenSSL takes a few seconds to write it.
    run("openssl", "pkcs8", "-topk8", "-v2", "aes-256-cbc", "-iter", "10000001", "-passout",
        "pass:" + PASS, "-in", j("ecdsa256_pkcs8"), "-out", j("ecdsa256_pkcs8_over_cap"))
    entry("ecdsa256_pkcs8_over_cap", PASS, "invalid-key: wrong passphrase or unsupported format")

    keygen(j("rsa"), "-t", "rsa", "-b", "3072")
    pub(j("rsa"))
    entry("rsa", None, "ok")
    convert(j("rsa"), j("rsa_pkcs1"), "-m", "PEM")
    entry("rsa_pkcs1", None, "ok")
    run("openssl", "rsa", "-in", j("rsa_pkcs1"), "-aes128", "-traditional", "-passout",
        "pass:" + PASS, "-out", j("rsa_pkcs5"))
    entry("rsa_pkcs5", PASS, "ok")
    entry("rsa_pkcs5", None, "invalid-key: passphrase required")
    convert(j("rsa"), j("rsa_pkcs8"), "-m", "PKCS8")
    entry("rsa_pkcs8", None, "ok")
    run("openssl", "pkcs8", "-topk8", "-v2", "aes-128-cbc", "-passout", "pass:" + PASS,
        "-in", j("rsa_pkcs8"), "-out", j("rsa_pkcs8_enc"))
    entry("rsa_pkcs8_enc", PASS, "ok")

    authorized.append(ed25519_pkcs8(j("ed25519_pkcs8"), j("ed25519_pkcs8_enc")))
    entry("ed25519_pkcs8", None, "ok")
    entry("ed25519_pkcs8_enc", PASS, "ok")

    ppk(j("id_ed25519"), j("ed25519_v2.ppk"), 2)
    entry("ed25519_v2.ppk", None, "ok")
    ppk(j("rsa"), j("rsa_v2_enc.ppk"), 2, PASS)
    entry("rsa_v2_enc.ppk", PASS, "ok")
    ppk(j("ecdsa256"), j("ecdsa256_v3.ppk"), 3)
    entry("ecdsa256_v3.ppk", None, "ok")
    ppk(j("id_ed25519"), j("ed25519_v3_enc.ppk"), 3, PASS, helper)
    entry("ed25519_v3_enc.ppk", PASS, "ok")
    entry("ed25519_v3_enc.ppk", None, "invalid-key: wrong passphrase or unsupported format")
    entry("ed25519_v3_enc.ppk", "wrong", "invalid-key: wrong passphrase or unsupported format")

    keygen(j("unauthorized"), "-t", "ed25519")
    entry("unauthorized", None, "auth-failed")
    with open(j("garbage"), "w") as f:
        f.write("not a key\n")
    entry("garbage", None, "invalid-key: wrong passphrase or unsupported format")

    os.makedirs(j("authorized"), exist_ok=True)
    with open(os.path.join(out, "authorized", "pam"), "w") as f:
        f.write("\n".join(authorized) + "\n")
    with open(j("keys.txt"), "w") as f:
        f.write("\n".join(manifest) + "\n")


if __name__ == "__main__":
    main()
