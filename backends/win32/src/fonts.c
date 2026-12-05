/* fonts.rs: fonts packaged with the application (`asset://` families), as
 * private DirectWrite collections. Bounded: at most 32 fonts, 8 MiB per
 * file, 64 MiB in all; paths stay inside the asset root. */
#include "w32.h"

#define MAX_FONTS 32
#define MAX_FILE_BYTES (8ull << 20)
#define MAX_TOTAL_BYTES (64ull << 20)

typedef struct registry_entry {
    char *source;
    bool loaded;
    w32_asset_font font;
} registry_entry;

static struct {
    WCHAR *root; /* canonical, NULL when unset */
    VEC(registry_entry) fonts;
    uint64_t bytes;
} registry;

/* `Path::canonicalize` on Windows: the final path of an existing file or
 * directory (`\\?\C:\…`), malloc'ed; NULL when it does not exist. */
static WCHAR *canonicalize(const WCHAR *path)
{
    HANDLE file = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                              FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return NULL;
    DWORD length = GetFinalPathNameByHandleW(file, NULL, 0, VOLUME_NAME_DOS);
    WCHAR *out = NULL;
    if (length) {
        out = calloc(length + 1, sizeof(WCHAR));
        if (!GetFinalPathNameByHandleW(file, out, length + 1, VOLUME_NAME_DOS)) {
            free(out);
            out = NULL;
        }
    }
    CloseHandle(file);
    return out;
}

void fonts_set_root(const char *root)
{
    for (size_t i = 0; i < registry.fonts.len; i++) {
        free(registry.fonts.data[i].source);
        free(registry.fonts.data[i].font.family);
        free(registry.fonts.data[i].font.wfamily);
        RELEASE(registry.fonts.data[i].font.collection);
    }
    VEC_FREE(registry.fonts);
    free(registry.root);
    registry.bytes = 0;
    WCHAR *wroot = wide(root);
    registry.root = wroot[0] ? canonicalize(wroot) : NULL;
    free(wroot);
}

/* `asset_path`: the canonical file an `asset://` source names inside
 * `root` (UTF-8 root, canonical or not), malloc'ed UTF-8; NULL for None. */
static WCHAR *asset_path_w(const WCHAR *root, const char *source)
{
    if (strncmp(source, "asset://", 8) != 0)
        return NULL;
    const char *relative = source + 8;
    if (!root || !root[0] || !relative[0] || strpbrk(relative, "\\?#:"))
        return NULL;
    /* Components: all Normal (no root, no "..", no leading "."). */
    const char *at = relative;
    if (*at == '/')
        return NULL;
    bool first = true;
    const char *last = NULL;
    size_t last_len = 0;
    while (*at) {
        const char *end = strchr(at, '/');
        size_t len = end ? (size_t)(end - at) : strlen(at);
        if (len == 2 && at[0] == '.' && at[1] == '.')
            return NULL;
        if (len == 1 && at[0] == '.' && first)
            return NULL;
        if (len && !(len == 1 && at[0] == '.')) {
            last = at;
            last_len = len;
        }
        if (len)
            first = false;
        at += len;
        while (*at == '/')
            at++;
    }
    if (!last)
        return NULL;
    /* Path::extension of the file name. */
    const char *dot = NULL;
    for (size_t i = 0; i < last_len; i++)
        if (last[i] == '.')
            dot = last + i;
    if (!dot || dot == last)
        return NULL;
    size_t ext_len = last_len - (size_t)(dot + 1 - last);
    char ext[8] = {0};
    if (ext_len != 3)
        return NULL;
    for (size_t i = 0; i < 3; i++)
        ext[i] = (char)((dot[1 + i] >= 'A' && dot[1 + i] <= 'Z') ? dot[1 + i] + 32 : dot[1 + i]);
    if (strcmp(ext, "ttf") != 0 && strcmp(ext, "otf") != 0)
        return NULL;
    WCHAR *wrel = wide(relative);
    size_t root_len = wcslen(root), rel_len = wcslen(wrel);
    WCHAR *joined = calloc(root_len + rel_len + 2, sizeof(WCHAR));
    memcpy(joined, root, root_len * sizeof(WCHAR));
    size_t n = root_len;
    if (n && joined[n - 1] != L'\\')
        joined[n++] = L'\\';
    for (size_t i = 0; i < rel_len; i++)
        joined[n++] = wrel[i] == L'/' ? L'\\' : wrel[i];
    free(wrel);
    WCHAR *resolved = canonicalize(joined);
    free(joined);
    if (!resolved)
        return NULL;
    WCHAR *croot = canonicalize(root);
    bool inside = false;
    if (croot) {
        size_t cl = wcslen(croot);
        while (cl && croot[cl - 1] == L'\\')
            cl--;
        inside = wcsncmp(resolved, croot, cl) == 0 && (resolved[cl] == L'\\' || resolved[cl] == 0);
        free(croot);
    }
    DWORD attributes = GetFileAttributesW(resolved);
    bool is_file = attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
    if (!inside || !is_file) {
        free(resolved);
        return NULL;
    }
    return resolved;
}

char *fonts_asset_path(const char *root, const char *source)
{
    WCHAR *wroot = wide(root);
    WCHAR *path = asset_path_w(wroot, source);
    free(wroot);
    if (!path)
        return NULL;
    char *out = from_wide(path, -1);
    free(path);
    return out;
}

static bool load(IDWriteFactory *dwrite, const WCHAR *file, w32_asset_font *out)
{
    IDWriteFactory5 *factory = NULL;
    IDWriteFontFile *reference = NULL;
    IDWriteFontSetBuilder1 *builder = NULL;
    IDWriteFontSet *set = NULL;
    IDWriteFontCollection1 *collection1 = NULL;
    IDWriteFontCollection *collection = NULL;
    IDWriteFontFamily *family = NULL;
    IDWriteLocalizedStrings *names = NULL;
    bool ok = false;
    if (FAILED(IDWriteFactory_QueryInterface(dwrite, &PD_IID_IDWriteFactory5, (void **)&factory)))
        goto done;
    if (FAILED(IDWriteFactory_CreateFontFileReference(dwrite, file, NULL, &reference)))
        goto done;
    if (FAILED(IDWriteFactory5_CreateFontSetBuilder(factory, &builder)))
        goto done;
    if (FAILED(IDWriteFontSetBuilder1_AddFontFile(builder, reference)))
        goto done;
    if (FAILED(IDWriteFontSetBuilder1_CreateFontSet(builder, &set)))
        goto done;
    if (FAILED(IDWriteFactory5_CreateFontCollectionFromFontSet(factory, set, &collection1)))
        goto done;
    if (FAILED(IDWriteFontCollection1_QueryInterface(collection1, &PD_IID_IDWriteFontCollection, (void **)&collection)))
        goto done;
    if (IDWriteFontCollection_GetFontFamilyCount(collection) == 0)
        goto done;
    if (FAILED(IDWriteFontCollection_GetFontFamily(collection, 0, &family)) ||
        FAILED(IDWriteFontFamily_GetFamilyNames(family, &names)))
        goto done;
    UINT32 length = 0;
    if (FAILED(IDWriteLocalizedStrings_GetStringLength(names, 0, &length)))
        goto done;
    WCHAR *name = calloc(length + 1, sizeof(WCHAR));
    if (FAILED(IDWriteLocalizedStrings_GetString(names, 0, name, length + 1))) {
        free(name);
        goto done;
    }
    out->family = from_wide(name, length);
    free(name);
    if (!out->family[0]) {
        free(out->family);
        out->family = NULL;
        goto done;
    }
    out->wfamily = wide(out->family);
    out->collection = collection;
    collection = NULL;
    AddFontResourceExW(file, FR_PRIVATE, NULL);
    ok = true;
done:
    RELEASE(names);
    RELEASE(family);
    RELEASE(collection);
    RELEASE(collection1);
    RELEASE(set);
    RELEASE(builder);
    RELEASE(reference);
    RELEASE(factory);
    return ok;
}

const w32_asset_font *fonts_asset(IDWriteFactory *dwrite, const char *family)
{
    /* The first family of the list, trimmed and unquoted. */
    const char *comma = strchr(family, ',');
    size_t len = comma ? (size_t)(comma - family) : strlen(family);
    const char *a = family, *b = family + len;
    while (a < b && (*a == ' ' || (*a >= 9 && *a <= 13)))
        a++;
    while (b > a && (b[-1] == ' ' || (b[-1] >= 9 && b[-1] <= 13)))
        b--;
    while (a < b && (*a == '"' || *a == '\''))
        a++;
    while (b > a && (b[-1] == '"' || b[-1] == '\''))
        b--;
    if ((size_t)(b - a) < 8 || strncmp(a, "asset://", 8) != 0)
        return NULL;
    char *source = malloc((size_t)(b - a) + 1);
    memcpy(source, a, (size_t)(b - a));
    source[b - a] = 0;
    for (size_t i = 0; i < registry.fonts.len; i++) {
        if (!strcmp(registry.fonts.data[i].source, source)) {
            free(source);
            return registry.fonts.data[i].loaded ? &registry.fonts.data[i].font : NULL;
        }
    }
    if (registry.fonts.len >= MAX_FONTS) {
        free(source);
        return NULL;
    }
    if (!registry.fonts.cap) {
        /* Entries never move: callers keep pointers to them. */
        registry.fonts.data = calloc(MAX_FONTS, sizeof *registry.fonts.data);
        registry.fonts.cap = MAX_FONTS;
    }
    registry_entry entry = {source, false, {0}};
    WCHAR *path = asset_path_w(registry.root, source);
    if (path) {
        WIN32_FILE_ATTRIBUTE_DATA data;
        uint64_t size = UINT64_MAX;
        if (GetFileAttributesExW(path, GetFileExInfoStandard, &data))
            size = ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
        if (size <= MAX_FILE_BYTES && registry.bytes + size <= MAX_TOTAL_BYTES && load(dwrite, path, &entry.font)) {
            entry.loaded = true;
            registry.bytes += size;
        }
        free(path);
    }
    VEC_PUSH(registry.fonts, entry);
    registry_entry *stored = &registry.fonts.data[registry.fonts.len - 1];
    return stored->loaded ? &stored->font : NULL;
}
