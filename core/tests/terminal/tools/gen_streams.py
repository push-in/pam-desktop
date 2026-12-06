#!/usr/bin/env python3
"""Writes the large synthetic streams the cases feed (too big to keep in
git) into streams/generated/. Run with python3 before the cases."""
import os

here = os.path.dirname(os.path.abspath(__file__))
out = os.path.join(here, "..", "streams", "generated")
os.makedirs(out, exist_ok=True)
# A synchronized update that outgrows vte's 2 MiB buffer without an ESU.
data = b"\x1b[?2026h" + b"".join(b"line %06d\r\n" % i for i in range(200000)) + b"tail"
with open(os.path.join(out, "sync_overflow.bin"), "wb") as handle:
    handle.write(data)
