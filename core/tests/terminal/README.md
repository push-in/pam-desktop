# Terminal parity tests (stage 5g)

The C terminal (`core/include/pd_terminal.h`) must leave the same state as
the Rust one (alacritty_terminal 0.26 driven by vte 0.15, with the
listener and paint code of `crates/pam-desktop-ui/src/terminal.rs`) for the
same bytes. Both sides read the same case files and print a normalized
snapshot; the outputs are compared byte for byte.

- `recorder/`: the Rust side (standalone crate, not a workspace member).
  `build.rs` copies the paint items of `terminal.rs` verbatim.
- `driver.c`: the C side.
- `compare.py`: runs both on each case, prints `ok` or the first differing
  line.
- `cases/*.case`: the compared cases. `deviations/*.case`: inputs on which
  alacritty panics or never returns; run only by the C driver (ASan).
- `streams/`: byte streams fed by `feedfile`. `session_*.bin` are real
  programs recorded with `tools/record_pty.py` from the scripts in
  `sessions/` (bash, vim, less, htop, top, nano, whiptail, man; htop and top
  run with `-u nobody`, so no process of the machine is listed).
  `streams/generated/` is written by `tools/gen_streams.py` (too large for
  git).
- `tools/fuzz_diff.py`: seeded differential fuzz (random streams, chunking,
  resizes, scrolls, selections, paints) through both sides.
- `tools/stock_diff.py` + `tools/stock_vterm.c`: the same minimal sequences
  through alacritty and through stock libvterm (its own state and screen),
  to list where the two differ (`docs/terminal.md`).
- `fuzz.c`: bounded random fuzz of the C side alone, run under ASan/UBSan.
- `unit/`: ports of the Rust unit tests of `terminal.rs` and
  `modules/terminal.rs`.

## Running

```sh
cd core
S=/some/scratch
python3 tests/terminal/tools/gen_streams.py
CARGO_TARGET_DIR=$S/target cargo build --offline --release \
    --manifest-path tests/terminal/recorder/Cargo.toml
make -f terminal.mk BUILD=$S/build all test asan
cd tests/terminal
python3 compare.py $S/target/release/pam-desktop-terminal-recorder $S/build/terminal_driver cases/*.case
python3 tools/fuzz_diff.py $S/target/release/pam-desktop-terminal-recorder $S/build/terminal_driver $S/fuzz 1 3000
```

## Case format

One operation per line; `#` starts a comment. Each side echoes the line as
`> op` and then prints what it produced.

| op | meaning |
|---|---|
| `term <cols> <rows> <scrollback>` | a new terminal (listener events print as `ev ...`) |
| `feed <text>` | `Processor::advance` with the bytes; escapes `\e \r \n \t \a \b \0 \s \\ \xNN` |
| `feedfile <path> [chunk]` | the file's bytes, relative to the case, in chunks of `chunk` bytes |
| `resize <cols> <rows>` | `Term::resize` |
| `scroll top\|bottom\|pageup\|pagedown\|delta <n>` | `Term::scroll_display` |
| `select <simple\|block\|semantic\|lines> <line> <col> <l\|r>` | `Selection::new` |
| `update <line> <col> <l\|r>` | `Selection::update` of the current selection |
| `clearsel` | no selection |
| `focus <0\|1>` | focus used by the next `paint` |
| `snap` | grid snapshot: size, history, offset, cursor, mode, every line with attributes (runs as `[fg bg flags]`, zero-width marks as `+\uX;`), selection range and text |
| `paint` | the draw list of `paint_grid` (floats as bit patterns) |
| `key <name> <mods> <app>` | the bytes `encode_key` returns (`mods`: `-` or any of `s c a m`) |
| `paste <bracketed> <text>` | `paste_bytes` |
| `gridsize <w> <h> <cw> <ch>` | `grid_size` |
| `palette <text>` | `parse_palette` |
