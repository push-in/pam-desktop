/* Port of the tests of crates/pam-desktop-gtk/src/fonts.rs. */
#include "../src/gtk_backend.h"
#include "test.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void check_stack(const char *list, const char *expected)
{
    bool changed = true;
    char *stack = pgtk_font_stack(list, &changed);
    CHECK_MSG(strcmp(stack, expected) == 0 && !changed, "stack(%s) = (%s, %d)", list, stack, changed);
    g_free(stack);
}

static void check_css(const char *pango, const char *expected)
{
    char *css = pgtk_css_list(pango);
    CHECK_MSG(strcmp(css, expected) == 0, "css_list(%s) = %s", pango, css);
    g_free(css);
}

void test_fonts_resolved_lists_become_gtk_css_lists(void)
{
    check_css("Plus Jakarta Sans,Cantarell,sans-serif", "\"Plus Jakarta Sans\", \"Cantarell\", \"sans-serif\"");
    check_css("a\";}b, ,", "\"ab\"");
    check_css("", "");
    check_stack("asset://fonts/missing.ttf, monospace", "monospace");
}

void test_fonts_css_font_lists_become_pango_family_lists(void)
{
    check_stack("ui-monospace, NoSuchFont Pam, monospace, serif", "monospace,serif");
    check_stack(" , ", "");
    check_stack("NoSuchFont Pam, \"Other Missing Pam\"", "sans-serif");
}

static void write_file(const char *path, const char *text)
{
    FILE *file = fopen(path, "w");
    fputs(text, file);
    fclose(file);
}

void test_fonts_font_assets_reject_escape_and_non_font_files(void)
{
    char root[256];
    snprintf(root, sizeof root, "%s/pam-font-assets-%d", g_get_tmp_dir(), (int)getpid());
    g_mkdir_with_parents(root, 0700);
    char *font = g_build_filename(root, "font.ttf", NULL);
    char *secret = g_build_filename(root, "secret.txt", NULL);
    char *escape = g_build_filename(root, "escape.ttf", NULL);
    write_file(font, "test");
    write_file(secret, "test");
    char *found = pgtk_asset_path(root, "asset://font.ttf");
    CHECK(found && strcmp(found, font) == 0);
    g_free(found);
    const char *refused[] = {"asset://../font.ttf", "asset:///font.ttf", "asset://secret.txt", "asset://font.ttf?x"};
    for (size_t i = 0; i < 4; i++) {
        char *path = pgtk_asset_path(root, refused[i]);
        CHECK_MSG(path == NULL, "%s", refused[i]);
        g_free(path);
    }
    CHECK(symlink("/etc/hosts", escape) == 0);
    char *escaped = pgtk_asset_path(root, "asset://escape.ttf");
    CHECK(escaped == NULL);
    g_free(escaped);
    unlink(font);
    unlink(secret);
    unlink(escape);
    rmdir(root);
    g_free(font);
    g_free(secret);
    g_free(escape);
}
