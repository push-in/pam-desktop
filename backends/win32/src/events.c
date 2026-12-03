/* events.rs: keyboard state and key names (W3C `KeyboardEvent.key`). */
#include "w32.h"
#include "upper_table.h"

static bool is_down(int key) { return GetKeyState(key) < 0; }

pam_desktop_modifiers events_modifiers(void)
{
    return (pam_desktop_modifiers){is_down(VK_SHIFT), is_down(VK_CONTROL), is_down(VK_MENU),
                                   is_down(VK_LWIN) || is_down(VK_RWIN)};
}

static const char *named(uint32_t key)
{
    switch (key) {
    case VK_RETURN: return "Enter";
    case VK_ESCAPE: return "Escape";
    case VK_TAB: return "Tab";
    case VK_BACK: return "Backspace";
    case VK_DELETE: return "Delete";
    case VK_INSERT: return "Insert";
    case VK_LEFT: return "ArrowLeft";
    case VK_RIGHT: return "ArrowRight";
    case VK_UP: return "ArrowUp";
    case VK_DOWN: return "ArrowDown";
    case VK_HOME: return "Home";
    case VK_END: return "End";
    case VK_PRIOR: return "PageUp";
    case VK_NEXT: return "PageDown";
    case VK_SPACE: return " ";
    case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: return "Shift";
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return "Control";
    case VK_MENU: case VK_LMENU: case VK_RMENU: return "Alt";
    case VK_LWIN: case VK_RWIN: return "Meta";
    case VK_CAPITAL: return "CapsLock";
    case VK_NUMLOCK: return "NumLock";
    case VK_SCROLL: return "ScrollLock";
    case VK_APPS: return "ContextMenu";
    case VK_SNAPSHOT: return "PrintScreen";
    case VK_PAUSE: return "Pause";
    case VK_BROWSER_BACK: return "BrowserBack";
    default: return NULL;
    }
}

bool events_is_modifier(uint32_t key)
{
    if (key > 0xFFFF)
        return false;
    const char *name = named(key);
    return name && (!strcmp(name, "Shift") || !strcmp(name, "Control") || !strcmp(name, "Alt") || !strcmp(name, "Meta"));
}

/* `char::is_control` (Cc) on the UTF-16 units: controls are all in the BMP. */
static bool is_control(WCHAR unit) { return unit < 0x20 || (unit >= 0x7F && unit <= 0x9F); }

/* NULL for None. */
static char *typed(uint32_t key, uint32_t scan_code, const BYTE *state)
{
    WCHAR buffer[8] = {0};
    /* Flag 0x4: do not change the keyboard state (dead keys stay pending). */
    int count = ToUnicode(key, scan_code, state, buffer, 8, 0x4);
    if (count < 0)
        return _strdup("Dead");
    if (count > 8)
        count = 8;
    if (count == 0)
        return NULL;
    for (int i = 0; i < count; i++)
        if (is_control(buffer[i]))
            return NULL;
    return from_wide(buffer, count);
}

char *events_key_name(uint32_t key, uint32_t scan_code)
{
    if (key > 0xFFFF)
        return _strdup("Unidentified");
    const char *name = named(key);
    if (name)
        return _strdup(name);
    if (key >= VK_F1 && key <= VK_F24) {
        char buffer[8];
        snprintf(buffer, sizeof buffer, "F%u", key - VK_F1 + 1);
        return _strdup(buffer);
    }
    BYTE state[256];
    if (!GetKeyboardState(state))
        return _strdup("Unidentified");
    char *text = typed(key, scan_code, state);
    if (text)
        return text;
    const int modifiers[] = {VK_CONTROL, VK_LCONTROL, VK_RCONTROL, VK_MENU, VK_LMENU, VK_RMENU};
    for (size_t i = 0; i < sizeof modifiers / sizeof *modifiers; i++)
        state[modifiers[i]] = 0;
    text = typed(key, scan_code, state);
    return text ? text : _strdup("Unidentified");
}

/* Rust `str::parse::<u16>`: optional '+', decimal digits, in range. */
static bool parse_u16(const char *s, uint16_t *out)
{
    if (*s == '+')
        s++;
    if (!*s)
        return false;
    uint32_t value = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return false;
        value = value * 10 + (uint32_t)(*s - '0');
        if (value > 0xFFFF)
            return false;
    }
    *out = (uint16_t)value;
    return true;
}

bool events_virtual_key(const char *name, uint16_t *out)
{
    static const struct {
        const char *name;
        uint16_t key;
    } fixed[] = {
        {"Enter", VK_RETURN}, {"Escape", VK_ESCAPE}, {"Tab", VK_TAB},        {"Backspace", VK_BACK},
        {"Delete", VK_DELETE}, {"Insert", VK_INSERT}, {"ArrowLeft", VK_LEFT}, {"ArrowRight", VK_RIGHT},
        {"ArrowUp", VK_UP},   {"ArrowDown", VK_DOWN}, {"Home", VK_HOME},      {"End", VK_END},
        {"PageUp", VK_PRIOR}, {"PageDown", VK_NEXT},  {" ", VK_SPACE},        {"+", VK_OEM_PLUS},
        {"-", VK_OEM_MINUS},  {",", VK_OEM_COMMA},    {".", VK_OEM_PERIOD},   {"/", VK_OEM_2},
    };
    for (size_t i = 0; i < sizeof fixed / sizeof *fixed; i++) {
        if (!strcmp(name, fixed[i].name)) {
            *out = fixed[i].key;
            return true;
        }
    }
    uint16_t number;
    if (name[0] == 'F' && parse_u16(name + 1, &number)) {
        if (number >= 1 && number <= 24) {
            *out = (uint16_t)(VK_F1 + number - 1);
            return true;
        }
        return false;
    }
    /* Exactly one character. */
    WCHAR *units = wide(name);
    size_t count = 0;
    while (units[count])
        count++;
    bool single = count == 1 || (count == 2 && units[0] >= 0xD800 && units[0] < 0xDC00);
    if (!single || !name[0]) {
        free(units);
        return false;
    }
    WCHAR unit = units[0];
    free(units);
    if (count == 2)
        return false; /* outside the BMP: encode_utf16 gives two units */
    if (unit < 0x80 && ((unit >= '0' && unit <= '9') || (unit >= 'a' && unit <= 'z') || (unit >= 'A' && unit <= 'Z'))) {
        *out = (uint16_t)(unit >= 'a' && unit <= 'z' ? unit - 32 : unit);
        return true;
    }
    SHORT scanned = VkKeyScanW(unit);
    if (scanned == -1)
        return false;
    *out = (uint16_t)(scanned & 0xFF);
    return true;
}


/* The first code point of UTF-8 text (U+FFFD when malformed). */
static uint32_t utf8_decode(const char *text, size_t len)
{
    const unsigned char *s = (const unsigned char *)text;
    if (!len)
        return 0xFFFD;
    size_t n = s[0] < 0x80 ? 1 : s[0] >= 0xF0 ? 4 : s[0] >= 0xE0 ? 3 : s[0] >= 0xC0 ? 2 : 0;
    if (!n || n > len)
        return 0xFFFD;
    uint32_t cp = n == 1 ? s[0] : (uint32_t)(s[0] & (0x7F >> n));
    for (size_t i = 1; i < n; i++)
        cp = (cp << 6) | (s[i] & 0x3F);
    return cp;
}

static size_t utf8_encode(uint32_t cp, char *out)
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* `char::to_uppercase`: up to three code points in `out`, their count returned. */
size_t upper_char(uint32_t cp, uint32_t out[3])
{
    size_t lo = 0, hi = sizeof UPPER_MULTI / sizeof *UPPER_MULTI;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (UPPER_MULTI[mid].from == cp) {
            size_t n = 0;
            while (n < 3 && UPPER_MULTI[mid].to[n])
                out[n] = UPPER_MULTI[mid].to[n], n++;
            return n;
        }
        if (UPPER_MULTI[mid].from < cp)
            lo = mid + 1;
        else
            hi = mid;
    }
    lo = 0;
    hi = sizeof UPPER_RUNS / sizeof *UPPER_RUNS;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        const upper_run *run = &UPPER_RUNS[mid];
        if (cp < run->first)
            hi = mid;
        else if (cp > run->last)
            lo = mid + 1;
        else {
            out[0] = (cp - run->first) % run->stride ? cp : (uint32_t)((int64_t)cp + run->delta);
            return 1;
        }
    }
    out[0] = cp;
    return 1;
}

char *events_accelerator_label(const pam_desktop_accelerator *accelerator)
{
    w32_str label = {0};
    str_push(&label, "", 0);
    if (accelerator->modifiers.control)
        str_cat(&label, "Ctrl+");
    if (accelerator->modifiers.alt)
        str_cat(&label, "Alt+");
    if (accelerator->modifiers.shift)
        str_cat(&label, "Shift+");
    if (accelerator->modifiers.meta)
        str_cat(&label, "Win+");
    const char *key = accelerator->key.ptr;
    if (!strcmp(key, " "))
        str_cat(&label, "Space");
    else if (!strcmp(key, "ArrowLeft"))
        str_cat(&label, "Left");
    else if (!strcmp(key, "ArrowRight"))
        str_cat(&label, "Right");
    else if (!strcmp(key, "ArrowUp"))
        str_cat(&label, "Up");
    else if (!strcmp(key, "ArrowDown"))
        str_cat(&label, "Down");
    else if (!strcmp(key, "Escape"))
        str_cat(&label, "Esc");
    else if (!strcmp(key, "Delete"))
        str_cat(&label, "Del");
    else if (utf16_len(key, accelerator->key.len) == 1 ||
             (utf16_len(key, accelerator->key.len) == 2 && (unsigned char)key[0] >= 0xF0)) {
        /* One character: upper-cased as Rust's `char::to_uppercase`
           (full mappings: "ß" → "SS"). */
        uint32_t mapped[3];
        size_t count = upper_char(utf8_decode(key, accelerator->key.len), mapped);
        for (size_t i = 0; i < count; i++) {
            char bytes[4];
            str_push(&label, bytes, utf8_encode(mapped[i], bytes));
        }
    } else {
        str_push(&label, key, accelerator->key.len);
    }
    return label.data;
}
