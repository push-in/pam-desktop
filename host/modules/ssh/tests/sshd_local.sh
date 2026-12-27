#!/bin/sh
# An OpenSSH server run as the current user, for the tests that need only key
# authentication and the server's log (the host key confirmation test in
# test_ssh.c): on 127.0.0.1, with its own host key, one ed25519 client key and
# its log at LogLevel DEBUG in <dir>/sshd.log. No root and no container, so it
# also runs where tests/sshd_container.sh cannot. Password authentication needs
# root, so test_ssh's end-to-end test still needs tests/sshd_container.sh.
#
#   sshd_local.sh start <dir> <port>   prints the PAM_SSH_TEST_* variables
#   sshd_local.sh stop <dir>
#
# SSHD overrides the server binary (/usr/sbin/sshd).
set -eu
case "${1:-}" in
start)
    dir=$2 port=$3
    sshd=${SSHD:-/usr/sbin/sshd}
    if [ ! -x "$sshd" ]; then
        echo "sshd_local.sh: no OpenSSH server at $sshd (install openssh-server or set SSHD)" >&2
        exit 1
    fi
    mkdir -p "$dir"
    dir=$(cd "$dir" && pwd)
    rm -f "$dir/host_key" "$dir/host_key.pub" "$dir/client_key" "$dir/client_key.pub"
    ssh-keygen -q -t ed25519 -N '' -C pam-ssh-test-host -f "$dir/host_key"
    ssh-keygen -q -t ed25519 -N '' -C pam-ssh-test-client -f "$dir/client_key"
    cp "$dir/client_key.pub" "$dir/authorized_keys"
    chmod 600 "$dir/authorized_keys"
    # DEBUG, not VERBOSE: only DEBUG logs the `none` request a client sends to
    # list the authentication methods.
    cat > "$dir/sshd_config" <<CONFIG
Port $port
ListenAddress 127.0.0.1
HostKey $dir/host_key
PidFile $dir/sshd.pid
AuthorizedKeysFile $dir/authorized_keys
PasswordAuthentication no
KbdInteractiveAuthentication no
UsePAM no
StrictModes no
AllowUsers $(id -un)
LogLevel DEBUG
# test_session_slots opens 17 at once; the default 10:30:100 drops some
MaxStartups 128:30:256
CONFIG
    # OpenSSH 9.8 and later penalise a source whose connections end without
    # authenticating, and the tests make such connections on purpose.
    if "$sshd" -t -f "$dir/sshd_config" -o PerSourcePenalties=no 2>/dev/null; then
        echo "PerSourcePenalties no" >> "$dir/sshd_config"
    fi
    : > "$dir/sshd.log"
    "$sshd" -f "$dir/sshd_config" -E "$dir/sshd.log"
    # wait for the banner
    i=0
    while [ $i -lt 100 ]; do
        if python3 -I -c "import socket,sys; s=socket.create_connection(('127.0.0.1',$port),1); s.settimeout(1); sys.exit(0 if s.recv(8).startswith(b'SSH-2.0-') else 1)" 2>/dev/null; then
            echo "PAM_SSH_TEST_PORT=$port"
            echo "PAM_SSH_TEST_USER=$(id -un)"
            echo "PAM_SSH_TEST_KEY=$dir/client_key"
            echo "PAM_SSH_TEST_SSHD_LOG=$dir/sshd.log"
            exit 0
        fi
        i=$((i + 1))
        sleep 0.2
    done
    echo "sshd did not start:" >&2
    cat "$dir/sshd.log" >&2
    exit 1
    ;;
stop)
    dir=$2
    if [ -s "$dir/sshd.pid" ]; then
        kill "$(cat "$dir/sshd.pid")"
        rm -f "$dir/sshd.pid"
    fi
    ;;
*)
    echo "usage: $0 start <dir> <port> | stop <dir>" >&2
    exit 2
    ;;
esac
