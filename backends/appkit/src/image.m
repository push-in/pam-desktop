/* image.rs: images decoded by ImageIO on two worker threads, kept as
 * CGImages by key. SVG goes through NSImage (macOS 10.15+), drawn at the
 * size it is shown at. */
#import "appkit.h"
#import "image.h"

#import <ImageIO/ImageIO.h>
#include <pthread.h>
#include <sys/stat.h>

#define WORKERS 2
/* Largest side an SVG is drawn at. */
static const double SVG_LIMIT = 4096.0;

typedef struct job {
    struct job *next;
    pam_desktop_image_key key;
    bool is_file;
    pam_desktop_bytes bytes;
    char *path;
    size_t path_len;
    bool has_max;
    uint32_t max_dimension;
} job;

static struct {
    bool installed;
    /* Image key + 1 (a plain integer key, no boxing) to its CGImageRef,
       retained; the keys being decoded. NULL while not installed. */
    CFMutableDictionaryRef images;
    CFMutableSetRef pending;
    /* The worker queue. */
    pthread_mutex_t lock;
    pthread_cond_t ready;
    job *head, *tail;
    bool started, closed;
    int running;
} STORE = {.lock = PTHREAD_MUTEX_INITIALIZER, .ready = PTHREAD_COND_INITIALIZER};

#define IMAGE_KEY(key) ((const void *)(uintptr_t)((key) + 1))

static void release_bytes(pam_desktop_bytes *bytes)
{
    if (bytes->release) {
        void (*release)(void *) = bytes->release;
        bytes->release = NULL;
        release(bytes->owner);
    }
}

static void job_free(job *j)
{
    release_bytes(&j->bytes);
    free(j->path);
    free(j);
}

static bool is_space_at(const uint8_t *p, size_t n, size_t *width)
{
    if (n >= 1 && (p[0] == ' ' || (p[0] >= 0x09 && p[0] <= 0x0D))) {
        *width = 1;
        return true;
    }
    if (n >= 2 && p[0] == 0xC2 && (p[1] == 0x85 || p[1] == 0xA0)) {
        *width = 2;
        return true;
    }
    if (n >= 3) {
        uint32_t c = (uint32_t)(p[0] & 0x0F) << 12 | (uint32_t)(p[1] & 0x3F) << 6 | (p[2] & 0x3F);
        if ((p[0] & 0xF0) == 0xE0 && (c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 ||
                                      c == 0x202F || c == 0x205F || c == 0x3000)) {
            *width = 3;
            return true;
        }
    }
    return false;
}

static bool has_prefix(const uint8_t *p, size_t n, const char *prefix)
{
    size_t k = strlen(prefix);
    return n >= k && memcmp(p, prefix, k) == 0;
}

bool image_is_svg(const uint8_t *bytes, size_t len)
{
    size_t n = len < 2048 ? len : 2048;
    const uint8_t *p = bytes;
    while (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) {
        p += 3;
        n -= 3;
    }
    size_t width;
    while (n && is_space_at(p, n, &width)) {
        p += width;
        n -= width;
    }
    if (has_prefix(p, n, "<svg"))
        return true;
    if (!(has_prefix(p, n, "<?xml") || has_prefix(p, n, "<!--") || has_prefix(p, n, "<!DOCTYPE") ||
          has_prefix(p, n, "<!doctype")))
        return false;
    for (size_t i = 0; i + 4 <= n; i++)
        if (!memcmp(p + i, "<svg", 4))
            return true;
    return false;
}

bool image_svg_pixels(double width, double height, bool has_max, uint32_t max_dimension, double *out_width,
                      double *out_height)
{
    if (!(width > 0.0 && height > 0.0 && isfinite(width) && isfinite(height)))
        return false;
    double larger = fmax(width, height);
    double wanted = has_max && max_dimension > 0 ? (double)max_dimension : larger * 2.0;
    wanted = fmin(wanted, SVG_LIMIT);
    double scale = wanted / larger;
    *out_width = fmax(round(width * scale), 1.0);
    *out_height = fmax(round(height * scale), 1.0);
    return true;
}

static CGImageRef decode_svg(NSData *data, bool has_max, uint32_t max_dimension, NSString **error)
{
    NSImage *image = [[NSImage alloc] initWithData:data];
    double width, height;
    if (!image || !image_svg_pixels(image.size.width, image.size.height, has_max, max_dimension, &width, &height)) {
        *error = @"Image could not be decoded";
        return NULL;
    }
    NSRect area = NSMakeRect(0, 0, width, height);
    CGImageRef cg = [image CGImageForProposedRect:&area context:nil hints:nil];
    if (!cg) {
        *error = @"Image format is not supported";
        return NULL;
    }
    return CGImageRetain(cg);
}

static bool extension_is_svg(const char *path)
{
    const char *slash = strrchr(path, '/');
    const char *name = slash ? slash + 1 : path;
    const char *dot = strrchr(name, '.');
    return dot && dot != name && strcasecmp(dot + 1, "svg") == 0;
}

static bool is_file(const char *path)
{
    struct stat info;
    return stat(path, &info) == 0 && S_ISREG(info.st_mode);
}

/* +1 image, or NULL with `*error`. */
static CGImageRef decode(job *j, NSString **error)
{
    NSData *data = nil;
    if (!j->is_file) {
        data = [NSData dataWithBytesNoCopy:(void *)(j->bytes.data ? j->bytes.data : (const uint8_t *)"")
                                    length:j->bytes.len
                              freeWhenDone:NO];
        if (image_is_svg(j->bytes.data, j->bytes.len))
            return decode_svg(data, j->has_max, j->max_dimension, error);
    } else if (extension_is_svg(j->path)) {
        NSData *bytes = [NSData dataWithContentsOfFile:@(j->path) ?: @""];
        if (!bytes) {
            *error = @"Image file could not be read";
            return NULL;
        }
        return decode_svg(bytes, j->has_max, j->max_dimension, error);
    }
    CGImageSourceRef native = NULL;
    if (!j->is_file) {
        native = CGImageSourceCreateWithData((__bridge CFDataRef)data, NULL);
    } else {
        if (!is_file(j->path)) {
            *error = @"Image file could not be read";
            return NULL;
        }
        NSString *path = @(j->path);
        NSURL *url = path ? [NSURL fileURLWithPath:path] : nil;
        native = url ? CGImageSourceCreateWithURL((__bridge CFURLRef)url, NULL) : NULL;
    }
    if (!native) {
        *error = @"Image could not be decoded";
        return NULL;
    }
    NSMutableDictionary *options = [@{
        (__bridge NSString *)kCGImageSourceCreateThumbnailFromImageAlways : @YES,
        (__bridge NSString *)kCGImageSourceCreateThumbnailWithTransform : @YES,
        (__bridge NSString *)kCGImageSourceShouldCacheImmediately : @YES,
    } mutableCopy];
    if (j->has_max && j->max_dimension > 0)
        options[(__bridge NSString *)kCGImageSourceThumbnailMaxPixelSize] = @((int64_t)j->max_dimension);
    CGImageRef image = CGImageSourceCreateThumbnailAtIndex(native, 0, (__bridge CFDictionaryRef)options);
    CFRelease(native);
    if (!image)
        *error = @"Image format is not supported";
    return image;
}

/* On the main thread: the decoded image, unless it was released meanwhile. */
static void deliver(pam_desktop_image_key key, CGImageRef image, NSString *message)
{
    if (!STORE.installed || !CFSetContainsValue(STORE.pending, IMAGE_KEY(key))) {
        CGImageRelease(image);
        return;
    }
    CFSetRemoveValue(STORE.pending, IMAGE_KEY(key));
    if (image) {
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_IMAGE_LOADED};
        event.u.image_loaded.key = key;
        event.u.image_loaded.size = (pam_desktop_size){(float)CGImageGetWidth(image), (float)CGImageGetHeight(image)};
        CFDictionarySetValue(STORE.images, IMAGE_KEY(key), image);
        CGImageRelease(image);
        events_push(&event);
    } else {
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_IMAGE_FAILED};
        event.u.image_failed.key = key;
        event.u.image_failed.message = pab_str(message);
        events_push(&event);
    }
}

static void *worker(void *argument)
{
    pthread_setname_np("pam-image-decode");
    for (;;) {
        pthread_mutex_lock(&STORE.lock);
        while (!STORE.head && !STORE.closed)
            pthread_cond_wait(&STORE.ready, &STORE.lock);
        job *j = STORE.head;
        if (!j) {
            STORE.running--;
            pthread_mutex_unlock(&STORE.lock);
            return NULL;
        }
        STORE.head = j->next;
        if (!STORE.head)
            STORE.tail = NULL;
        pthread_mutex_unlock(&STORE.lock);
        @autoreleasepool {
            NSString *error = nil;
            CGImageRef image = decode(j, &error);
            pam_desktop_image_key key = j->key;
            NSString *message = error ?: @"";
            job_free(j);
            main_thread_run(^{
              deliver(key, image, message);
            });
        }
    }
}

static bool start_workers(void)
{
    int started = 0;
    for (int i = 0; i < WORKERS; i++) {
        pthread_t thread;
        pthread_attr_t attributes;
        pthread_attr_init(&attributes);
        pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&thread, &attributes, worker, NULL) == 0)
            started++;
        pthread_attr_destroy(&attributes);
    }
    pthread_mutex_lock(&STORE.lock);
    STORE.running += started;
    pthread_mutex_unlock(&STORE.lock);
    return started > 0;
}

void image_store_install(void)
{
    STORE.installed = true;
    if (!STORE.images)
        STORE.images = CFDictionaryCreateMutable(NULL, 0, NULL, &kCFTypeDictionaryValueCallBacks);
    if (!STORE.pending)
        STORE.pending = CFSetCreateMutable(NULL, 0, NULL);
    pthread_mutex_lock(&STORE.lock);
    STORE.closed = false;
    pthread_mutex_unlock(&STORE.lock);
}

/* The workers end once the queue is closed; jobs not started are dropped. */
void image_store_uninstall(void)
{
    pthread_mutex_lock(&STORE.lock);
    STORE.closed = true;
    job *left = STORE.head;
    STORE.head = STORE.tail = NULL;
    pthread_cond_broadcast(&STORE.ready);
    pthread_mutex_unlock(&STORE.lock);
    while (left) {
        job *next = left->next;
        job_free(left);
        left = next;
    }
    STORE.started = false;
    STORE.installed = false;
    if (STORE.images)
        CFRelease(STORE.images);
    if (STORE.pending)
        CFRelease(STORE.pending);
    STORE.images = NULL;
    STORE.pending = NULL;
}

void image_store_load(pam_desktop_image_key key, const pam_desktop_image_source *source, bool has_max_dimension,
                      uint32_t max_dimension)
{
    job *j = calloc(1, sizeof *j);
    j->key = key;
    j->is_file = source->kind == PAM_DESKTOP_IMAGE_SOURCE_FILE;
    if (j->is_file) {
        j->path = malloc(source->path.len + 1);
        if (source->path.len)
            memcpy(j->path, source->path.ptr, source->path.len);
        j->path[source->path.len] = 0;
        j->path_len = source->path.len;
    } else {
        j->bytes = source->bytes;
    }
    j->has_max = has_max_dimension;
    j->max_dimension = max_dimension;
    if (!STORE.started)
        STORE.started = start_workers();
    if (STORE.pending)
        CFSetAddValue(STORE.pending, IMAGE_KEY(key));
    bool sent = false;
    if (STORE.started) {
        pthread_mutex_lock(&STORE.lock);
        if (!STORE.closed) {
            if (STORE.tail)
                STORE.tail->next = j;
            else
                STORE.head = j;
            STORE.tail = j;
            sent = true;
            pthread_cond_signal(&STORE.ready);
        }
        pthread_mutex_unlock(&STORE.lock);
    }
    if (!sent) {
        job_free(j);
        if (STORE.pending)
            CFSetRemoveValue(STORE.pending, IMAGE_KEY(key));
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_IMAGE_FAILED};
        event.u.image_failed.key = key;
        event.u.image_failed.message = pab_lit("image decoder could not start");
        events_push(&event);
    }
}

void image_store_release(pam_desktop_image_key key)
{
    if (STORE.pending)
        CFSetRemoveValue(STORE.pending, IMAGE_KEY(key));
    if (STORE.images)
        CFDictionaryRemoveValue(STORE.images, IMAGE_KEY(key));
}

CGImageRef image_store_get(pam_desktop_image_key key)
{
    return STORE.images ? (CGImageRef)CFDictionaryGetValue(STORE.images, IMAGE_KEY(key)) : NULL;
}
