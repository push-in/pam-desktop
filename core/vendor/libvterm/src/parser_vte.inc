/* PAM patch: the vte mode of the input state machine
 * (vterm_parser_set_vte_mode). It reproduces, byte for byte, the decisions of
 * vte 0.15 (the parser of alacritty_terminal, after Paul Williams' DEC
 * parser) and reports them through libvterm's own parser callbacks:
 *
 *   ground      C0 (NUL, CAN, SUB and DEL included) -> control; ESC ->
 *               control 0x1B, then escape; anything else -> text
 *   escape      ESC <intermediates up to 2> <final> -> escape callback (no C1
 *               hoisting); ESC [ ] P X ^ _ open CSI, OSC, DCS, SOS, PM, APC
 *   CSI         one private marker (as leader), up to 2 intermediates
 *               counting the marker, at most 32 values (parameters and
 *               sub-parameters, ':' marks CSI_ARG_FLAG_MORE), values saturate
 *               at 65535; a marker after parameters, a parameter byte after
 *               an intermediate, too many values or intermediates drop the
 *               sequence (CSI_IGNORE swallows up to the final byte)
 *   OSC         raw string (command = -1), C0 dropped, ended by BEL, ESC,
 *               CAN or SUB; vterm_parser_string_bel() tells BEL apart
 *   DCS/SOS/PM/APC  ignored (no callbacks); ended by ESC, CAN, SUB, and a
 *               DCS passthrough also by a raw 0x9C
 *
 * C0 inside CSI and escape sequences is executed (control callback); bytes
 * 0x7F and >= 0x80 there are ignored. */

#define VTE_MAX_INTERMEDIATES 2

static void vte_reset(VTerm *vt)
{
  vt->parser.intermedlen = 0;
  vt->parser.v.csi.leaderlen = 0;
  vt->parser.v.csi.argi = 0;
  vt->parser.v.csi.args[0] = CSI_ARG_MISSING;
  vt->parser.csi_ignoring = false;
  vt->parser.csi_digits = false;
}

/* vte action_collect: a private marker or an intermediate. */
static void vte_collect(VTerm *vt, unsigned char c, bool marker)
{
  if(vt->parser.v.csi.leaderlen + vt->parser.intermedlen >= VTE_MAX_INTERMEDIATES) {
    vt->parser.csi_ignoring = true;
    return;
  }
  if(marker)
    vt->parser.v.csi.leader[vt->parser.v.csi.leaderlen++] = c;
  else
    vt->parser.intermed[vt->parser.intermedlen++] = c;
}

/* vte action_param / action_subparam: closes the current value. */
static void vte_push(VTerm *vt, bool more)
{
  if(vt->parser.v.csi.argi >= CSI_ARGS_MAX) {
    vt->parser.csi_ignoring = true;
    return;
  }
  long value = vt->parser.csi_digits ? vt->parser.v.csi.args[vt->parser.v.csi.argi] : CSI_ARG_MISSING;
  vt->parser.v.csi.args[vt->parser.v.csi.argi] = value | (more ? CSI_ARG_FLAG_MORE : 0);
  vt->parser.v.csi.argi++;
  if(vt->parser.v.csi.argi < CSI_ARGS_MAX)
    vt->parser.v.csi.args[vt->parser.v.csi.argi] = CSI_ARG_MISSING;
  vt->parser.csi_digits = false;
}

static void vte_digit(VTerm *vt, unsigned char c)
{
  if(vt->parser.v.csi.argi >= CSI_ARGS_MAX) {
    vt->parser.csi_ignoring = true;
    return;
  }
  long *arg = &vt->parser.v.csi.args[vt->parser.v.csi.argi];
  if(!vt->parser.csi_digits) {
    *arg = 0;
    vt->parser.csi_digits = true;
  }
  long value = *arg * 10 + (c - '0');
  *arg = value > 65535 ? 65535 : value;
}

static void vte_csi_dispatch(VTerm *vt, unsigned char c)
{
  vte_push(vt, false);
  vt->parser.state = NORMAL;
  if(vt->parser.csi_ignoring)
    return;
  vt->parser.v.csi.leader[vt->parser.v.csi.leaderlen] = 0;
  vt->parser.intermed[vt->parser.intermedlen] = 0;
  do_csi(vt, (char)c);
}

static void vte_osc_flush(VTerm *vt, const char *start, const char *end, bool final)
{
  if(!start)
    start = end;
  string_fragment(vt, start, (size_t)(end - start), final);
}

static size_t input_write_vte(VTerm *vt, const char *bytes, size_t len)
{
  size_t pos = 0;
  /* Start of the pending OSC fragment. */
  const char *osc_start = vt->parser.state == OSC ? bytes : NULL;

  vt->parser.stop = false;

#define VTE_TO_ESCAPE() do { vte_reset(vt); vt->parser.state = NORMAL; vt->parser.in_esc = true; } while(0)
#define VTE_TO_GROUND() do { vt->parser.state = NORMAL; vt->parser.in_esc = false; } while(0)

  for( ; pos < len; pos++) {
    unsigned char c = (unsigned char)bytes[pos];

    switch(vt->parser.state) {
    case NORMAL:
      if(!vt->parser.in_esc) {
        /* Ground. */
        if(c == 0x1b) {
          do_control(vt, 0x1b);
          VTE_TO_ESCAPE();
        }
        else if(c < 0x20 || c == 0x7f) {
          do_control(vt, c);
        }
        else {
          size_t eaten = 0;
          if(vt->parser.callbacks && vt->parser.callbacks->text)
            eaten = (*vt->parser.callbacks->text)(bytes + pos, len - pos, vt->parser.cbdata);
          if(!eaten)
            eaten = 1;
          pos += eaten - 1;
        }
        break;
      }
      if(vt->parser.intermedlen == 0 && !vt->parser.csi_ignoring) {
        /* Escape. */
        if(c == 0x18 || c == 0x1a) {
          do_control(vt, c);
          VTE_TO_GROUND();
        }
        else if(c == 0x1b || c == 0x7f || c >= 0x80) {
          /* ignored */
        }
        else if(c < 0x20) {
          do_control(vt, c);
        }
        else if(c <= 0x2f) {
          vt->parser.intermed[vt->parser.intermedlen++] = c;
        }
        else if(c == '[') {
          vte_reset(vt);
          vt->parser.in_esc = false;
          vt->parser.state = CSI_LEADER;
        }
        else if(c == ']') {
          vt->parser.in_esc = false;
          vt->parser.state = OSC;
          vt->parser.v.osc.command = -1;
          vt->parser.string_initial = true;
          osc_start = bytes + pos + 1;
        }
        else if(c == 'P') {
          vte_reset(vt);
          vt->parser.in_esc = false;
          vt->parser.state = DCS;
          vt->parser.dcs_sub = 0;
        }
        else if(c == 'X' || c == '^' || c == '_') {
          vt->parser.in_esc = false;
          vt->parser.state = c == 'X' ? SOS : c == '^' ? PM : APC;
        }
        else {
          vt->parser.intermed[0] = 0;
          do_escape(vt, (char)c);
          VTE_TO_GROUND();
        }
        break;
      }
      /* Escape intermediate (csi_ignoring marks a third intermediate). */
      if(c == 0x18 || c == 0x1a) {
        do_control(vt, c);
        VTE_TO_GROUND();
      }
      else if(c == 0x1b) {
        VTE_TO_ESCAPE();
      }
      else if(c == 0x7f || c >= 0x80) {
        /* ignored */
      }
      else if(c < 0x20) {
        do_control(vt, c);
      }
      else if(c <= 0x2f) {
        if(vt->parser.intermedlen < VTE_MAX_INTERMEDIATES)
          vt->parser.intermed[vt->parser.intermedlen++] = c;
        else
          vt->parser.csi_ignoring = true;
      }
      else {
        do_escape(vt, (char)c);
        VTE_TO_GROUND();
      }
      break;

    case CSI_LEADER: /* vte CsiEntry */
    case CSI_ARGS:   /* vte CsiParam */
    case CSI_INTERMED:
    case CSI_IGNORE:
      if(c == 0x18 || c == 0x1a) {
        do_control(vt, c);
        VTE_TO_GROUND();
        break;
      }
      if(c == 0x1b) {
        VTE_TO_ESCAPE();
        break;
      }
      if(c < 0x20) {
        do_control(vt, c);
        break;
      }
      if(c == 0x7f || c >= 0x80)
        break;
      if(vt->parser.state == CSI_IGNORE) {
        if(c >= 0x40)
          vt->parser.state = NORMAL;
        break;
      }
      if(c >= 0x40) {
        vte_csi_dispatch(vt, c);
        break;
      }
      if(c <= 0x2f) {
        vte_collect(vt, c, false);
        vt->parser.state = CSI_INTERMED;
        break;
      }
      if(vt->parser.state == CSI_INTERMED) {
        vt->parser.state = CSI_IGNORE;
        break;
      }
      if(c <= '9')
        vte_digit(vt, c);
      else if(c == ':')
        vte_push(vt, true);
      else if(c == ';')
        vte_push(vt, false);
      else if(vt->parser.state == CSI_LEADER)
        vte_collect(vt, c, true);
      else {
        vt->parser.state = CSI_IGNORE;
        break;
      }
      vt->parser.state = CSI_ARGS;
      break;

    case OSC:
      if(c == 0x07) {
        vt->parser.string_bel = true;
        vte_osc_flush(vt, osc_start, bytes + pos, true);
        osc_start = NULL;
        VTE_TO_GROUND();
      }
      else if(c == 0x18 || c == 0x1a) {
        vt->parser.string_bel = false;
        vte_osc_flush(vt, osc_start, bytes + pos, true);
        osc_start = NULL;
        do_control(vt, c);
        VTE_TO_GROUND();
      }
      else if(c == 0x1b) {
        vt->parser.string_bel = false;
        vte_osc_flush(vt, osc_start, bytes + pos, true);
        osc_start = NULL;
        VTE_TO_ESCAPE();
      }
      else if(c < 0x20) {
        /* dropped from the string */
        vte_osc_flush(vt, osc_start, bytes + pos, false);
        osc_start = bytes + pos + 1;
      }
      break;

    case DCS:
      if(c == 0x18 || c == 0x1a) {
        do_control(vt, c);
        VTE_TO_GROUND();
        break;
      }
      if(c == 0x1b) {
        VTE_TO_ESCAPE();
        break;
      }
      switch(vt->parser.dcs_sub) {
      case 0: /* entry */
      case 1: /* param */
      case 2: /* intermediate */
        if(c < 0x20 || c == 0x7f || c >= 0x80)
          break;
        if(c <= 0x2f)
          vt->parser.dcs_sub = 2;
        else if(c >= 0x40)
          vt->parser.dcs_sub = 4;
        else if(vt->parser.dcs_sub == 2)
          vt->parser.dcs_sub = 3;
        else if(c >= 0x3c && vt->parser.dcs_sub == 1)
          vt->parser.dcs_sub = 3;
        else
          vt->parser.dcs_sub = 1;
        break;
      case 3: /* ignore */
        break;
      default: /* passthrough */
        if(c == 0x9c)
          VTE_TO_GROUND();
        break;
      }
      break;

    case SOS:
    case PM:
    case APC:
      if(c == 0x18 || c == 0x1a) {
        do_control(vt, c);
        VTE_TO_GROUND();
      }
      else if(c == 0x1b) {
        VTE_TO_ESCAPE();
      }
      break;

    case OSC_COMMAND:
    case DCS_COMMAND:
      /* upstream states, not used in vte mode */
      VTE_TO_GROUND();
      break;
    }

    if(vt->parser.stop) {
      pos++;
      break;
    }
  }

  if(vt->parser.state == OSC && osc_start)
    vte_osc_flush(vt, osc_start, bytes + pos, false);

#undef VTE_TO_ESCAPE
#undef VTE_TO_GROUND
  return pos;
}
