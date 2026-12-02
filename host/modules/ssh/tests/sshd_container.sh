#!/bin/sh
# A throwaway OpenSSH server for the end-to-end and parity tests (docs/ssh.md),
# on 127.0.0.1 only. Started and removed by its exact container id.
#
#   sshd_container.sh start <dir> <port> <argon2_helper>   keys in <dir>, id in <dir>/container
#   sshd_container.sh stop <dir>
#
# Then: PAM_SSH_TEST_PORT=<port> PAM_SSH_TEST_PASSWORD=pam-test-pass
#       PAM_SSH_TEST_KEY=<dir>/keys/id_ed25519 PAM_SSH_TEST_KEYS=<dir>/keys
set -eu
here=$(cd "$(dirname "$0")" && pwd)
case "${1:-}" in
start)
    dir=$2 port=$3 helper=$4
    mkdir -p "$dir/keys" "$dir/entry"
    python3 -I "$here/make_test_keys.py" "$dir/keys" "$helper"
    printf '#!/bin/sh\necho pam:pam-test-pass | chpasswd\nusermod -s /bin/sh pam\n' > "$dir/entry/10-password"
    chmod +x "$dir/entry/10-password"
    # sshd's StrictModes: no group or world write on the keys
    chmod 755 "$dir/keys/authorized" && chmod 644 "$dir/keys/authorized/pam"
    id=$(docker run -d -p "127.0.0.1:$port:22" \
        -e SSH_USERS=pam:1000:1000 -e SSH_ENABLE_PASSWORD_AUTH=true -e TCP_FORWARDING=true \
        -v "$dir/keys/authorized:/etc/authorized_keys:ro" -v "$dir/entry:/etc/entrypoint.d:ro" \
        panubo/sshd)
    echo "$id" > "$dir/container"
    # wait for the banner
    i=0
    while [ $i -lt 100 ]; do
        if python3 -I -c "import socket,sys; s=socket.create_connection(('127.0.0.1',$port),1); s.settimeout(1); sys.exit(0 if s.recv(8).startswith(b'SSH-2.0-') else 1)" 2>/dev/null; then
            echo "$id"
            exit 0
        fi
        i=$((i + 1))
        sleep 0.2
    done
    echo "sshd did not start" >&2
    exit 1
    ;;
stop)
    dir=$2
    id=$(cat "$dir/container")
    docker rm -f "$id" >/dev/null
    rm -f "$dir/container"
    ;;
*)
    echo "usage: $0 start <dir> <port> <argon2_helper> | stop <dir>" >&2
    exit 2
    ;;
esac
