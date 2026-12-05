/* Window captures written as PNG with the cheapest settings libpng has.
   gdk_texture_save_to_png filters every row adaptively and deflates at
   zlib's default level: most of the time a capture takes. The pixels are
   the same; only the file is larger. */
#include "gtk_backend.h"

#include <dlfcn.h>
#include <png.h>
#include <stdio.h>

/* GdkMemoryFormat values of the 8-bit premultiplied 4-channel formats, the
   only ones GTK saves as 8-bit RGBA from a download like this one. */
enum { FORMAT_LAST_PREMULTIPLIED_U8 = 2 };

typedef int (*GetFormat)(GdkTexture *);

/* gdk_texture_get_format (GTK 4.10), NULL on older GTK: 4.6 renders
   captures in an 8-bit premultiplied format only. */
static GetFormat get_format(void)
{
    static gsize once;
    static GetFormat address;
    if (g_once_init_enter(&once)) {
        *(void **)(&address) = dlsym(RTLD_DEFAULT, "gdk_texture_get_format");
        g_once_init_leave(&once, 1);
    }
    return address;
}

/* A premultiplied channel made straight the way GTK does before it saves a
   PNG (through floats, rounded half up), so translucent pixels come out as
   GTK writes them on 4.6 and 4.18. */
static guchar straight(guint32 channel, guint32 alpha)
{
    float value = ((float)channel / 255.0f) / ((float)alpha / 255.0f) * 255.0f + 0.5f;
    return value >= 255.0f ? 255 : (guchar)value;
}

/* The pixels of `texture` as rows of straight RGBA. */
static guchar *rgba(GdkTexture *texture, int width, int height)
{
    size_t stride = (size_t)width * 4;
    guchar *data = g_try_malloc(stride * (size_t)height);
    if (!data)
        return NULL;
    /* Cairo ARGB32: one native-endian 32-bit word per pixel, premultiplied. */
    gdk_texture_download(texture, data, stride);
    guint32 *pixel = (guint32 *)data;
    for (size_t i = 0, n = (size_t)width * (size_t)height; i < n; i++) {
        guint32 value = pixel[i], alpha = value >> 24;
        guint32 red = (value >> 16) & 0xff, green = (value >> 8) & 0xff, blue = value & 0xff;
        guchar *out = (guchar *)&pixel[i];
        if (alpha == 0xff) {
            out[0] = (guchar)red;
            out[1] = (guchar)green;
            out[2] = (guchar)blue;
        } else if (alpha == 0) {
            out[0] = out[1] = out[2] = 0;
        } else {
            out[0] = straight(red, alpha);
            out[1] = straight(green, alpha);
            out[2] = straight(blue, alpha);
        }
        out[3] = (guchar)alpha;
    }
    return data;
}

static bool write_png(FILE *file, guchar *data, int width, int height)
{
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png)
        return false;
    png_infop info = png_create_info_struct(png);
    png_bytep *rows = info ? g_try_new(png_bytep, (gsize)height) : NULL;
    if (!rows) {
        png_destroy_write_struct(&png, info ? &info : NULL);
        return false;
    }
    for (int y = 0; y < height; y++)
        rows[y] = data + (size_t)y * (size_t)width * 4;
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info);
        g_free(rows);
        return false;
    }
    png_init_io(png, file);
    png_set_IHDR(png, info, (png_uint_32)width, (png_uint_32)height, 8, PNG_COLOR_TYPE_RGB_ALPHA,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_set_filter(png, PNG_FILTER_TYPE_BASE, PNG_FILTER_SUB);
    png_set_compression_level(png, 1);
    png_write_info(png, info);
    png_write_image(png, rows);
    png_write_end(png, NULL);
    png_destroy_write_struct(&png, &info);
    g_free(rows);
    return true;
}

/* False when the texture is not one this writer handles the way GTK does,
   or the file could not be written: the caller saves it with GTK. */
bool pgtk_save_capture_png(GdkTexture *texture, const char *path)
{
    GetFormat format = get_format();
    if (format && format(texture) > FORMAT_LAST_PREMULTIPLIED_U8)
        return false;
    int width = gdk_texture_get_width(texture), height = gdk_texture_get_height(texture);
    if (width <= 0 || height <= 0)
        return false;
    guchar *data = rgba(texture, width, height);
    if (!data)
        return false;
    FILE *file = fopen(path, "wb");
    bool written = file && write_png(file, data, width, height);
    if (file && fclose(file) != 0)
        written = false;
    g_free(data);
    return written;
}
