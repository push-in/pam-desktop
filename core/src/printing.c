/* printing.rs `Document::decode`. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "pd_json.h"
#include "pd_printing.h"

static bool fail(char **error, const char *message) {
    *error = pd_xstrndup(message, strlen(message));
    return false;
}

/* `object`: an object whose keys are all in `allowed`. */
static const char *object(const pd_json *value, const char *const *allowed, size_t count) {
    if (!pd_json_is_object(value)) {
        return "Expected print object";
    }
    for (size_t i = 0; i < value->u.object.len; i++) {
        const pd_json_member *member = &value->u.object.items[i];
        bool known = false;
        for (size_t k = 0; k < count && !known; k++) {
            known = strlen(allowed[k]) == member->key_len && memcmp(allowed[k], member->key, member->key_len) == 0;
        }
        if (!known) {
            return "Unknown print document field";
        }
    }
    return NULL;
}

static bool text(const pd_json *map, const char *key, pam_desktop_str *out, char **error) {
    pd_str value;
    if (!pd_json_as_str(pd_json_get(map, key), &value)) {
        pd_string message = {0};
        pd_string_push(&message, "Missing print text ", 19);
        pd_string_push(&message, key, strlen(key));
        *error = pd_string_finish(&message);
        return false;
    }
    out->ptr = pd_xstrndup(value.ptr, value.len);
    out->len = value.len;
    return true;
}

static bool number(const pd_json *map, const char *key, double *out, char **error) {
    if (!pd_json_as_f64(pd_json_get(map, key), out)) {
        pd_string message = {0};
        pd_string_push(&message, "Missing print coordinate ", 25);
        pd_string_push(&message, key, strlen(key));
        *error = pd_string_finish(&message);
        return false;
    }
    return true;
}

static bool bounded(double value, double low, double high) { return isfinite(value) && value >= low && value <= high; }

static bool has_nul(pam_desktop_str s) { return s.len && memchr(s.ptr, 0, s.len) != NULL; }

static const char *const DOCUMENT_KEYS[] = {"title", "width", "height", "pages"};
static const char *const BLOCK_KEYS[] = {"text", "x", "y", "width", "height", "size", "bold", "align"};

static bool decode(const pd_json *value, pam_desktop_print_document *out, char **error) {
    const char *problem = object(value, DOCUMENT_KEYS, 4);
    if (problem) {
        return fail(error, problem);
    }
    const pd_json *source_pages = pd_json_get(value, "pages");
    if (!pd_json_is_array(source_pages)) {
        return fail(error, "Missing print pages");
    }
    if (source_pages->u.array.len > 100) {
        return fail(error, "Too many print pages");
    }
    size_t page_count = source_pages->u.array.len;
    pam_desktop_print_page *pages = pd_xcalloc(page_count ? page_count : 1, sizeof *pages);
    out->pages = pages;
    for (size_t p = 0; p < page_count; p++) {
        const pd_json *source_page = &source_pages->u.array.items[p];
        if (!pd_json_is_array(source_page)) {
            return fail(error, "Invalid print page");
        }
        if (source_page->u.array.len > 5000) {
            return fail(error, "Too many print blocks");
        }
        size_t block_count = source_page->u.array.len;
        pam_desktop_print_block *blocks = pd_xcalloc(block_count ? block_count : 1, sizeof *blocks);
        pages[p].blocks = blocks;
        out->page_count = p + 1;
        for (size_t b = 0; b < block_count; b++) {
            const pd_json *source = &source_page->u.array.items[b];
            problem = object(source, BLOCK_KEYS, 8);
            if (problem) {
                return fail(error, problem);
            }
            const pd_json *align = pd_json_get(source, "align");
            if (!align || align->kind != PD_JSON_POSINT || align->u.posint < 1 || align->u.posint > 3) {
                return fail(error, "Invalid print alignment");
            }
            pam_desktop_print_block *block = &blocks[b];
            block->align = (uint8_t)align->u.posint;
            if (!text(source, "text", &block->text, error)) {
                return false;
            }
            pages[p].block_count = b + 1;
            if (!number(source, "x", &block->x, error) || !number(source, "y", &block->y, error) ||
                !number(source, "width", &block->width, error) || !number(source, "height", &block->height, error) ||
                !number(source, "size", &block->size, error)) {
                return false;
            }
            const pd_json *bold = pd_json_get(source, "bold");
            if (!bold || bold->kind != PD_JSON_BOOL) {
                return fail(error, "Missing print weight");
            }
            block->bold = bold->u.boolean;
        }
    }
    if (!text(value, "title", &out->title, error) || !number(value, "width", &out->width, error) ||
        !number(value, "height", &out->height, error)) {
        return false;
    }
    if (out->title.len == 0 || out->title.len > 256 || has_nul(out->title)) {
        return fail(error, "Print title must contain 1\xE2\x80\x93" "256 bytes");
    }
    if (!bounded(out->width, 72.0, 2880.0) || !bounded(out->height, 72.0, 8640.0) || page_count == 0 ||
        page_count > 100) {
        return fail(error, "Invalid print paper size or page count");
    }
    size_t block_total = 0, bytes = 0;
    for (size_t p = 0; p < page_count; p++) {
        block_total += pages[p].block_count;
        for (size_t b = 0; b < pages[p].block_count; b++) {
            const pam_desktop_print_block *block = &pages[p].blocks[b];
            bytes += block->text.len;
            if (has_nul(block->text) || !bounded(block->x, 0.0, out->width) || !bounded(block->y, 0.0, out->height) ||
                !bounded(block->width, 1.0, out->width) || !bounded(block->height, 1.0, out->height) ||
                !bounded(block->size, 4.0, 144.0) || block->x + block->width > out->width + 0.001 ||
                block->y + block->height > out->height + 0.001 || block->align < 1 || block->align > 3) {
                return fail(error, "Invalid print text block");
            }
        }
    }
    if (block_total > 5000 || bytes > 1024 * 1024) {
        return fail(error, "Print document exceeds its block/text budget");
    }
    return true;
}

bool pd_print_document_decode(pd_str json, pam_desktop_print_document *out, char **error) {
    memset(out, 0, sizeof *out);
    *error = NULL;
    if (json.len > 2 * 1024 * 1024) {
        return fail(error, "Print document exceeds two megabytes");
    }
    pd_json value;
    if (!pd_json_parse(json, &value)) {
        return fail(error, "Invalid print document: invalid JSON");
    }
    bool ok = decode(&value, out, error);
    pd_json_free(&value);
    if (!ok) {
        pd_print_document_free(out);
    }
    return ok;
}

void pd_print_document_free(pam_desktop_print_document *document) {
    for (size_t p = 0; p < document->page_count; p++) {
        for (size_t b = 0; b < document->pages[p].block_count; b++) {
            free((char *)document->pages[p].blocks[b].text.ptr);
        }
        free((void *)document->pages[p].blocks);
    }
    free((void *)document->pages);
    free((char *)document->title.ptr);
    memset(document, 0, sizeof *document);
}
