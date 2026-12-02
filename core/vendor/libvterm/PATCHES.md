# Local changes to libvterm 0.3.3

`git diff` against the commit "Vendor libvterm 0.3.3" shows them all. Three
files change and one is added; libvterm's state and screen layers are
untouched.

## 1. Security fixes in the upstream parser (always on)

- `src/parser.c`, CSI arguments: upstream increments `argi` on every `;` or
  `:` with no bound, so a CSI with more than 16 parameters writes past
  `args[CSI_ARGS_MAX]` inside `VTerm` (heap memory corruption from remote
  output, e.g. `printf '\e[1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1m'`).
  Extra parameters are now dropped.
- `src/parser.c`, CSI argument values: `args[i] *= 10` overflowed a `long`
  (undefined behaviour) on long digit strings and could reach
  `CSI_ARG_MISSING`. Values now saturate at 65535, as in vte.
- `src/vterm_internal.h`: `CSI_ARGS_MAX` is 32 (vte's `MAX_PARAMS`).

## 2. vte mode (opt-in: `vterm_parser_set_vte_mode`)

`src/parser_vte.inc` (new, included by `parser.c`) is a second input state
machine that makes the same decisions as vte 0.15, the parser of
alacritty_terminal that `crates/pam-desktop-ui` used, and reports them
through libvterm's own parser callbacks. The terminal component
(`core/src/terminal_input.c`) uses only this mode. Upstream behaviour is
unchanged when the mode is off.

What differs from upstream libvterm's parser, each a user-visible
difference against the Rust version (minimal sequences in
`docs/terminal.md`):

| | upstream libvterm | vte mode (= vte 0.15) |
|---|---|---|
| C1 controls (0x80-0x9F) | 8-bit CSI/OSC/DCS introducers | ignored (only UTF-8 text) |
| ESC inside a CSI | ends it, starts an escape | same, but ESC in the escape state is ignored |
| private marker after parameters (`CSI 1?m`) | taken as leader | sequence ignored |
| parameter byte after an intermediate | ends the sequence | sequence ignored (CSI ignore state) |
| intermediates | up to 15 | 2, markers included; more ignores the CSI |
| parameters | 16 | 32, sub-parameters included; more ignores the CSI |
| OSC | numeric command parsed by libvterm | raw string; the caller splits it as vte |
| OSC terminators | BEL, ST (ESC \\ and 0x9C) | BEL, ESC (any), CAN, SUB |
| C0 inside OSC | passed through | dropped |
| DCS, SOS, PM, APC | reported | swallowed (the element ignores them); DCS also ends on raw 0x9C |
| DEL in ground | control | reported as a control so the caller prints it (vte prints U+007F) |
| NUL | dropped unless `emit_nul` | reported |

Added API (`include/vterm.h`):

- `vterm_parser_set_vte_mode(vt, bool)`: switches the state machine.
- `vterm_parser_string_bel(vt)`: whether the OSC that just ended was ended
  by BEL (vte's `bell_terminated`, for the reply terminator).
- `vterm_parser_stop(vt)`: from a callback, makes `vterm_input_write`
  return after the current byte (vte's `advance_until_terminated`, used by
  synchronized updates).

New parser fields (`src/vterm_internal.h`): `vte`, `csi_ignoring`,
`csi_digits`, `dcs_sub`, `string_bel`, `stop`; new state `CSI_IGNORE`.
