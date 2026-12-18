/* Tests of windows_php.c and pe.c, ported from windows_php.rs and pe.rs
 * (the temporary folders have non-ASCII names, for the wide API on Windows).
 * They need no Windows: they build and run on Linux and, through the
 * mingw build, under Wine. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <process.h>
#define getpid _getpid
#else
#include <unistd.h>
#endif

#include "pe.h"
#include "process.h"
#include "secure_storage.h"
#include "test.h"
#include "util.h"
#include "windows_php.h"

static const char RELEASES_SAMPLE[] =
    "{\n"
    "  \"8.4\": {\"version\": \"8.4.20\", \"nts-vs17-x64\": {\"zip\": {\"path\": "
    "\"php-8.4.20-nts-Win32-vs17-x64.zip\", \"sha256\": \"00\"}}},\n"
    "  \"8.5\": {\n"
    "    \"version\": \"8.5.12-1\",\n"
    "    \"ts-vs17-x64\": {\"zip\": {\"path\": \"php-8.5.12-1-Win32-vs17-x64.zip\", \"sha256\": "
    "\"0dacd6484b092b5e9ae9fa3d7f96a937caf9d874eee2d980b68ed3129741144a\"}},\n"
    "    \"nts-vs17-x86\": {\"zip\": {\"path\": \"php-8.5.12-1-nts-Win32-vs17-x86.zip\", \"sha256\": "
    "\"1111111111111111111111111111111111111111111111111111111111111111\"}},\n"
    "    \"nts-vs17-x64\": {\"mtime\": \"2026-10-26T13:05:05+00:00\", \"zip\": {\"path\": "
    "\"php-8.5.12-1-nts-Win32-vs17-x64.zip\", \"size\": \"34.63MB\", \"sha256\": "
    "\"2A36A2EDCB7A5B9252F638FD5E4CF84D7F6E066092654220DC0B63E5CF4E9723\"}}\n"
    "  }\n"
    "}";

#define DOWNLOADS "https://windows.php.net/downloads/releases/"

static char *temp_directory(const char *name) {
    const char *base = getenv("TMPDIR");
    if (!base) base = getenv("TEMP");
    if (!base) base = getenv("TMP");
    if (!base) base = "/tmp";
    char *leaf = pam_format("%s-%ld", name, (long)getpid());
    char *path = pam_path_join(base, leaf);
    free(leaf);
    return path;
}

static void write_text(const char *path, const void *bytes, size_t length) {
    CHECK(pam_write_file(path, bytes, length) == 0);
}

static void picks_the_non_thread_safe_x64_archive_and_its_published_digest(void) {
    pam_php_release release;
    char *error = pam_php_parse_releases((const uint8_t *)RELEASES_SAMPLE, strlen(RELEASES_SAMPLE), "8.5", &release);
    CHECK(error == NULL);
    CHECK_STR(release.version, "8.5.12-1");
    CHECK_STR(release.file, "php-8.5.12-1-nts-Win32-vs17-x64.zip");
    CHECK_STR(release.sha256, "2a36a2edcb7a5b9252f638fd5e4cf84d7f6e066092654220dc0b63e5cf4e9723");
    pam_php_release_free(&release);
    error = pam_php_parse_releases((const uint8_t *)RELEASES_SAMPLE, strlen(RELEASES_SAMPLE), "9.0", &release);
    CHECK_STR(error, "windows.php.net lists no PHP 9.0 release");
    free(error);
}

static void refuses_unexpected_names_versions_and_digests(void) {
    static const char *const samples[] = {
        "{\"8.5\": {\"version\": \"8.5.1\", \"nts-vs17-x64\": {\"zip\": {\"path\": \"../evil.zip\", \"sha256\": "
        "\"2a36a2edcb7a5b9252f638fd5e4cf84d7f6e066092654220dc0b63e5cf4e9723\"}}}}",
        "{\"8.5\": {\"version\": \"8.5.1\", \"nts-vs17-x64\": {\"zip\": {\"path\": "
        "\"php-8.5.1-nts-Win32-vs17-x64.zip\"}}}}",
        "{\"8.5\": {\"version\": \"8.5.1\", \"nts-vs17-x64\": {\"zip\": {\"path\": "
        "\"php-8.5.1-nts-Win32-vs17-x64.zip\", \"sha256\": \"xyz\"}}}}",
        "{\"8.5\": {\"version\": \"8.5.1/../x\", \"nts-vs17-x64\": {\"zip\": {\"path\": "
        "\"php-8.5.1/../x-nts-Win32-vs17-x64.zip\", \"sha256\": "
        "\"2a36a2edcb7a5b9252f638fd5e4cf84d7f6e066092654220dc0b63e5cf4e9723\"}}}}",
        "{\"8.5\": {\"version\": \"8.4.1\", \"nts-vs17-x64\": {\"zip\": {\"path\": "
        "\"php-8.4.1-nts-Win32-vs17-x64.zip\", \"sha256\": "
        "\"2a36a2edcb7a5b9252f638fd5e4cf84d7f6e066092654220dc0b63e5cf4e9723\"}}}}",
        "{\"8.5\": {\"version\": \"8.5.1\", \"ts-vs17-x64\": {\"zip\": {\"path\": \"php-8.5.1-Win32-vs17-x64.zip\", "
        "\"sha256\": \"2a36a2edcb7a5b9252f638fd5e4cf84d7f6e066092654220dc0b63e5cf4e9723\"}}}}",
        "not json",
    };
    for (size_t index = 0; index < sizeof samples / sizeof *samples; index++) {
        pam_php_release release;
        char *error = pam_php_parse_releases((const uint8_t *)samples[index], strlen(samples[index]), "8.5", &release);
        CHECK(error != NULL);
        free(error);
    }
}

static pam_php_release listed(const char *file, const char *sha256) {
    return (pam_php_release){pam_strdup("x"), pam_strdup(file), pam_strdup(sha256)};
}

static void archives_must_match_the_pinned_digest_or_fall_back_to_a_pinned_build(void) {
    const pam_php_pinned *pinned = &pam_php_pinned_archives[0];
    char ones[65], twos[65];
    memset(ones, '1', 64);
    memset(twos, '2', 64);
    ones[64] = twos[64] = 0;
    pam_php_source source;
    pam_php_release release = listed(pinned->file, pinned->sha256);
    CHECK(pam_php_choose_source(&release, false, &source) == NULL);
    CHECK(source.pinned);
    char *url = pam_format(DOWNLOADS "%s", pinned->file);
    CHECK_STR(source.url, url);
    free(url);
    pam_php_source_free(&source);
    /* The same server cannot swap the digest of a known archive. */
    for (int allow = 0; allow < 2; allow++) {
        release = listed(pinned->file, ones);
        char *error = pam_php_choose_source(&release, allow, &source);
        CHECK(error != NULL);
        free(error);
    }
    /* An unknown, newer build falls back to the newest pinned one... */
    const char *unknown = "php-8.5.99-nts-Win32-vs17-x64.zip";
    release = listed(unknown, twos);
    CHECK(pam_php_choose_source(&release, false, &source) == NULL);
    CHECK(source.pinned);
    CHECK_STR(source.release.version, pinned->version);
    CHECK_STR(source.release.sha256, pinned->sha256);
    url = pam_format(DOWNLOADS "archives/%s", pinned->file);
    CHECK_STR(source.url, url);
    free(url);
    pam_php_source_free(&source);
    /* ...unless the user accepts unpinned builds. */
    release = listed(unknown, twos);
    CHECK(pam_php_choose_source(&release, true, &source) == NULL);
    CHECK(!source.pinned);
    CHECK_STR(source.release.file, unknown);
    pam_php_source_free(&source);
    for (size_t index = 0; index < pam_php_pinned_count; index++) {
        const pam_php_pinned *each = &pam_php_pinned_archives[index];
        CHECK(pam_php_valid_version(each->version, PAM_PHP_BRANCH));
        char *prefix = pam_format("php-%s-nts-Win32-vs", each->version);
        CHECK(pam_starts_with(each->file, prefix));
        free(prefix);
        bool lower_hex = strlen(each->sha256) == 64;
        for (const char *at = each->sha256; *at; at++)
            lower_hex = lower_hex && ((*at >= '0' && *at <= '9') || (*at >= 'a' && *at <= 'f'));
        CHECK(lower_hex);
    }
}

/* The release of 2026-12-17 (PHP's JIT and OPcache fixes), as
 * windows.php.net's releases.json lists it; the archive was downloaded and
 * hashed too, and matches sha256sum.txt. */
static const char RELEASES_8_5_14[] =
    "{\"8.5\": {\"version\": \"8.5.14\", \"nts-vs17-x64\": {\"mtime\": \"2026-12-17T14:21:36+00:00\", \"zip\": "
    "{\"path\": \"php-8.5.14-nts-Win32-vs17-x64.zip\", \"size\": \"34.7MB\", \"sha256\": "
    "\"4cebe0d74f4945e2713062466d5d7cd32c50868ea38bc5606fe95360d582d8ae\"}}}}";

static void installs_php_8_5_14_and_refuses_another_digest_for_it(void) {
    CHECK_STR(pam_php_pinned_archives[0].version, "8.5.14");
    CHECK_STR(pam_php_pinned_archives[0].file, "php-8.5.14-nts-Win32-vs17-x64.zip");
    CHECK_STR(pam_php_pinned_archives[0].sha256, "4cebe0d74f4945e2713062466d5d7cd32c50868ea38bc5606fe95360d582d8ae");
    for (size_t index = 0; index < pam_php_pinned_count; index++)
        CHECK(!pam_php_version_older(pam_php_pinned_archives[index].version, "8.5.14"));
    pam_php_release release;
    CHECK(pam_php_parse_releases((const uint8_t *)RELEASES_8_5_14, strlen(RELEASES_8_5_14), "8.5", &release) == NULL);
    pam_php_source source;
    CHECK(pam_php_choose_source(&release, false, &source) == NULL);
    CHECK(source.pinned);
    CHECK_STR(source.release.version, "8.5.14");
    CHECK_STR(source.url, DOWNLOADS "php-8.5.14-nts-Win32-vs17-x64.zip");
    pam_php_source_free(&source);
    /* The same file with another digest is refused, even when unpinned
     * builds are accepted. */
    for (int allow = 0; allow < 2; allow++) {
        release = listed("php-8.5.14-nts-Win32-vs17-x64.zip",
                         "4ae6c72bc0ca4f6b8f3e9b107874bae0135699f3aabe6c26a1f6103d040eea97");
        char *error = pam_php_choose_source(&release, allow, &source);
        CHECK(error != NULL && strstr(error, "nothing was installed"));
        free(error);
    }
    /* A listed build that is not pinned, as 8.5.13 is now (with its real
     * digest), falls back to the newest pinned one. */
    release = listed("php-8.5.13-nts-Win32-vs17-x64.zip",
                     "4ae6c72bc0ca4f6b8f3e9b107874bae0135699f3aabe6c26a1f6103d040eea97");
    CHECK(pam_php_choose_source(&release, false, &source) == NULL);
    CHECK_STR(source.release.version, "8.5.14");
    CHECK_STR(source.url, DOWNLOADS "archives/php-8.5.14-nts-Win32-vs17-x64.zip");
    pam_php_source_free(&source);
}

static void runtimes_older_than_the_pin_are_outdated(void) {
    CHECK(pam_php_version_older("8.5.12-1", "8.5.13"));
    CHECK(pam_php_version_older("8.5.9", "8.5.13"));
    CHECK(pam_php_version_older("8.5.13", "8.5.13-1"));
    CHECK(!pam_php_version_older("8.5.13", "8.5.13"));
    CHECK(!pam_php_version_older("8.5.14", "8.5.13"));
    CHECK(!pam_php_version_older("8.5.13-1", "8.5.13"));
    CHECK(pam_php_version_older("8.5.13", "8.5.14"));
    CHECK(!pam_php_version_older("8.5.15", "8.5.14"));
    char *root = temp_directory("pam-windows-php-pin-\xc3\xa7");
    static const struct {
        const char *folder, *outdated;
    } cases[] = {{"8.5.12-1", "8.5.12-1"}, {"8.5.9", "8.5.9"}, {"8.5.13", "8.5.13"}, {"8.5.14", NULL},
                 {"8.5.15", NULL}, {"8.4.30", NULL}, {"latest", NULL}};
    for (size_t index = 0; index < sizeof cases / sizeof *cases; index++) {
        char *php = pam_path_join3(root, cases[index].folder, "php.exe");
        char *outdated = pam_php_outdated(php);
        if (cases[index].outdated) CHECK_STR(outdated, cases[index].outdated);
        else CHECK(outdated == NULL);
        free(outdated);
        free(php);
    }
    free(root);
}

static void verifies_the_archive_digest(void) {
    char *directory = temp_directory("pam-windows-php-\xe6\x97\xa5\xe6\x9c\xac");
    CHECK(pam_mkdir_all(directory, 0777) == 0);
    char *archive = pam_path_join(directory, "php.zip");
    write_text(archive, "abc", 3);
    const char *abc = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    CHECK(pam_php_verify(archive, abc) == NULL);
    CHECK(pam_php_verify(archive, "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD") == NULL);
    char zeros[65];
    memset(zeros, '0', 64);
    zeros[64] = 0;
    char *error = pam_php_verify(archive, zeros);
    CHECK(error != NULL && strstr(error, "nothing was installed"));
    free(error);
    CHECK(pam_remove_dir_all(directory) == 0);
    free(archive);
    free(directory);
}

static void finds_the_newest_verified_runtime_and_the_listed_extensions(void) {
    char *root = temp_directory("pam-windows-php-root-Jos\xc3\xa9 A\xc3\xa7\xc3\xa3o");
    static const struct {
        const char *version;
        bool verified;
    } runtimes[] = {{"8.5.9", true}, {"8.5.12-1", true}, {"8.5.13", false}, {"8.4.30", true}};
    for (size_t index = 0; index < 4; index++) {
        char *directory = pam_path_join(root, runtimes[index].version);
        char *ext = pam_path_join(directory, "ext");
        CHECK(pam_mkdir_all(ext, 0777) == 0);
        char *php = pam_path_join(directory, "php.exe");
        write_text(php, "", 0);
        if (runtimes[index].verified) {
            char *marker = pam_path_join(directory, "pam-desktop-verified");
            write_text(marker, "", 0);
            free(marker);
        }
        free(php);
        free(ext);
        free(directory);
    }
    char *php = pam_php_installed_in(root);
    char *expected = pam_path_join3(root, "8.5.12-1", "php.exe");
    CHECK_STR(php, expected);
    free(expected);
    char *ext = pam_path_join3(root, "8.5.12-1", "ext");
    const char *present[] = {"gmp", "mbstring", "intl"};
    for (int index = 0; index < 3; index++) {
        char *file = pam_format("php_%s.dll", present[index]);
        char *path = pam_path_join(ext, file);
        write_text(path, "", 0);
        free(path);
        free(file);
    }
    const char *names[] = {"auto", "gmp", "mbstring", "ldap"};
    char **arguments = pam_php_extension_arguments(php, names, 4);
    CHECK_STR(arguments[0], "-d");
    CHECK_STR(arguments[1], "extension=gmp");
    CHECK(arguments[1] && arguments[2] == NULL);
    pam_string_list_free(arguments);
    char *directory = pam_path_join(root, "8.5.12-1");
    char *ini = pam_php_runtime_ini(directory, directory);
    CHECK(strstr(ini, "extension=intl\n") && strstr(ini, "extension=mbstring\n"));
    CHECK(!strstr(ini, "extension=curl"));
    free(ini);
    /* While installing, the files are in the staging folder and the target
     * does not exist yet: the extensions come from the staged DLLs, and
     * extension_dir names the target's ext folder. */
    char *target = pam_path_join(root, "8.5.14");
    CHECK(!pam_is_dir(target));
    ini = pam_php_runtime_ini(target, directory);
    CHECK(strstr(ini, "extension=intl\n") && strstr(ini, "extension=mbstring\n"));
    CHECK(!strstr(ini, "extension=curl"));
    char *target_ext = pam_path_join(target, "ext");
    char *line = pam_format("extension_dir=\"%s\"\n", target_ext);
    CHECK(strstr(ini, line) != NULL);
    free(line);
    free(target_ext);
    free(ini);
    free(target);
    free(directory);
    free(ext);
    free(php);
    CHECK(pam_remove_dir_all(root) == 0);
    free(root);
}

static void ca_bundles_are_pem_without_repeats(void) {
    static const uint8_t zeros[50];
    pam_der certificates[] = {{(const uint8_t *)"abc", 3}, {(const uint8_t *)"", 0}, {(const uint8_t *)"abc", 3},
                              {zeros, 50}};
    char *pem = pam_php_ca_pem(certificates, 4);
    size_t begins = 0;
    for (const char *at = pem; (at = strstr(at, "-----BEGIN CERTIFICATE-----\n")); at++) begins++;
    CHECK(begins == 2);
    CHECK(pam_starts_with(pem, "-----BEGIN CERTIFICATE-----\nYWJj\n-----END CERTIFICATE-----\n"));
    /* 50 bytes are 68 base64 characters: a full line of 64, then 4. */
    CHECK(strstr(pem, "\nAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\nAAA=\n-----END") != NULL);
    free(pem);
    char **arguments = pam_php_ca_arguments("C:\\Users\\Ana Maria\\cache\\php-ca-bundle.pem");
    CHECK(arguments[3] && !arguments[4]);
    CHECK_STR(arguments[1], "curl.cainfo=C:\\Users\\Ana Maria\\cache\\php-ca-bundle.pem");
    pam_string_list_free(arguments);
#ifndef _WIN32
    char *directory = temp_directory("pam-ca");
    CHECK(pam_php_ca_bundle(directory) == NULL);
    free(directory);
#endif
    /* Mozilla's roots are DER certificates (a SEQUENCE). */
    const pam_der *roots;
    size_t count = pam_php_mozilla_roots(&roots);
    CHECK(count > 100);
    for (size_t index = 0; index < count; index++) CHECK(roots[index].length > 100 && roots[index].bytes[0] == 0x30);
}

/* A minimal PE32+ image with one section holding an import table that
 * names `names`, and a delay-load table that names `delayed`. */
static uint8_t *pe_image(const char *const *names, size_t name_count, const char *const *delayed,
                         size_t delayed_count) {
    uint8_t *bytes = pam_xcalloc(0x400, 1);
#define PUT16(at, value) (bytes[(at)] = (uint8_t)(value), bytes[(at) + 1] = (uint8_t)((value) >> 8))
#define PUT32(at, value) (PUT16(at, (value) & 0xffff), PUT16((at) + 2, (uint32_t)(value) >> 16))
    memcpy(bytes, "MZ", 2);
    PUT32(0x3C, 0x80);
    memcpy(bytes + 0x80, "PE\0\0", 4);
    size_t coff = 0x84;
    PUT16(coff + 2, 1);
    PUT16(coff + 16, 240);
    size_t optional = coff + 20;
    PUT16(optional, 0x20B);
    size_t directories = optional + 112;
    PUT32(directories - 4, 16);
    size_t section = optional + 240;
    PUT32(section + 8, 0x200);
    PUT32(section + 12, 0x1000);
    PUT32(section + 16, 0x200);
    PUT32(section + 20, 0x200);
    size_t strings = 0x300;
    PUT32(directories + 8, 0x1000);
    for (size_t index = 0; index < name_count; index++) {
        uint32_t rva = 0x1000 + (uint32_t)(strings - 0x200);
        memcpy(bytes + strings, names[index], strlen(names[index]));
        strings += strlen(names[index]) + 1;
        PUT32(0x200 + index * 20 + 12, rva);
    }
    PUT32(directories + 13 * 8, 0x1080);
    for (size_t index = 0; index < delayed_count; index++) {
        uint32_t rva = 0x1000 + (uint32_t)(strings - 0x200);
        memcpy(bytes + strings, delayed[index], strlen(delayed[index]));
        strings += strlen(delayed[index]) + 1;
        PUT32(0x280 + index * 32, 1);
        PUT32(0x280 + index * 32 + 4, rva);
    }
#undef PUT16
#undef PUT32
    return bytes;
}

static void reads_imports_and_delay_loads(void) {
    const char *names[] = {"php8.dll", "KERNEL32.dll"}, *delayed[] = {"libssl-3-x64.dll"};
    uint8_t *image = pe_image(names, 2, delayed, 1);
    pam_names found;
    CHECK(pam_pe_imports(image, 0x400, &found));
    CHECK(found.count == 3);
    if (found.count == 3) {
        CHECK_STR(found.items[0], "kernel32.dll");
        CHECK_STR(found.items[1], "libssl-3-x64.dll");
        CHECK_STR(found.items[2], "php8.dll");
    }
    pam_names_free(&found);
    free(image);
    CHECK(!pam_pe_imports((const uint8_t *)"#!/bin/sh\n", 10, &found));
    CHECK(!pam_pe_imports((const uint8_t *)"", 0, &found));
}

static void write_image(const char *directory, const char *name, const char *const *imports, size_t count) {
    uint8_t *image = pe_image(imports, count, NULL, 0);
    char *path = pam_path_join(directory, name);
    write_text(path, image, 0x400);
    free(path);
    free(image);
}

static bool file_names_are(const pam_names *paths, const char *const *expected, size_t count) {
    if (paths->count != count) return false;
    for (size_t index = 0; index < count; index++) {
        size_t length;
        const char *name = pam_path_file_name(paths->items[index], &length);
        if (!name || length != strlen(expected[index]) || memcmp(name, expected[index], length) != 0) return false;
    }
    return true;
}

static void follows_only_the_libraries_that_are_loaded(void) {
    char *directory = temp_directory("pam-pe-imports-\xc3\xa7");
    char *ext = pam_path_join(directory, "ext");
    CHECK(pam_mkdir_all(ext, 0777) == 0);
    const char *php_imports[] = {"php8.dll", "kernel32.dll"};
    write_image(directory, "php.exe", php_imports, 2);
    const char *php8_imports[] = {"libcrypto-3-x64.dll"};
    write_image(directory, "php8.dll", php8_imports, 1);
    const char *kernel[] = {"kernel32.dll"};
    write_image(directory, "libcrypto-3-x64.dll", kernel, 1);
    const char *icu[] = {"icudt77.dll"};
    write_image(directory, "ICUUC77.dll", icu, 1);
    write_image(directory, "icudt77.dll", NULL, 0);
    write_image(directory, "glib-2.dll", NULL, 0);
    const char *intl_imports[] = {"php8.dll", "icuuc77.dll"};
    write_image(ext, "php_intl.dll", intl_imports, 2);
    char *php = pam_path_join(directory, "php.exe");
    pam_names paths;
    const char *roots[2] = {php, NULL};
    CHECK(pam_pe_needed_libraries(directory, roots, 1, &paths));
    const char *first[] = {"libcrypto-3-x64.dll", "php8.dll"};
    CHECK(file_names_are(&paths, first, 2));
    pam_names_free(&paths);
    char *intl = pam_path_join(ext, "php_intl.dll");
    roots[1] = intl;
    CHECK(pam_pe_needed_libraries(directory, roots, 2, &paths));
    const char *second[] = {"icudt77.dll", "ICUUC77.dll", "libcrypto-3-x64.dll", "php8.dll"};
    CHECK(file_names_are(&paths, second, 4));
    pam_names_free(&paths);
    const char *tool_imports[] = {"VCRUNTIME140.dll", "kernel32.dll"};
    write_image(directory, "tool.exe", tool_imports, 2);
    char *tool = pam_path_join(directory, "tool.exe");
    const char *with_tool[2] = {tool, php};
    pam_names missing;
    pam_pe_missing_vc_runtime(directory, with_tool, 2, &missing);
    CHECK(missing.count == 1 && !strcmp(missing.items[0], "vcruntime140.dll"));
    pam_names_free(&missing);
    CHECK(pam_pe_misses(directory, with_tool, 2, "VCRUNTIME140.dll"));
    CHECK(!pam_pe_misses(directory, with_tool, 2, "php8.dll"));
    char *broken = pam_path_join(directory, "broken.exe");
    write_text(broken, "#!/bin/sh\n", 10);
    const char *only_broken[1] = {broken};
    CHECK(!pam_pe_needed_libraries(directory, only_broken, 1, &paths));
    CHECK(pam_pe_is_vc_runtime("MSVCP140_1.DLL") && !pam_pe_is_vc_runtime("vcruntime140.exe"));
    CHECK(pam_remove_dir_all(directory) == 0);
    free(broken);
    free(tool);
    free(intl);
    free(php);
    free(ext);
    free(directory);
}

static void managed_runtimes_lie_under_local_app_data(void) {
#ifdef _WIN32
    const char *previous = getenv("LOCALAPPDATA");
    char *saved = previous ? pam_strdup(previous) : NULL;
    _putenv("LOCALAPPDATA=C:\\Users\\Ana\\AppData\\Local");
    CHECK(pam_php_is_managed("C:\\Users\\Ana\\AppData\\Local\\PAM Desktop\\php\\8.5.12-1\\php.exe"));
    CHECK(pam_php_is_managed("C:/Users/Ana/AppData/Local/PAM Desktop/php/8.5.12-1/php.exe"));
    CHECK(!pam_php_is_managed("C:\\Users\\Ana\\AppData\\Local\\PAM Desktop\\php8\\php.exe"));
    CHECK(!pam_php_is_managed("C:\\php\\php.exe"));
    char *restore = pam_format("LOCALAPPDATA=%s", saved ? saved : "");
    _putenv(restore);
    free(restore);
    free(saved);
#else
    const char *previous = getenv("LOCALAPPDATA");
    char *saved = previous ? pam_strdup(previous) : NULL;
    setenv("LOCALAPPDATA", "/home/ana/.local", 1);
    CHECK(pam_php_is_managed("/home/ana/.local/PAM Desktop/php/8.5.12-1/php.exe"));
    CHECK(pam_php_is_managed("/home/ana//.local/./PAM Desktop/php/x"));
    CHECK(!pam_php_is_managed("/home/ana/.local/PAM Desktop/php8/php.exe"));
    CHECK(!pam_php_is_managed("home/ana/.local/PAM Desktop/php/x"));
    setenv("LOCALAPPDATA", "", 1);
    CHECK(!pam_php_is_managed("/home/ana/.local/PAM Desktop/php/x"));
    if (saved) setenv("LOCALAPPDATA", saved, 1);
    else unsetenv("LOCALAPPDATA");
    free(saved);
#endif
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincred.h>

/* keyring 3.6.3 (windows-native) entries: target "<account>.<service>",
 * user name = account, comment "keyring v3.6.3", enterprise persistence,
 * the secret as UTF-16LE without a terminator. */
static void credential_manager_entries_are_keyrings(void) {
    pam_secret_store *store = pam_keychain_new("pam-s7-test.example");
    char *secret = NULL;
    size_t length = 0;
    store->remove(store, "account");
    CHECK(store->get(store, "account", &secret, &length) == PAM_SECRET_NOT_FOUND);
    const char text[] = "s\xc3\xa9" "cr\xe2\x82\xac" "t"; /* "sécr€t" */
    CHECK(store->set(store, "account", text, strlen(text)) == PAM_SECRET_OK);
    PCREDENTIALW credential = NULL;
    CHECK(CredReadW(L"account.pam-s7-test.example", CRED_TYPE_GENERIC, 0, &credential));
    if (credential) {
        CHECK(credential->UserName && !wcscmp(credential->UserName, L"account"));
        CHECK(credential->Comment && !wcscmp(credential->Comment, L"keyring v3.6.3"));
        CHECK(credential->Persist == CRED_PERSIST_ENTERPRISE);
        CHECK(credential->CredentialBlobSize == 12 &&
              !memcmp(credential->CredentialBlob, L"s\u00e9cr\u20act", 12));
        CredFree(credential);
    }
    CHECK(store->get(store, "account", &secret, &length) == PAM_SECRET_OK);
    CHECK(secret && length == strlen(text) && !memcmp(secret, text, length));
    free(secret);
    /* what the Rust host wrote is read back (same target, UTF-16 blob) */
    wchar_t blob[] = L"from rust";
    CREDENTIALW foreign = {0};
    foreign.Type = CRED_TYPE_GENERIC;
    foreign.TargetName = L"other.pam-s7-test.example";
    foreign.UserName = L"other";
    foreign.CredentialBlob = (LPBYTE)blob;
    foreign.CredentialBlobSize = 9 * sizeof(wchar_t);
    foreign.Persist = CRED_PERSIST_ENTERPRISE;
    CHECK(CredWriteW(&foreign, 0));
    secret = NULL;
    CHECK(store->get(store, "other", &secret, &length) == PAM_SECRET_OK);
    CHECK_STR(secret, "from rust");
    free(secret);
    /* an odd-sized blob is keyring's BadEncoding: unavailable */
    foreign.CredentialBlobSize = 3;
    CHECK(CredWriteW(&foreign, 0));
    CHECK(store->get(store, "other", &secret, &length) == PAM_SECRET_UNAVAILABLE);
    CHECK(store->remove(store, "other") == PAM_SECRET_OK);
    CHECK(store->remove(store, "account") == PAM_SECRET_OK);
    CHECK(store->remove(store, "account") == PAM_SECRET_OK);
    CHECK(store->get(store, "account", &secret, &length) == PAM_SECRET_NOT_FOUND);
    store->destroy(store);
}

static char *run_captured(const char *program, const char *const *arguments, const char *const *environment,
                          pam_exit *status) {
    pam_command command = {.program = program, .arguments = arguments, .environment = environment,
                           .out = PAM_STDIO_PIPE, .err = PAM_STDIO_NULL, .in = PAM_STDIO_NULL, .hidden = true};
    pam_process *child = NULL;
    if (pam_process_spawn(&command, &child) != 0) return NULL;
    pam_buf output = {0};
    char chunk[512];
    long count;
    while ((count = pam_process_read(child, chunk, sizeof chunk)) > 0) pam_buf_append(&output, chunk, (size_t)count);
    pam_process_wait(child, UINT64_MAX, status);
    pam_process_free(child);
    return pam_buf_take_string(&output);
}

/* Command as std starts it: exit codes, piped output, environment
 * overrides, a missing program as the OS error Rust shows. */
static void processes_start_wait_and_report(void) {
    char *cmd = pam_format("%s\\System32\\cmd.exe", getenv("SystemRoot") ? getenv("SystemRoot") : "C:\\Windows");
    pam_exit status = {0};
    const char *exit_three[] = {"/c", "exit 3", NULL};
    free(run_captured(cmd, exit_three, NULL, &status));
    CHECK(status.exited && status.code == 3);
    char *shown = pam_exit_display(&status);
    CHECK_STR(shown, "exit code: 3");
    free(shown);
    const char *echo[] = {"/c", "echo %PAM_S7_PROBE%", NULL};
    const char *environment[] = {"PAM_S7_PROBE=hello there", NULL};
    char *output = run_captured(cmd, echo, environment, &status);
    CHECK(output && pam_starts_with(output, "hello there"));
    CHECK(status.exited && status.code == 0);
    free(output);
    pam_command missing = {.program = "C:\\nowhere\\pam-missing.exe"};
    pam_process *child = NULL;
    int code = pam_process_spawn(&missing, &child);
    CHECK(code != 0 && child == NULL);
    char *message = pam_os_error(code);
    CHECK(message && (pam_ends_with(message, "(os error 2)") || pam_ends_with(message, "(os error 3)")));
    free(message);
    message = pam_os_error(2); /* ENOENT: shown as the Win32 error Rust gets */
    CHECK(message && pam_ends_with(message, " (os error 2)"));
    free(message);
    free(cmd);
}

/* pam_canonicalize gives \\?\ paths, which Windows does not normalize: a
 * joined "a/b" must come out as a\b, as Rust's PathBuf::push makes it. */
static void joins_onto_verbatim_paths_like_rust(void) {
    char *joined = pam_path_join("\\\\?\\C:\\app", "vendor/pushinbr/pam-desktop");
    CHECK_STR(joined, "\\\\?\\C:\\app\\vendor\\pushinbr\\pam-desktop");
    free(joined);
    joined = pam_path_join("\\\\?\\C:\\app\\", "./a/../b//c/");
    CHECK_STR(joined, "\\\\?\\C:\\app\\b\\c");
    free(joined);
    joined = pam_path_join("\\\\?\\C:\\", "../x");
    CHECK_STR(joined, "\\\\?\\C:\\x");
    free(joined);
    joined = pam_path_join("\\\\?\\UNC\\server\\share", "../d/e");
    CHECK_STR(joined, "\\\\?\\UNC\\server\\share\\d\\e");
    free(joined);
    joined = pam_path_join("C:\\app", "vendor/x");
    CHECK_STR(joined, "C:\\app\\vendor/x");
    free(joined);
}

/* Rust's verbatim_paths_become_plain_while_short (PHP cannot chdir into or
 * include from \\?\ paths). */
static void verbatim_paths_become_plain_while_short(void) {
    char *plain = pam_plain_path(pam_strdup("\\\\?\\C:\\app\\index.php"));
    CHECK_STR(plain, "C:\\app\\index.php");
    free(plain);
    plain = pam_plain_path(pam_strdup("\\\\?\\UNC\\host\\share\\app"));
    CHECK_STR(plain, "\\\\host\\share\\app");
    free(plain);
    plain = pam_plain_path(pam_strdup("C:\\app"));
    CHECK_STR(plain, "C:\\app");
    free(plain);
    plain = pam_plain_path(pam_strdup("\\\\?\\Volume{x}\\app"));
    CHECK_STR(plain, "\\\\?\\Volume{x}\\app");
    free(plain);
    char long_path[320] = "\\\\?\\C:\\";
    memset(long_path + 7, 'a', 300);
    long_path[307] = 0;
    plain = pam_plain_path(pam_strdup(long_path));
    CHECK_STR(plain, long_path);
    free(plain);
}
#endif

int main(void) {
    RUN(picks_the_non_thread_safe_x64_archive_and_its_published_digest);
    RUN(refuses_unexpected_names_versions_and_digests);
    RUN(archives_must_match_the_pinned_digest_or_fall_back_to_a_pinned_build);
    RUN(installs_php_8_5_14_and_refuses_another_digest_for_it);
    RUN(runtimes_older_than_the_pin_are_outdated);
    RUN(verifies_the_archive_digest);
    RUN(finds_the_newest_verified_runtime_and_the_listed_extensions);
    RUN(ca_bundles_are_pem_without_repeats);
    RUN(reads_imports_and_delay_loads);
    RUN(follows_only_the_libraries_that_are_loaded);
    RUN(managed_runtimes_lie_under_local_app_data);
#ifdef _WIN32
    RUN(joins_onto_verbatim_paths_like_rust);
    RUN(verbatim_paths_become_plain_while_short);
    RUN(credential_manager_entries_are_keyrings);
    RUN(processes_start_wait_and_report);
#endif
    TEST_END();
}
