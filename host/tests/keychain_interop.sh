#!/bin/bash
# Runs inside a private dbus-run-session: a throwaway gnome-keyring with its
# data and sockets in the scratchpad; never the user's keyring.
set -u
S=$1; RUST=$2; C=$3; W=$S/desktop/s7-keyring
# The runtime directory holds the daemon's sockets: its path must fit a
# socket address (108 bytes), which the scratchpad's does not.
RUN=$(mktemp -d /tmp/pam-keyring.XXXXXX)
export XDG_DATA_HOME=$W/data XDG_RUNTIME_DIR=$RUN XDG_CONFIG_HOME=$W/config HOME=$W/home
# No display: a keyring prompt must never reach the user's screen.
unset DISPLAY WAYLAND_DISPLAY
mkdir -p $XDG_DATA_HOME $XDG_RUNTIME_DIR $XDG_CONFIG_HOME $HOME; chmod 700 $XDG_RUNTIME_DIR
# A control socket left by an earlier run would stop the daemon binding.
rm -rf $XDG_RUNTIME_DIR/keyring
printf 'throwaway' | gnome-keyring-daemon --foreground --unlock --components=secrets >$W/daemon.log 2>&1 &
pid=$!
sleep 1.5
if ! kill -0 $pid 2>/dev/null || [ ! -S $XDG_RUNTIME_DIR/keyring/control ]; then
  echo "the throwaway keyring did not start:"; cat $W/daemon.log; rm -rf $RUN; exit 1
fi
hex() { printf '%s' "$1" | od -An -tx1 | tr -d ' \n'; }
wm() { # wiremap of key [value]
  python3 -c '
import struct,sys
e=sorted([("key",sys.argv[1])]+([("value",sys.argv[2])] if len(sys.argv)>2 else []))
o=struct.pack("<H",len(e))
for k,v in e:
    b=v.encode(); o+=struct.pack("<H",len(k))+k.encode()+b"\x01"+struct.pack("<I",len(b))+b
print(o.hex())' "$@"; }
BIG=$(python3 -c 'print("x"*3000)')
{ echo "set $(wm rust-small valor-rust)"; echo "set $(wm rust-big "$BIG")"; } | $RUST trace secure-keychain $W/app-data dev.pam.recorder
{ echo "set $(wm c-small valor-c)"; echo "set $(wm c-big "$BIG")"; } | $C trace secure-keychain $W/app-data dev.pam.recorder
reads() { for k in rust-small rust-big c-small c-big missing; do echo "get $(wm $k)"; done; }
reads | $RUST trace secure-keychain $W/app-data dev.pam.recorder > $W/rust.out
reads | $C trace secure-keychain $W/app-data dev.pam.recorder > $W/c.out
echo "delete $(wm rust-small)" | $C trace secure-keychain $W/app-data dev.pam.recorder >/dev/null
echo "delete $(wm c-big)" | $RUST trace secure-keychain $W/app-data dev.pam.recorder >/dev/null
reads | $RUST trace secure-keychain $W/app-data dev.pam.recorder > $W/rust2.out
reads | $C trace secure-keychain $W/app-data dev.pam.recorder > $W/c2.out
kill $pid; wait $pid 2>/dev/null; rm -rf $RUN
echo "== reads"; paste -d'|' $W/rust.out $W/c.out | cut -c1-200
echo "== after cross deletes"; paste -d'|' $W/rust2.out $W/c2.out | cut -c1-200
cmp $W/rust.out $W/c.out && cmp $W/rust2.out $W/c2.out && echo KEYCHAIN-INTEROP-SAME
