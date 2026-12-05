/* svg.rs: SVG images through Direct2D's SVG renderer (Windows 10 1703+),
 * drawn at the size they are shown, into premultiplied BGRA pixels. */
#include "w32.h"
/* shlwapi.h clashes with the lean windows.h of w32.h. */
DECLSPEC_IMPORT IStream *WINAPI SHCreateMemStream(const BYTE *init, UINT size);

#define VECTOR_LIMIT 4096u
#define MAX_SOURCE_BYTES (16ull << 20)
#define DEFAULT_WIDTH 300.0f
#define DEFAULT_HEIGHT 150.0f

/* `char::is_whitespace` (Unicode White_Space). */
static bool unicode_ws(uint32_t c)
{
    return (c >= 9 && c <= 13) || c == ' ' || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
           c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

/* Decodes the UTF-8 character at `s` (valid input); its length in `*n`. */
static uint32_t decode_at(const uint8_t *s, size_t len, size_t *n)
{
    uint8_t b = s[0];
    if (b < 0x80 || len < 2) {
        *n = 1;
        return b;
    }
    if ((b & 0xE0) == 0xC0) {
        *n = 2;
        return ((uint32_t)(b & 0x1F) << 6) | (s[1] & 0x3F);
    }
    if ((b & 0xF0) == 0xE0 && len >= 3) {
        *n = 3;
        return ((uint32_t)(b & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (s[2] & 0x3F);
    }
    if (len >= 4) {
        *n = 4;
        return ((uint32_t)(b & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) | ((uint32_t)(s[2] & 0x3F) << 6) |
               (s[3] & 0x3F);
    }
    *n = 1;
    return b;
}

/* The longest valid UTF-8 prefix of `s` (`from_utf8(..).valid_up_to()`). */
static size_t valid_utf8(const uint8_t *s, size_t len)
{
    size_t i = 0;
    while (i < len) {
        uint8_t b = s[i];
        size_t n;
        uint32_t min;
        if (b < 0x80) {
            i++;
            continue;
        } else if ((b & 0xE0) == 0xC0) {
            n = 2;
            min = 0x80;
        } else if ((b & 0xF0) == 0xE0) {
            n = 3;
            min = 0x800;
        } else if ((b & 0xF8) == 0xF0) {
            n = 4;
            min = 0x10000;
        } else {
            return i;
        }
        if (i + n > len)
            return i;
        for (size_t k = 1; k < n; k++)
            if ((s[i + k] & 0xC0) != 0x80)
                return i;
        size_t used;
        uint32_t c = decode_at(s + i, n, &used);
        if (c < min || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF))
            return i;
        i += n;
    }
    return len;
}

static const uint8_t *trim_start(const uint8_t *s, const uint8_t *end)
{
    while (s < end) {
        size_t n;
        uint32_t c = decode_at(s, (size_t)(end - s), &n);
        if (!unicode_ws(c))
            break;
        s += n;
    }
    return s;
}

static const uint8_t *find(const uint8_t *s, const uint8_t *end, const char *needle)
{
    size_t n = strlen(needle);
    for (const uint8_t *at = s; at + n <= end; at++)
        if (!memcmp(at, needle, n))
            return at;
    return NULL;
}

static bool starts(const uint8_t *s, const uint8_t *end, const char *prefix)
{
    size_t n = strlen(prefix);
    return (size_t)(end - s) >= n && !memcmp(s, prefix, n);
}

static bool sniff(const uint8_t *bytes, size_t len)
{
    size_t head = len < 4096 ? len : 4096;
    const uint8_t *rest = bytes, *end = bytes + valid_utf8(bytes, head);
    while (starts(rest, end, "\xEF\xBB\xBF"))
        rest += 3;
    rest = trim_start(rest, end);
    for (;;) {
        if (starts(rest, end, "<?")) {
            const uint8_t *close = find(rest + 2, end, "?>");
            if (!close)
                return false;
            rest = trim_start(close + 2, end);
        } else if (starts(rest, end, "<!--")) {
            const uint8_t *close = find(rest + 4, end, "-->");
            if (!close)
                return false;
            rest = trim_start(close + 3, end);
        } else if (starts(rest, end, "<!")) {
            const uint8_t *close = find(rest + 2, end, ">");
            if (!close)
                return false;
            rest = trim_start(close + 1, end);
        } else {
            if (!starts(rest, end, "<svg") || rest + 4 >= end)
                return false;
            size_t n;
            uint32_t c = decode_at(rest + 4, (size_t)(end - rest - 4), &n);
            return unicode_ws(c) || c == '>' || c == '/';
        }
    }
}

bool svg_is_svg(const w32_image_source *source)
{
    if (source->kind == PAM_DESKTOP_IMAGE_SOURCE_FILE) {
        /* Path::extension of the file name. */
        const char *path = source->path ? source->path : "";
        const char *name = path;
        for (const char *at = path; *at; at++)
            if (*at == '/' || *at == '\\')
                name = at + 1;
        const char *dot = strrchr(name, '.');
        if (!dot || dot == name)
            return false;
        return !_stricmp(dot + 1, "svg");
    }
    return source->bytes && sniff(source->bytes->bytes.data, source->bytes->bytes.len);
}

/* `attribute(tag, name)`: the quoted value, or NULL; its length in `*len`. */
static const uint8_t *attribute(const uint8_t *tag, const uint8_t *end, const char *name, size_t *len)
{
    const uint8_t *search = tag;
    size_t name_len = strlen(name);
    const uint8_t *found;
    while ((found = find(search, end, name))) {
        bool before_ws = false;
        if (found > search) {
            /* The last character of search[..found]. */
            const uint8_t *at = found - 1;
            while (at > search && (*at & 0xC0) == 0x80)
                at--;
            size_t n;
            before_ws = unicode_ws(decode_at(at, (size_t)(found - at), &n));
        }
        const uint8_t *after = trim_start(found + name_len, end);
        search = found + name_len;
        if (!before_ws)
            continue;
        if (after >= end || *after != '=')
            continue;
        const uint8_t *value = trim_start(after + 1, end);
        if (value >= end)
            return NULL;
        uint8_t quote = *value;
        if (quote != '"' && quote != '\'')
            continue;
        const uint8_t *close = memchr(value + 1, quote, (size_t)(end - value - 1));
        if (!close)
            return NULL;
        *len = (size_t)(close - value - 1);
        return value + 1;
    }
    return NULL;
}

/* `str::parse::<f32>()`: decimal only (no hex, no spaces). */
static bool parse_f32(const char *text, size_t len, float *out)
{
    if (!len || len > 63)
        return false;
    char buffer[64];
    memcpy(buffer, text, len);
    buffer[len] = 0;
    const char *s = buffer;
    if (*s == '+' || *s == '-')
        s++;
    if (!_stricmp(s, "inf") || !_stricmp(s, "infinity") || !_stricmp(s, "nan")) {
        *out = strtof(buffer, NULL);
        return true;
    }
    bool digits = false;
    while (*s >= '0' && *s <= '9') {
        s++;
        digits = true;
    }
    if (*s == '.') {
        s++;
        while (*s >= '0' && *s <= '9') {
            s++;
            digits = true;
        }
    }
    if (!digits)
        return false;
    if (*s == 'e' || *s == 'E') {
        s++;
        if (*s == '+' || *s == '-')
            s++;
        if (!(*s >= '0' && *s <= '9'))
            return false;
        while (*s >= '0' && *s <= '9')
            s++;
    }
    if (*s)
        return false;
    *out = strtof(buffer, NULL);
    return true;
}

static bool length_of(const uint8_t *value, size_t len, float *out)
{
    const uint8_t *s = trim_start(value, value + len), *e = value + len;
    while (e > s && unicode_ws(e[-1]))
        e--;
    if (e - s >= 2 && e[-2] == 'p' && e[-1] == 'x')
        e -= 2;
    while (e > s && unicode_ws(e[-1]))
        e--;
    float number;
    if (!parse_f32((const char *)s, (size_t)(e - s), &number) || !isfinite(number) || !(number > 0.0f))
        return false;
    *out = number;
    return true;
}

void svg_natural_size(const uint8_t *bytes, size_t len, float *width_out, float *height_out)
{
    size_t head = len < 64 * 1024 ? len : 64 * 1024;
    const uint8_t *end = bytes + head;
    *width_out = DEFAULT_WIDTH;
    *height_out = DEFAULT_HEIGHT;
    const uint8_t *start = find(bytes, end, "<svg");
    if (!start)
        return;
    const uint8_t *tag = start + 4;
    const uint8_t *close = memchr(tag, '>', (size_t)(end - tag));
    const uint8_t *tag_end = close ? close : end;
    size_t n;
    const uint8_t *value;
    float width = 0, height = 0, box_w = 0, box_h = 0;
    bool has_width = (value = attribute(tag, tag_end, "width", &n)) && length_of(value, n, &width);
    bool has_height = (value = attribute(tag, tag_end, "height", &n)) && length_of(value, n, &height);
    bool has_box = false;
    if ((value = attribute(tag, tag_end, "viewBox", &n))) {
        float numbers[5];
        size_t count = 0;
        const uint8_t *at = value, *stop = value + n;
        while (at < stop) {
            const uint8_t *part = at;
            while (at < stop && !unicode_ws(*at) && *at != ',')
                at++;
            float number;
            if (at > part && parse_f32((const char *)part, (size_t)(at - part), &number) && count < 5)
                numbers[count++] = number;
            if (at < stop)
                at++;
        }
        if (count == 4 && numbers[2] > 0.0f && numbers[3] > 0.0f) {
            has_box = true;
            box_w = numbers[2];
            box_h = numbers[3];
        }
    }
    if (has_width && has_height) {
        *width_out = width;
        *height_out = height;
    } else if (has_width && has_box) {
        *width_out = width;
        *height_out = width * box_h / box_w;
    } else if (has_height && has_box) {
        *width_out = height * box_w / box_h;
        *height_out = height;
    } else if (has_box) {
        *width_out = box_w;
        *height_out = box_h;
    } else if (has_width) {
        *width_out = width;
    } else if (has_height) {
        *height_out = height;
    }
}

uint32_t svg_raster_side(float longest, bool has_limit, uint32_t limit)
{
    uint32_t wanted = has_limit && limit > 0 ? limit : sat_u32(ceilf(longest * 2.0f));
    return wanted < 1 ? 1 : wanted > VECTOR_LIMIT ? VECTOR_LIMIT : wanted;
}

static char *io_error(const char *prefix)
{
    char *message = hresult_message(HRESULT_FROM_WIN32(GetLastError()));
    w32_str s = {0};
    str_printf(&s, "%s (%s)", prefix, message);
    free(message);
    return s.data;
}

bool svg_read(const w32_image_source *source, const uint8_t **data, size_t *len, uint8_t **owned, char **error)
{
    *owned = NULL;
    if (source->kind == PAM_DESKTOP_IMAGE_SOURCE_BYTES) {
        *data = source->bytes ? source->bytes->bytes.data : NULL;
        *len = source->bytes ? source->bytes->bytes.len : 0;
        return true;
    }
    WCHAR *path = wide(source->path ? source->path : "");
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    free(path);
    if (file == INVALID_HANDLE_VALUE) {
        *error = io_error("Image file could not be read");
        return false;
    }
    LARGE_INTEGER size;
    if (!GetFileSizeEx(file, &size)) {
        *error = io_error("Image file could not be read");
        CloseHandle(file);
        return false;
    }
    if ((uint64_t)size.QuadPart > MAX_SOURCE_BYTES) {
        CloseHandle(file);
        *error = _strdup("Image is too large");
        return false;
    }
    uint8_t *buffer = malloc((size_t)size.QuadPart + 1);
    DWORD read = 0, total = 0;
    while (total < (DWORD)size.QuadPart &&
           ReadFile(file, buffer + total, (DWORD)size.QuadPart - total, &read, NULL) && read)
        total += read;
    CloseHandle(file);
    if (total != (DWORD)size.QuadPart) {
        free(buffer);
        *error = io_error("Image file could not be read");
        return false;
    }
    *data = buffer;
    *len = total;
    *owned = buffer;
    return true;
}

static char *drawn_error(HRESULT hr)
{
    char *message = hresult_message(hr);
    w32_str s = {0};
    str_printf(&s, "SVG could not be drawn (0x%08lx %s)", (unsigned long)hr, message);
    free(message);
    return s.data;
}

bool svg_rasterize(IWICImagingFactory *wic, const uint8_t *bytes, size_t len, bool has_max, uint32_t max,
                   w32_pixels *out, char **error)
{
    float natural_width, natural_height;
    svg_natural_size(bytes, len, &natural_width, &natural_height);
    float longest = maxf(natural_width, natural_height);
    uint32_t side = svg_raster_side(longest, has_max, max);
    float ratio = (float)side / longest;
    uint32_t width = sat_u32(roundf(natural_width * ratio)), height = sat_u32(roundf(natural_height * ratio));
    width = width < 1 ? 1 : width > VECTOR_LIMIT ? VECTOR_LIMIT : width;
    height = height < 1 ? 1 : height > VECTOR_LIMIT ? VECTOR_LIMIT : height;

    ID2D1Factory *factory = NULL;
    IWICBitmap *bitmap = NULL;
    ID2D1RenderTarget *target = NULL;
    void *context = NULL; /* ID2D1DeviceContext5 */
    IStream *stream = NULL;
    void *document = NULL;
    bool ok = false;
    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &PD_IID_ID2D1Factory, NULL, (void **)&factory);
    if (FAILED(hr))
        goto failed;
    hr = IWICImagingFactory_CreateBitmap(wic, width, height, &PD_GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad,
                                         &bitmap);
    if (FAILED(hr))
        goto failed;
    D2D1_RENDER_TARGET_PROPERTIES properties = {D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                                                {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED},
                                                96.0f,
                                                96.0f,
                                                D2D1_RENDER_TARGET_USAGE_NONE,
                                                D2D1_FEATURE_LEVEL_DEFAULT};
    hr = D2(ID2D1Factory, factory, CreateWicBitmapRenderTarget, bitmap, &properties, (void **)&target);
    if (FAILED(hr))
        goto failed;
    if (FAILED(D2(ID2D1RenderTarget, target, QueryInterface, &PD_IID_ID2D1DeviceContext5, (void **)&context))) {
        *error = _strdup("SVG images need Windows 10 version 1703 or later (Direct2D SVG)");
        goto done;
    }
    stream = SHCreateMemStream(bytes, (UINT)len);
    if (!stream) {
        *error = _strdup("SVG could not be read");
        goto done;
    }
    D2D_SIZE_F viewport = {natural_width, natural_height};
    hr = D2(ID2D1DeviceContext5, context, CreateSvgDocument, stream, viewport, &document);
    if (FAILED(hr))
        goto failed;
    D2(ID2D1DeviceContext5, context, BeginDraw);
    D2D1_COLOR_F clear = {0, 0, 0, 0};
    D2(ID2D1DeviceContext5, context, Clear, &clear);
    D2D1_MATRIX_3X2_F scale = m3x2_scale((float)width / natural_width, (float)height / natural_height);
    D2(ID2D1DeviceContext5, context, SetTransform, &scale);
    D2(ID2D1DeviceContext5, context, DrawSvgDocument, document);
    hr = D2(ID2D1DeviceContext5, context, EndDraw, NULL, NULL);
    if (FAILED(hr))
        goto failed;
    uint32_t stride = width * 4;
    size_t size = (size_t)stride * height;
    uint8_t *data = calloc(size, 1);
    hr = IWICBitmap_CopyPixels(bitmap, NULL, stride, (UINT)size, data);
    if (FAILED(hr)) {
        free(data);
        goto failed;
    }
    out->width = width;
    out->height = height;
    out->stride = stride;
    out->data = data;
    out->len = size;
    ok = true;
    goto done;
failed:
    *error = drawn_error(hr);
done:
    if (document)
        ((IUnknown *)document)->lpVtbl->Release((IUnknown *)document);
    RELEASE(stream);
    RELEASE(context);
    RELEASE(target);
    RELEASE(bitmap);
    RELEASE(factory);
    return ok;
}
