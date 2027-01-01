#!/usr/bin/env bash
# macOS only: the Developer ID Installer check of signed PKG builds
# (packages/desktop/src/Tooling/Build/InstallerIdentity.php) against the real
# security, pkgbuild and pkgutil. A temporary keychain gets two self-signed
# installer certificates with the same name; a self-signed certificate is
# refused before the build, and with PAM_MACOS_INSTALLER_ALLOW_PREVIOUS_CA=1
# the package is built (pkgbuild gets the SHA-1 hash of the certificate,
# also when it is named by a part of its name or by a hash with colons) and
# its chain is read back from pkgutil --check-signature. The G2 path needs an
# Apple certificate, which CI does not have: tests/installer_identity.php
# covers it with fixtures.
#
#   scripts/e2e-macos-pkg-signature.sh
set -euo pipefail

if [ "$(uname -s)" != Darwin ]; then
    echo "macOS only"
    exit 1
fi
root=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/pam-pkg-signature.XXXXXX")
keychain="$work/pam-pkg-signature.keychain-db"
password=$(openssl rand -hex 16)
name="Developer ID Installer: PAM Desktop CI (TEST000000)"
search_list=()
while IFS= read -r line; do
    line=${line#"${line%%[![:space:]]*}"}
    line=${line#\"}
    search_list+=("${line%\"}")
done < <(security list-keychains -d user)

cleanup() {
    security list-keychains -d user -s "${search_list[@]}" || true
    security delete-keychain "$keychain" 2>/dev/null || true
    rm -rf "$work"
}
trap cleanup EXIT

security create-keychain -p "$password" "$keychain"
security set-keychain-settings "$keychain"
security unlock-keychain -p "$password" "$keychain"
for index in 1 2; do
    # Key usage and extended key usage of an installer certificate: digital
    # signature, code signing and Apple's package signing purpose.
    openssl req -x509 -newkey rsa:2048 -nodes -days 30 -subj "/CN=${name}/OU=TEST000000" \
        -addext "keyUsage=critical,digitalSignature" \
        -addext "extendedKeyUsage=critical,codeSigning,1.2.840.113635.100.4.13" \
        -keyout "$work/key$index.pem" -out "$work/cert$index.pem" 2>/dev/null
    # -legacy where OpenSSL 3 is installed: security reads only the older
    # PKCS#12 encryption.
    legacy=()
    if openssl version | grep -q '^OpenSSL 3'; then legacy=(-legacy); fi
    openssl pkcs12 -export "${legacy[@]}" -inkey "$work/key$index.pem" -in "$work/cert$index.pem" \
        -passout "pass:$password" -out "$work/identity$index.p12"
    security import "$work/identity$index.p12" -k "$keychain" -P "$password" -T /usr/bin/pkgbuild -T /usr/bin/productsign
    rm -f "$work/key$index.pem"
done
security set-key-partition-list -S apple-tool:,apple: -s -k "$password" "$keychain" >/dev/null
security list-keychains -d user -s "$keychain" "${search_list[@]}"
security find-identity -v "$keychain" || true

php "$root/scripts/e2e-macos-pkg-signature.php" "$name" "$work"
