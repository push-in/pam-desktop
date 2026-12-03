/* Process-local, bounded registration of the application's packaged fonts.
   Port of crates/pam-desktop-gtk/src/fonts.rs. */
#include "gtk_backend.h"

#include "pam_desktop_engine.h"

#include <fontconfig/fontconfig.h>
#include <limits.h>
#include <pango/pangofc-fontmap.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

void pgtk_invalidate_map(PangoFontMap *map)
{
    /* GTK's Linux PangoCairo map is a Fontconfig map: its config changed,
       not just its serial; cached fallback font sets go too. */
    if (PANGO_IS_FC_FONT_MAP(map))
        pango_fc_font_map_config_changed(PANGO_FC_FONT_MAP(map));
}

/* Whether Fontconfig has a font of exactly this family (case-insensitive). */
static bool has_family(const char *name)
{
    FcPattern *pattern = FcPatternCreate();
    FcObjectSet *objects = FcObjectSetCreate();
    if (!pattern || !objects) {
        if (pattern)
            FcPatternDestroy(pattern);
        if (objects)
            FcObjectSetDestroy(objects);
        return false;
    }
    FcPatternAddString(pattern, FC_FAMILY, (const FcChar8 *)name);
    FcObjectSetAdd(objects, FC_FAMILY);
    FcFontSet *fonts = FcFontList(NULL, pattern, objects);
    bool found = fonts && fonts->nfont > 0;
    if (fonts)
        FcFontSetDestroy(fonts);
    FcObjectSetDestroy(objects);
    FcPatternDestroy(pattern);
    return found;
}

/* Metric-compatible families Chromium lets stand in for each other. */
static const char *const EQUIVALENT[5][4] = {
    {"arial", "arimo", "liberation sans", NULL},
    {"times new roman", "tinos", "liberation serif", NULL},
    {"courier new", "cousine", "liberation mono", NULL},
    {"calibri", "carlito", NULL},
    {"cambria", "caladea", NULL},
};

static GHashTable *INSTALLED; /* lower-cased name -> family or "" + flag */

/* The installed family a CSS family name resolves to; NULL when none
   (g_free the result). */
static char *installed(const char *name)
{
    if (!INSTALLED)
        INSTALLED = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    char *key = g_ascii_strdown(name, -1);
    gpointer cached;
    if (g_hash_table_lookup_extended(INSTALLED, key, NULL, &cached)) {
        g_free(key);
        return cached ? g_strdup(cached) : NULL;
    }
    char *found = NULL;
    if (has_family(name)) {
        found = g_strdup(name);
    } else {
        for (size_t c = 0; c < 5 && !found; c++) {
            bool member = false;
            for (size_t i = 0; EQUIVALENT[c][i]; i++)
                member |= strcmp(EQUIVALENT[c][i], key) == 0;
            if (!member)
                continue;
            for (size_t i = 0; EQUIVALENT[c][i] && !found; i++)
                if (has_family(EQUIVALENT[c][i]))
                    found = g_strdup(EQUIVALENT[c][i]);
            break;
        }
    }
    if (g_hash_table_size(INSTALLED) < 256)
        g_hash_table_insert(INSTALLED, key, g_strdup(found));
    else
        g_free(key);
    return found;
}

const char *pgtk_default_hint_style(void)
{
    FcPattern *pattern = FcPatternCreate();
    if (!pattern)
        return NULL;
    FcConfigSubstitute(NULL, pattern, FcMatchPattern);
    FcDefaultSubstitute(pattern);
    FcBool hinting = 1;
    int style = 0;
    bool has_hinting = FcPatternGetBool(pattern, FC_HINTING, 0, &hinting) == FcResultMatch;
    bool has_style = FcPatternGetInteger(pattern, FC_HINT_STYLE, 0, &style) == FcResultMatch;
    FcPatternDestroy(pattern);
    if (has_hinting && hinting == 0)
        return "hintnone";
    if (!has_style)
        return NULL;
    switch (style) {
    case 0: return "hintnone";
    case 1: return "hintslight";
    case 2: return "hintmedium";
    default: return "hintfull";
    }
}

static struct {
    char *root; /* canonical; "" when unset */
    GHashTable *families; /* source -> family */
    uint64_t bytes;
} REGISTRY;

static void registry_reset(const char *root)
{
    g_free(REGISTRY.root);
    if (REGISTRY.families)
        g_hash_table_unref(REGISTRY.families);
    REGISTRY.root = g_strdup(root ? root : "");
    REGISTRY.families = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    REGISTRY.bytes = 0;
}

void pgtk_fonts_set_root(const char *root)
{
    char *canonical = realpath(root, NULL);
    registry_reset(canonical ? canonical : "");
    free(canonical);
}

/* Path::starts_with: whole components. */
static bool path_starts_with(const char *path, const char *root)
{
    size_t n = strlen(root);
    if (strncmp(path, root, n) != 0)
        return false;
    return path[n] == 0 || path[n] == '/' || (n > 0 && root[n - 1] == '/');
}

char *pgtk_asset_path(const char *root, const char *source)
{
    if (strncmp(source, "asset://", 8) != 0)
        return NULL;
    const char *relative = source + 8;
    if (!root[0] || !relative[0] || strpbrk(relative, "\\?#"))
        return NULL;
    /* Every component must be Normal: no root, `.`, `..` (Rust's
       components() drops empty and interior `.` parts, except a leading
       `.`). */
    if (relative[0] == '/')
        return NULL;
    {
        const char *p = relative;
        bool first = true;
        while (*p) {
            const char *end = strchr(p, '/');
            size_t n = end ? (size_t)(end - p) : strlen(p);
            if (n == 2 && p[0] == '.' && p[1] == '.')
                return NULL;
            if (n == 1 && p[0] == '.' && first)
                return NULL;
            if (n > 0)
                first = false;
            if (!end)
                break;
            p = end + 1;
        }
    }
    /* Extension of the file name: after its last dot (not a leading one). */
    const char *name = strrchr(relative, '/');
    name = name ? name + 1 : relative;
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name || (strcmp(dot + 1, "ttf") != 0 && strcmp(dot + 1, "otf") != 0))
        return NULL;
    char *joined = g_build_filename(root, relative, NULL);
    char *resolved = realpath(joined, NULL);
    g_free(joined);
    if (!resolved)
        return NULL;
    struct stat info;
    bool ok = path_starts_with(resolved, root) && stat(resolved, &info) == 0 && S_ISREG(info.st_mode);
    if (!ok) {
        free(resolved);
        return NULL;
    }
    char *out = g_strdup(resolved);
    free(resolved);
    return out;
}

char *pgtk_font_family(const char *source, bool *changed)
{
    *changed = false;
    if (strncmp(source, "asset://", 8) != 0)
        return g_strdup(source);
    if (!REGISTRY.families)
        registry_reset("");
    const char *known = g_hash_table_lookup(REGISTRY.families, source);
    if (known)
        return g_strdup(known);
    if (g_hash_table_size(REGISTRY.families) >= 32)
        return g_strdup("");
    char *path = pgtk_asset_path(REGISTRY.root, source);
    if (!path)
        return g_strdup("");
    struct stat info;
    if (stat(path, &info) != 0) {
        g_free(path);
        return g_strdup("");
    }
    uint64_t size = (uint64_t)info.st_size;
    if (size > 8u * 1024 * 1024 || REGISTRY.bytes + size > 64u * 1024 * 1024) {
        g_free(path);
        return g_strdup("");
    }
    int count = 0;
    FcPattern *pattern = FcFreeTypeQuery((const FcChar8 *)path, 0, NULL, &count);
    if (!pattern) {
        g_free(path);
        return g_strdup("");
    }
    FcChar8 *name = NULL;
    char *family = NULL;
    if (FcPatternGetString(pattern, FC_FAMILY, 0, &name) == FcResultMatch && name) {
        /* to_string_lossy: Fontconfig strings are UTF-8 already. */
        family = g_utf8_make_valid((const char *)name, -1);
    }
    FcPatternDestroy(pattern);
    if (family && !FcConfigAppFontAddFile(FcConfigGetCurrent(), (const FcChar8 *)path)) {
        g_free(family);
        family = NULL;
    }
    g_free(path);
    if (!family)
        return g_strdup("");
    REGISTRY.bytes += size;
    g_hash_table_insert(REGISTRY.families, g_strdup(source), g_strdup(family));
    *changed = true;
    return family;
}

/* The family CSS `system-ui` names: GTK's interface font, else
   Fontconfig's `sans-serif`. */
static const char *ui_family(void)
{
    static char *family;
    if (!gtk_is_initialized())
        return "sans-serif";
    if (family)
        return family;
    GtkSettings *settings = gtk_settings_get_default();
    char *font_name = NULL;
    if (settings)
        g_object_get(settings, "gtk-font-name", &font_name, NULL);
    if (font_name) {
        PangoFontDescription *description = pango_font_description_from_string(font_name);
        const char *name = pango_font_description_get_family(description);
        if (name) {
            char *trimmed = g_strstrip(g_strdup(name));
            if (trimmed[0])
                family = g_strdup(name);
            g_free(trimmed);
        }
        pango_font_description_free(description);
        g_free(font_name);
    }
    if (!family)
        family = g_strdup("sans-serif");
    return family;
}

typedef struct {
    bool changed, generic, named;
    GPtrArray *names;
} Stack;

static void add_name(Stack *stack, const char *name)
{
    /* Pango separates families by commas. */
    char *clean = g_strdup(name);
    for (char *p = clean; *p; p++)
        if (*p == ',')
            *p = ' ';
    if (!clean[0]) {
        g_free(clean);
        return;
    }
    for (guint i = 0; i < stack->names->len; i++) {
        if (strcmp(stack->names->pdata[i], clean) == 0) {
            g_free(clean);
            return;
        }
    }
    g_ptr_array_add(stack->names, clean);
}

static void stack_entry(Stack *stack, const PamDesktopFontFamily *family_entry)
{
    PamDesktopFontFamilyKind kind = family_entry->kind;
    stack->generic |= kind != PAM_DESKTOP_FONT_FAMILY_ASSET && kind != PAM_DESKTOP_FONT_FAMILY_NAMED;
    stack->named = true;
    char *entry = g_strndup((const char *)family_entry->name, family_entry->name_length);
    switch (kind) {
    case PAM_DESKTOP_FONT_FAMILY_ASSET: {
        bool loaded;
        char *family = pgtk_font_family(entry, &loaded);
        stack->changed |= loaded;
        add_name(stack, family);
        g_free(family);
        break;
    }
    case PAM_DESKTOP_FONT_FAMILY_SYSTEM_UI:
    case PAM_DESKTOP_FONT_FAMILY_ROUNDED:
        add_name(stack, ui_family());
        break;
    case PAM_DESKTOP_FONT_FAMILY_MONOSPACE:
        add_name(stack, "monospace");
        break;
    case PAM_DESKTOP_FONT_FAMILY_SERIF:
        add_name(stack, "serif");
        break;
    case PAM_DESKTOP_FONT_FAMILY_NAMED: {
        char *found = installed(entry);
        if (found) {
            add_name(stack, found);
            g_free(found);
        }
        break;
    }
    }
    g_free(entry);
}

char *pgtk_font_stack(const char *list, bool *changed)
{
    /* Safari's ui-* families match nothing on Linux, as in Chromium. */
    GString *linux_list = g_string_new(NULL);
    char **entries = g_strsplit(list, ",", -1);
    bool first = true;
    for (char **entry = entries; *entry; entry++) {
        char *name = pgtk_trim_dup(*entry);
        size_t n = strlen(name);
        char *start = name;
        while (*start == '"' || *start == '\'')
            start++, n--;
        while (n > 0 && (start[n - 1] == '"' || start[n - 1] == '\''))
            n--;
        char *unquoted = g_strndup(start, n);
        char *trimmed = pgtk_trim_dup(unquoted);
        char *lower = g_ascii_strdown(trimmed, -1);
        bool skip = strcmp(lower, "ui-monospace") == 0 || strcmp(lower, "ui-serif") == 0 ||
                    strcmp(lower, "ui-sans-serif") == 0 || strcmp(lower, "ui-rounded") == 0;
        if (!skip) {
            if (!first)
                g_string_append_c(linux_list, ',');
            g_string_append(linux_list, *entry);
            first = false;
        }
        g_free(name);
        g_free(unquoted);
        g_free(trimmed);
        g_free(lower);
    }
    g_strfreev(entries);
    Stack stack = {false, false, false, g_ptr_array_new_with_free_func(g_free)};
    /* font_family::families, from the shared engine (desktop profile). */
    PamDesktopFontFamily family_entry;
    size_t cursor = 0;
    while (pam_desktop_font_family_next((const uint8_t *)linux_list->str, linux_list->len, &cursor, &family_entry))
        stack_entry(&stack, &family_entry);
    g_string_free(linux_list, TRUE);
    if (!stack.generic && stack.named)
        add_name(&stack, ui_family());
    GString *out = g_string_new(NULL);
    for (guint i = 0; i < stack.names->len; i++) {
        if (i)
            g_string_append_c(out, ',');
        g_string_append(out, stack.names->pdata[i]);
    }
    g_ptr_array_unref(stack.names);
    *changed = stack.changed;
    return g_string_free(out, FALSE);
}

char *pgtk_css_list(const char *pango)
{
    GString *out = g_string_new(NULL);
    char **names = g_strsplit(pango, ",", -1);
    bool first = true;
    for (char **name = names; *name; name++) {
        char *trimmed = pgtk_trim_dup(*name);
        GString *clean = g_string_new(NULL);
        for (const char *p = trimmed; *p; p++)
            if (!strchr("\"\\;{}", *p))
                g_string_append_c(clean, *p);
        if (clean->len) {
            if (!first)
                g_string_append(out, ", ");
            g_string_append_printf(out, "\"%s\"", clean->str);
            first = false;
        }
        g_string_free(clean, TRUE);
        g_free(trimmed);
    }
    g_strfreev(names);
    return g_string_free(out, FALSE);
}
