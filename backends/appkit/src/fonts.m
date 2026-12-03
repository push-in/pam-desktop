/* fonts.rs: `asset://` fonts of the application, loaded from the asset root
 * the core sets. A font path never leaves the root: no `..`, no absolute
 * paths, no links out of it. At most 32 fonts of 8 MiB, 64 MiB in all. */
#import "appkit.h"
#import "fonts.h"

#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>

static struct {
    char *root; /* canonical; NULL or "" when unset */
    NSMutableDictionary<NSString *, id> *descriptors; /* CTFontDescriptorRef or NSNull */
    uint64_t bytes;
} REGISTRY;

void fonts_set_root(const char *root)
{
    free(REGISTRY.root);
    char resolved[PATH_MAX];
    REGISTRY.root = strdup(root && realpath(root, resolved) ? resolved : "");
    REGISTRY.descriptors = [NSMutableDictionary new];
    REGISTRY.bytes = 0;
}

/* Path::starts_with: whole components. */
static bool path_starts_with(const char *path, const char *root)
{
    size_t n = strlen(root);
    while (n > 1 && root[n - 1] == '/')
        n--;
    if (strncmp(path, root, n) != 0)
        return false;
    return path[n] == 0 || path[n] == '/' || (n == 1 && root[0] == '/');
}

char *fonts_asset_path(const char *root, const char *source)
{
    static const char PREFIX[] = "asset://";
    if (strncmp(source, PREFIX, sizeof PREFIX - 1) != 0)
        return NULL;
    const char *relative = source + sizeof PREFIX - 1;
    if (!root || !*root || strpbrk(source, "\\?#"))
        return NULL;
    /* Only normal components (Path::components): no root, no `..`, a
       leading `.` is CurDir; inner `.` and empty parts are skipped. */
    if (relative[0] == '/')
        return NULL;
    const char *last = NULL;
    size_t last_len = 0;
    bool first = true;
    for (const char *p = relative; *p;) {
        const char *end = strchr(p, '/');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len == 2 && p[0] == '.' && p[1] == '.')
            return NULL;
        if (len == 1 && p[0] == '.') {
            if (first)
                return NULL;
        } else if (len) {
            last = p;
            last_len = len;
        }
        if (len)
            first = false;
        p += len;
        while (*p == '/')
            p++;
    }
    if (!last)
        return NULL;
    /* Path::extension of the file name. */
    const char *dot = NULL;
    for (size_t i = last_len; i-- > 1;)
        if (last[i] == '.') {
            dot = last + i;
            break;
        }
    if (!dot)
        return NULL;
    size_t ext_len = (size_t)(last + last_len - dot - 1);
    if (!((ext_len == 3 && (!strncmp(dot + 1, "ttf", 3) || !strncmp(dot + 1, "otf", 3)))))
        return NULL;
    size_t joined_len = strlen(root) + 1 + strlen(relative) + 1;
    char *joined = malloc(joined_len);
    snprintf(joined, joined_len, "%s/%s", root, relative);
    char resolved[PATH_MAX];
    char *ok = realpath(joined, resolved);
    free(joined);
    if (!ok)
        return NULL;
    struct stat info;
    if (!path_starts_with(resolved, root) || stat(resolved, &info) != 0 || !S_ISREG(info.st_mode))
        return NULL;
    return strdup(resolved);
}

NSFont *_Nullable fonts_font(const char *source, CGFloat size)
{
    if (strncmp(source, "asset://", 8) != 0)
        return nil;
    if (!REGISTRY.descriptors)
        REGISTRY.descriptors = [NSMutableDictionary new];
    NSString *key = ns_cstring(source);
    id descriptor = REGISTRY.descriptors[key];
    if (!descriptor) {
        if (REGISTRY.descriptors.count >= 32)
            return nil;
        char *path = fonts_asset_path(REGISTRY.root, source);
        NSData *bytes = path ? [NSData dataWithContentsOfFile:@(path)] : nil;
        free(path);
        if (bytes && !(bytes.length <= (8u << 20) && REGISTRY.bytes + bytes.length <= (64u << 20)))
            bytes = nil;
        CTFontDescriptorRef created =
            bytes ? CTFontManagerCreateFontDescriptorFromData((__bridge CFDataRef)bytes) : NULL;
        if (created)
            REGISTRY.bytes += bytes.length;
        descriptor = created ? (__bridge_transfer id)created : (id)NSNull.null;
        REGISTRY.descriptors[key] = descriptor;
    }
    if (descriptor == (id)NSNull.null)
        return nil;
    CTFontRef font = CTFontCreateWithFontDescriptor((__bridge CTFontDescriptorRef)descriptor, size, NULL);
    return (__bridge_transfer NSFont *)font;
}
