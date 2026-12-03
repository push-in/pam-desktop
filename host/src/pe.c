/* Port of pe.rs: PE import and delay-load tables, and the DLLs of a
 * directory that a set of images loads. */
#include "pe.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

void pam_names_free(pam_names *names) {
    for (size_t index = 0; index < names->count; index++) free(names->items[index]);
    free(names->items);
    names->items = NULL;
    names->count = 0;
}

static size_t names_find(const pam_names *names, const char *name, bool *found) {
    size_t low = 0, high = names->count;
    while (low < high) {
        size_t middle = (low + high) / 2;
        int order = strcmp(names->items[middle], name);
        if (order == 0) {
            *found = true;
            return middle;
        }
        if (order < 0) low = middle + 1;
        else high = middle;
    }
    *found = false;
    return low;
}

bool pam_names_contains(const pam_names *names, const char *name) {
    bool found;
    names_find(names, name, &found);
    return found;
}

/* BTreeSet::insert: true when it was not there. */
static bool names_insert(pam_names *names, const char *name) {
    bool found;
    size_t at = names_find(names, name, &found);
    if (found) return false;
    names->items = pam_xrealloc(names->items, (names->count + 2) * sizeof *names->items);
    memmove(names->items + at + 1, names->items + at, (names->count - at) * sizeof *names->items);
    names->items[at] = pam_strdup(name);
    names->count++;
    names->items[names->count] = NULL;
    return true;
}

static void lower_ascii(char *text) {
    for (; *text; text++) {
        if (*text >= 'A' && *text <= 'Z') *text = (char)(*text + 32);
    }
}

static bool u16_at(const uint8_t *image, size_t length, size_t offset, uint16_t *value) {
    if (offset > length || length - offset < 2) return false;
    *value = (uint16_t)(image[offset] | image[offset + 1] << 8);
    return true;
}

static bool u32_at(const uint8_t *image, size_t length, size_t offset, uint32_t *value) {
    if (offset > length || length - offset < 4) return false;
    *value = (uint32_t)image[offset] | (uint32_t)image[offset + 1] << 8 | (uint32_t)image[offset + 2] << 16 |
             (uint32_t)image[offset + 3] << 24;
    return true;
}

typedef struct pe_image {
    const uint8_t *bytes;
    size_t length, table, sections;
} pe_image;

/* The file offset of `rva`: the first section that holds it. */
static bool to_offset(const pe_image *pe, uint32_t rva, size_t *offset) {
    size_t limit = pe->sections < 96 ? pe->sections : 96;
    for (size_t index = 0; index < limit; index++) {
        size_t header = pe->table + index * 40;
        uint32_t virtual_size, address, raw_size, raw;
        if (!u32_at(pe->bytes, pe->length, header + 8, &virtual_size) ||
            !u32_at(pe->bytes, pe->length, header + 12, &address) ||
            !u32_at(pe->bytes, pe->length, header + 16, &raw_size) ||
            !u32_at(pe->bytes, pe->length, header + 20, &raw))
            continue;
        uint32_t extent = virtual_size > raw_size ? virtual_size : raw_size;
        uint64_t end = (uint64_t)address + extent;
        if (end > UINT32_MAX) continue; /* checked_add */
        if (rva < address || rva >= end) continue;
        uint64_t at = (uint64_t)(rva - address) + raw;
        if (at > UINT32_MAX) continue;
        *offset = (size_t)at;
        return true;
    }
    return false;
}

static char *name_at(const pe_image *pe, uint32_t rva) {
    size_t start;
    if (!to_offset(pe, rva, &start) || start > pe->length) return NULL;
    size_t rest = pe->length - start, limit = rest < 260 ? rest : 260;
    const uint8_t *end = memchr(pe->bytes + start, 0, limit);
    if (!end) return NULL;
    size_t length = (size_t)(end - (pe->bytes + start));
    if (length == 0 || !pam_utf8_valid(pe->bytes + start, length)) return NULL;
    char *name = pam_strndup((const char *)pe->bytes + start, length);
    lower_ascii(name);
    return name;
}

bool pam_pe_imports(const uint8_t *image, size_t length, pam_names *names) {
    memset(names, 0, sizeof *names);
    uint32_t pe_at;
    uint16_t sections, optional_size, magic;
    if (length < 2 || image[0] != 'M' || image[1] != 'Z') return false;
    if (!u32_at(image, length, 0x3C, &pe_at)) return false;
    size_t pe = pe_at;
    if (pe > length || length - pe < 4 || memcmp(image + pe, "PE\0\0", 4) != 0) return false;
    size_t coff = pe + 4;
    if (!u16_at(image, length, coff + 2, &sections) || !u16_at(image, length, coff + 16, &optional_size)) return false;
    size_t optional = coff + 20;
    if (!u16_at(image, length, optional, &magic)) return false;
    size_t directories;
    if (magic == 0x10B) directories = optional + 96;
    else if (magic == 0x20B) directories = optional + 112;
    else return false;
    uint32_t directory_count;
    if (!u32_at(image, length, directories - 4, &directory_count)) return false;
    pe_image view = {image, length, optional + optional_size, sections};
    static const size_t tables[2][3] = {{1, 20, 12}, {13, 32, 4}};
    for (int table = 0; table < 2; table++) {
        size_t directory = tables[table][0], size = tables[table][1], name_field = tables[table][2];
        if (directory >= directory_count) continue;
        uint32_t rva;
        if (!u32_at(image, length, directories + directory * 8, &rva)) {
            pam_names_free(names);
            return false;
        }
        if (rva == 0) continue;
        size_t descriptor;
        if (!to_offset(&view, rva, &descriptor)) continue;
        for (int round = 0; round < 4096; round++) {
            if (descriptor > length || length - descriptor < size) break;
            bool empty = true;
            for (size_t index = 0; index < size; index++) {
                if (image[descriptor + index]) {
                    empty = false;
                    break;
                }
            }
            if (empty) break;
            uint32_t name_rva;
            if (u32_at(image, length, descriptor + name_field, &name_rva)) {
                char *name = name_at(&view, name_rva);
                if (name) {
                    names_insert(names, name);
                    free(name);
                }
            }
            descriptor += size;
        }
    }
    return true;
}

bool pam_pe_is_vc_runtime(const char *name) {
    char *lower = pam_strdup(name);
    lower_ascii(lower);
    bool runtime = (pam_starts_with(lower, "vcruntime140") || pam_starts_with(lower, "msvcp140") ||
                    pam_starts_with(lower, "concrt140")) &&
                   pam_ends_with(lower, ".dll");
    free(lower);
    return runtime;
}

/* The .dll files of a directory: lower-cased names and their paths, sorted
 * by name (a BTreeMap: of names equal once lower-cased, the last listed). */
typedef struct library_map {
    pam_names names;
    char **paths; /* parallel to names.items */
} library_map;

static void map_free(library_map *map) {
    for (size_t index = 0; index < map->names.count; index++) free(map->paths[index]);
    free(map->paths);
    pam_names_free(&map->names);
}

static const char *map_get(const library_map *map, const char *name) {
    bool found;
    size_t at = names_find(&map->names, name, &found);
    return found ? map->paths[at] : NULL;
}

static bool list_libraries(const char *directory, library_map *map) {
    memset(map, 0, sizeof *map);
    DIR *listing = opendir(directory);
    if (!listing) return false;
    struct dirent *entry;
    while ((entry = readdir(listing))) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        if (!pam_utf8_valid((const uint8_t *)entry->d_name, strlen(entry->d_name))) continue;
        char *name = pam_strdup(entry->d_name);
        lower_ascii(name);
        char *path = pam_path_join(directory, entry->d_name);
        if (pam_ends_with(name, ".dll") && pam_is_file(path)) {
            bool found;
            size_t at = names_find(&map->names, name, &found);
            if (found) {
                free(map->paths[at]);
                map->paths[at] = path;
                path = NULL;
            } else {
                names_insert(&map->names, name);
                map->paths = pam_xrealloc(map->paths, map->names.count * sizeof *map->paths);
                memmove(map->paths + at + 1, map->paths + at, (map->names.count - 1 - at) * sizeof *map->paths);
                map->paths[at] = path;
                path = NULL;
            }
        }
        free(path);
        free(name);
    }
    closedir(listing);
    return true;
}

static bool resolve(const char *directory, const char *const *roots, size_t count, pam_names *needed_paths,
                    pam_names *missing) {
    memset(missing, 0, sizeof *missing);
    if (needed_paths) memset(needed_paths, 0, sizeof *needed_paths);
    library_map available;
    if (!list_libraries(directory, &available)) return false;
    pam_names needed = {0};
    char **pending = pam_xcalloc(count + 1, sizeof *pending);
    size_t pending_count = 0, pending_capacity = count + 1;
    for (size_t index = 0; index < count; index++) pending[pending_count++] = pam_strdup(roots[index]);
    bool ok = true;
    while (pending_count) {
        char *path = pending[--pending_count];
        pam_buf image = {0};
        pam_names names;
        bool read = pam_read_file(path, SIZE_MAX, &image) == 0 && pam_pe_imports(image.data, image.length, &names);
        pam_buf_free(&image);
        if (!read) {
            /* A library that cannot be read is still shipped; a root that
             * cannot be read means nothing can be decided. */
            bool root = false;
            for (size_t index = 0; index < count; index++) root = root || !strcmp(roots[index], path);
            free(path);
            if (root) {
                ok = false;
                break;
            }
            continue;
        }
        free(path);
        for (size_t index = 0; index < names.count; index++) {
            const char *library = map_get(&available, names.items[index]);
            if (library) {
                if (names_insert(&needed, names.items[index])) {
                    if (pending_count == pending_capacity) {
                        pending_capacity *= 2;
                        pending = pam_xrealloc(pending, pending_capacity * sizeof *pending);
                    }
                    pending[pending_count++] = pam_strdup(library);
                }
            } else {
                names_insert(missing, names.items[index]);
            }
        }
        pam_names_free(&names);
    }
    for (size_t index = 0; index < pending_count; index++) free(pending[index]);
    free(pending);
    if (ok && needed_paths) {
        needed_paths->items = pam_xcalloc(needed.count + 1, sizeof *needed_paths->items);
        for (size_t index = 0; index < needed.count; index++)
            needed_paths->items[needed_paths->count++] = pam_strdup(map_get(&available, needed.items[index]));
    }
    pam_names_free(&needed);
    map_free(&available);
    if (!ok) pam_names_free(missing);
    return ok;
}

bool pam_pe_needed_libraries(const char *directory, const char *const *roots, size_t count, pam_names *paths) {
    pam_names missing;
    bool ok = resolve(directory, roots, count, paths, &missing);
    pam_names_free(&missing);
    return ok;
}

void pam_pe_missing_vc_runtime(const char *directory, const char *const *roots, size_t count, pam_names *result) {
    memset(result, 0, sizeof *result);
    pam_names missing;
    if (!resolve(directory, roots, count, NULL, &missing)) return;
    for (size_t index = 0; index < missing.count; index++) {
        if (pam_pe_is_vc_runtime(missing.items[index])) names_insert(result, missing.items[index]);
    }
    pam_names_free(&missing);
}

bool pam_pe_misses(const char *directory, const char *const *roots, size_t count, const char *name) {
    pam_names missing;
    if (!resolve(directory, roots, count, NULL, &missing)) return false;
    char *lower = pam_strdup(name);
    lower_ascii(lower);
    bool misses = pam_names_contains(&missing, lower);
    free(lower);
    pam_names_free(&missing);
    return misses;
}
