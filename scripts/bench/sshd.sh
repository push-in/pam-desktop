#!/usr/bin/env bash
# A throwaway SSH server on 127.0.0.1:2222 for examples/terminal: its own
# host key, one ed25519 client key for the current user, /bin/sh -i as the
# shell. Prints the PAM_SSH_* variables the example reads, the host key's
# fingerprint included.
#
#   scripts/bench/sshd.sh start <dir>    (>> "$GITHUB_ENV" in CI)
#   scripts/bench/sshd.sh stop <dir>
set -euo pipefail
dir=$2
case $1 in
start)
    mkdir -p "$dir"
    dir=$(cd "$dir" && pwd)
    ssh-keygen -q -t ed25519 -N '' -f "$dir/host_key"
    ssh-keygen -q -t ed25519 -N '' -f "$dir/client_key"
    cp "$dir/client_key.pub" "$dir/authorized_keys"
    chmod 600 "$dir/authorized_keys"
    cat >"$dir/sshd_config" <<CONFIG
Port 2222
ListenAddress 127.0.0.1
HostKey $dir/host_key
PidFile $dir/sshd.pid
AuthorizedKeysFile $dir/authorized_keys
PasswordAuthentication no
KbdInteractiveAuthentication no
UsePAM $([ "$(uname -s)" = Darwin ] && echo no || echo yes)
StrictModes no
AllowUsers $(id -un)
ForceCommand /bin/sh -i
CONFIG
    [ "$(uname -s)" = Darwin ] || sudo mkdir -p /run/sshd
    sudo /usr/sbin/sshd -f "$dir/sshd_config" -E "$dir/sshd.log"
    for _ in $(seq 1 50); do [ -s "$dir/sshd.pid" ] && break; sleep 0.1; done
    ssh -q -o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -i "$dir/client_key" \
        -p 2222 "$(id -un)@127.0.0.1" true </dev/null >&2 || { sudo cat "$dir/sshd.log" >&2; exit 1; }
    echo "PAM_SSH_HOST=127.0.0.1"
    echo "PAM_SSH_PORT=2222"
    echo "PAM_SSH_USER=$(id -un)"
    echo "PAM_SSH_KEY=$dir/client_key"
    # examples/terminal logs in only to the host key it is given
    echo "PAM_SSH_FINGERPRINT=$(ssh-keygen -lf "$dir/host_key.pub" | awk '{print $2}')"
    ;;
stop)
    [ ! -s "$dir/sshd.pid" ] || sudo kill "$(cat "$dir/sshd.pid")"
    ;;
esac
