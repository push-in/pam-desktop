/* images.rs: decodes images off the UI thread with the Windows Imaging
 * Component (two workers), uploads them as Direct2D bitmaps and reports
 * ImageLoaded / ImageFailed. Device loss re-decodes silently. */
#include "w32.h"

#define MAX_SIDE 16384u
#define MAX_BYTES (512ull * 1024 * 1024)
#define WORKERS 2

struct w32_decoded {
    pam_desktop_image_key key;
    uint64_t serial;
    bool announce;
    bool ok;
    w32_pixels pixels;
    char *error;
};

typedef struct job {
    pam_desktop_image_key key;
    uint64_t serial;
    bool announce;
    w32_image_source source;
    bool has_max;
    uint32_t max_dimension;
    w32_mailbox *mailbox;
} job;

typedef struct entry {
    ID2D1Bitmap1 *bitmap;
    w32_image_source source;
    bool has_max;
    uint32_t max_dimension;
    uint64_t serial;
} entry;

struct w32_images {
    w32_map entries; /* key → entry* */
    uint64_t next_serial;
    w32_mailbox *mailbox;
    /* The job channel. */
    bool started;
    CRITICAL_SECTION lock;
    CONDITION_VARIABLE ready;
    VEC(job) queue;
    size_t head;
    bool closed;
    HANDLE workers[WORKERS];
    size_t worker_count;
};

/* ---- shared bytes -------------------------------------------------------- */

w32_shared_bytes *shared_bytes_retain(w32_shared_bytes *shared)
{
    if (shared)
        InterlockedIncrement(&shared->refs);
    return shared;
}

void shared_bytes_release(w32_shared_bytes *shared)
{
    if (shared && InterlockedDecrement(&shared->refs) == 0) {
        if (shared->bytes.release)
            shared->bytes.release(shared->bytes.owner);
        free(shared);
    }
}

void image_source_copy(w32_image_source *dst, const w32_image_source *src)
{
    dst->kind = src->kind;
    dst->bytes = shared_bytes_retain(src->bytes);
    dst->path = src->path ? _strdup(src->path) : NULL;
}

void image_source_clear(w32_image_source *source)
{
    shared_bytes_release(source->bytes);
    source->bytes = NULL;
    free(source->path);
    source->path = NULL;
}

void pixels_free(w32_pixels *pixels)
{
    free(pixels->data);
    pixels->data = NULL;
    pixels->len = 0;
}

/* ---- decode ----------------------------------------------------------------- */

static char *failed_message(const char *prefix, HRESULT hr)
{
    char *message = hresult_message(hr);
    w32_str s = {0};
    str_printf(&s, "%s (%s)", prefix, message);
    free(message);
    return s.data;
}

bool images_decode(IWICImagingFactory *factory, const w32_image_source *source, bool has_max, uint32_t max_dimension,
                   w32_pixels *out, char **error)
{
    if (svg_is_svg(source)) {
        const uint8_t *data;
        size_t len;
        uint8_t *owned;
        if (!svg_read(source, &data, &len, &owned, error))
            return false;
        bool ok = svg_rasterize(factory, data, len, has_max, max_dimension, out, error);
        free(owned);
        return ok;
    }
    const char *prefix = "Image could not be decoded";
    IWICBitmapDecoder *decoder = NULL;
    IWICStream *stream = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapSource *pixels = NULL;
    IWICBitmapScaler *scaler = NULL;
    IWICFormatConverter *converter = NULL;
    bool ok = false;
    HRESULT hr;
    if (source->kind == PAM_DESKTOP_IMAGE_SOURCE_FILE) {
        WCHAR *path = wide(source->path ? source->path : "");
        hr = IWICImagingFactory_CreateDecoderFromFilename(factory, path, NULL, GENERIC_READ,
                                                          WICDecodeMetadataCacheOnDemand, &decoder);
        free(path);
        if (FAILED(hr)) {
            *error = failed_message("Image file could not be read", hr);
            return false;
        }
    } else {
        if (FAILED(hr = IWICImagingFactory_CreateStream(factory, &stream)))
            goto failed;
        const pam_desktop_bytes *bytes = &source->bytes->bytes;
        if (FAILED(hr = IWICStream_InitializeFromMemory(stream, (BYTE *)bytes->data, (DWORD)bytes->len)))
            goto failed;
        if (FAILED(hr = IWICImagingFactory_CreateDecoderFromStream(factory, (IStream *)stream, NULL,
                                                                   WICDecodeMetadataCacheOnDemand, &decoder)))
            goto failed;
    }
    if (FAILED(hr = IWICBitmapDecoder_GetFrame(decoder, 0, &frame)))
        goto failed;
    UINT width = 0, height = 0;
    if (FAILED(hr = IWICBitmapFrameDecode_GetSize(frame, &width, &height)))
        goto failed;
    if (width == 0 || height == 0) {
        *error = _strdup("Image is empty");
        goto done;
    }
    uint32_t longest = width > height ? width : height;
    uint32_t limit = has_max && max_dimension > 0 ? max_dimension : MAX_SIDE;
    if (limit > MAX_SIDE)
        limit = MAX_SIDE;
    if (FAILED(hr = IWICBitmapFrameDecode_QueryInterface(frame, &PD_IID_IWICBitmapSource, (void **)&pixels)))
        goto failed;
    if (longest > limit) {
        double ratio = (double)limit / (double)longest;
        width = sat_u32_d(round((double)width * ratio));
        height = sat_u32_d(round((double)height * ratio));
        width = width ? width : 1;
        height = height ? height : 1;
        if (FAILED(hr = IWICImagingFactory_CreateBitmapScaler(factory, &scaler)))
            goto failed;
        if (FAILED(hr = IWICBitmapScaler_Initialize(scaler, pixels, width, height, WICBitmapInterpolationModeFant)))
            goto failed;
        RELEASE(pixels);
        if (FAILED(hr = IWICBitmapScaler_QueryInterface(scaler, &PD_IID_IWICBitmapSource, (void **)&pixels)))
            goto failed;
    }
    if (width > UINT32_MAX / 4) {
        *error = _strdup("Image is too large");
        goto done;
    }
    uint32_t stride = width * 4;
    uint64_t size = (uint64_t)stride * height;
    if (size > MAX_BYTES) {
        *error = _strdup("Image is too large");
        goto done;
    }
    if (FAILED(hr = IWICImagingFactory_CreateFormatConverter(factory, &converter)))
        goto failed;
    if (FAILED(hr = IWICFormatConverter_Initialize(converter, pixels, &PD_GUID_WICPixelFormat32bppPBGRA,
                                                   WICBitmapDitherTypeNone, NULL, 0.0,
                                                   WICBitmapPaletteTypeMedianCut)))
        goto failed;
    uint8_t *data = calloc((size_t)size ? (size_t)size : 1, 1);
    if (FAILED(hr = IWICFormatConverter_CopyPixels(converter, NULL, stride, (UINT)size, data))) {
        free(data);
        goto failed;
    }
    out->width = width;
    out->height = height;
    out->stride = stride;
    out->data = data;
    out->len = (size_t)size;
    ok = true;
    goto done;
failed:
    *error = failed_message(prefix, hr);
done:
    RELEASE(converter);
    RELEASE(scaler);
    RELEASE(pixels);
    RELEASE(frame);
    RELEASE(decoder);
    RELEASE(stream);
    return ok;
}

/* ---- workers ------------------------------------------------------------------- */

static DWORD WINAPI worker(void *data)
{
    w32_images *images = data;
    bool initialized = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
    IWICImagingFactory *factory = NULL;
    if (FAILED(CoCreateInstance(&PD_CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &PD_IID_IWICImagingFactory,
                                (void **)&factory)))
        factory = NULL;
    for (;;) {
        EnterCriticalSection(&images->lock);
        while (images->head == images->queue.len && !images->closed)
            SleepConditionVariableCS(&images->ready, &images->lock, INFINITE);
        if (images->head == images->queue.len) {
            LeaveCriticalSection(&images->lock);
            break;
        }
        job current = images->queue.data[images->head++];
        if (images->head == images->queue.len) {
            images->head = 0;
            images->queue.len = 0;
        }
        LeaveCriticalSection(&images->lock);
        w32_decoded *decoded = calloc(1, sizeof *decoded);
        decoded->key = current.key;
        decoded->serial = current.serial;
        decoded->announce = current.announce;
        if (factory)
            decoded->ok = images_decode(factory, &current.source, current.has_max, current.max_dimension,
                                        &decoded->pixels, &decoded->error);
        else
            decoded->error = _strdup("The Windows Imaging Component is not available");
        image_source_clear(&current.source);
        w32_mail mail;
        memset(&mail, 0, sizeof mail);
        mail.kind = MAIL_IMAGE;
        mail.image = decoded;
        mailbox_post(current.mailbox, mail);
    }
    RELEASE(factory);
    if (initialized)
        CoUninitialize();
    return 0;
}

static bool sender(w32_images *images)
{
    if (!images->started) {
        InitializeCriticalSection(&images->lock);
        InitializeConditionVariable(&images->ready);
        images->started = true;
        for (size_t index = 0; index < WORKERS; index++) {
            HANDLE thread = CreateThread(NULL, 0, worker, images, 0, NULL);
            if (thread)
                images->workers[images->worker_count++] = thread;
        }
    }
    return images->worker_count > 0;
}

static bool send_job(w32_images *images, job j)
{
    if (!sender(images))
        return false;
    EnterCriticalSection(&images->lock);
    VEC_PUSH(images->queue, j);
    WakeConditionVariable(&images->ready);
    LeaveCriticalSection(&images->lock);
    return true;
}

w32_images *images_new(void) { return calloc(1, sizeof(w32_images)); }

static void entry_free(entry *e)
{
    RELEASE(e->bitmap);
    image_source_clear(&e->source);
    free(e);
}

void images_free(w32_images *images)
{
    if (!images)
        return;
    if (images->started) {
        /* Dropping the sender: workers finish the jobs already queued
         * (their mail is freed by the app's mailbox drain) and exit. */
        EnterCriticalSection(&images->lock);
        images->closed = true;
        WakeAllConditionVariable(&images->ready);
        LeaveCriticalSection(&images->lock);
        WaitForMultipleObjects((DWORD)images->worker_count, images->workers, TRUE, INFINITE);
        for (size_t i = 0; i < images->worker_count; i++)
            CloseHandle(images->workers[i]);
        VEC_FREE(images->queue);
        DeleteCriticalSection(&images->lock);
    }
    uint64_t key;
    void *value;
    for (size_t at = 0; map_next(&images->entries, &at, &key, &value);)
        entry_free(value);
    map_free(&images->entries);
    free(images);
}

bool images_load(w32_app *app, w32_images *images, pam_desktop_image_key key, const pam_desktop_image_source *source,
                 bool has_max, uint32_t max_dimension)
{
    images->next_serial++;
    uint64_t serial = images->next_serial;
    images->mailbox = &app->mailbox;
    entry *e = calloc(1, sizeof *e);
    e->source.kind = source->kind;
    if (source->kind == PAM_DESKTOP_IMAGE_SOURCE_BYTES) {
        e->source.bytes = calloc(1, sizeof(w32_shared_bytes));
        e->source.bytes->refs = 1;
        e->source.bytes->bytes = source->bytes;
    } else {
        e->source.path = malloc(source->path.len + 1);
        memcpy(e->source.path, source->path.ptr, source->path.len);
        e->source.path[source->path.len] = 0;
    }
    e->has_max = has_max;
    e->max_dimension = max_dimension;
    e->serial = serial;
    entry *previous = map_remove(&images->entries, key);
    if (previous)
        entry_free(previous);
    map_put(&images->entries, key, e);
    job j = {key, serial, true, {0}, has_max, max_dimension, &app->mailbox};
    image_source_copy(&j.source, &e->source);
    bool sent = send_job(images, j);
    if (!sent) {
        image_source_clear(&j.source);
        entry_free(map_remove(&images->entries, key));
    }
    return sent;
}

void images_release(w32_images *images, pam_desktop_image_key key)
{
    entry *e = map_remove(&images->entries, key);
    if (e)
        entry_free(e);
}

ID2D1Bitmap1 *images_bitmap(const w32_images *images, pam_desktop_image_key key)
{
    entry *e = map_get(&images->entries, key);
    return e ? e->bitmap : NULL;
}

void images_device_lost(w32_app *app, w32_images *images)
{
    if (!images->mailbox)
        return;
    VEC(job) jobs = {0};
    uint64_t key;
    void *value;
    for (size_t at = 0; map_next(&images->entries, &at, &key, &value);) {
        entry *e = value;
        if (e->bitmap) {
            RELEASE(e->bitmap);
            job j = {key, e->serial, false, {0}, e->has_max, e->max_dimension, images->mailbox};
            image_source_copy(&j.source, &e->source);
            VEC_PUSH(jobs, j);
        }
    }
    bool ready = sender(images);
    for (size_t i = 0; i < jobs.len; i++)
        if (!ready || !send_job(images, jobs.data[i]))
            image_source_clear(&jobs.data[i].source);
    VEC_FREE(jobs);
}

void images_decoded(w32_app *app, w32_decoded *decoded)
{
    if (!app || !app_borrow(app)) {
        pixels_free(&decoded->pixels);
        free(decoded->error);
        free(decoded);
        return;
    }
    bool has_event = false;
    pam_desktop_backend_event event;
    memset(&event, 0, sizeof event);
    char *message = NULL;
    entry *e = map_get(&app->images->entries, decoded->key);
    if (e && e->serial == decoded->serial) {
        ID2D1Bitmap1 *bitmap = NULL;
        if (decoded->ok) {
            graphics_ensure_device(&app->graphics);
            if (!app->graphics.device) {
                message = _strdup("No graphics device is available");
            } else {
                HRESULT hr = device_create_pixel_bitmap(app->graphics.device, decoded->pixels.width,
                                                        decoded->pixels.height, decoded->pixels.stride,
                                                        decoded->pixels.data, decoded->pixels.len, &bitmap);
                if (FAILED(hr)) {
                    bitmap = NULL;
                    message = failed_message("Image could not be uploaded", hr);
                }
            }
        } else {
            message = decoded->error;
            decoded->error = NULL;
        }
        if (bitmap) {
            RELEASE(e->bitmap);
            e->bitmap = bitmap;
            for (size_t i = 0; i < app->scene.windows.len; i++)
                scene_damage_all(&app->scene, app->scene.windows.data[i]->id);
            if (decoded->announce) {
                has_event = true;
                event.kind = PAM_DESKTOP_EVENT_IMAGE_LOADED;
                event.u.image_loaded.key = decoded->key;
                event.u.image_loaded.size = sz((float)decoded->pixels.width, (float)decoded->pixels.height);
            }
        } else {
            if (decoded->announce) {
                entry_free(map_remove(&app->images->entries, decoded->key));
                has_event = true;
                event.kind = PAM_DESKTOP_EVENT_IMAGE_FAILED;
                event.u.image_failed.key = decoded->key;
                event.u.image_failed.message = str_from(message ? message : "");
            }
        }
    }
    app_release(app);
    if (has_event)
        app_emit(app, &event);
    free(message);
    pixels_free(&decoded->pixels);
    free(decoded->error);
    free(decoded);
}
