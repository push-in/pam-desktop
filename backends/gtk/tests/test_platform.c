/* Port of the tests of share.rs and system.rs. */
#include "../src/gtk_backend.h"
#include "test.h"

#include <string.h>

static void check_ids(const pam_desktop_share_request *request, bool attachments, const char *expected)
{
    size_t count;
    pam_desktop_menu_node *menu = pgtk_share_entries(request, attachments, &count);
    GString *ids = g_string_new(NULL);
    for (size_t i = 0; i < count; i++) {
        if (i)
            g_string_append_c(ids, ' ');
        g_string_append(ids, menu[i].kind == PAM_DESKTOP_MENU_ITEM ? menu[i].id.ptr : "-");
    }
    CHECK_MSG(strcmp(ids->str, expected) == 0, "%s vs %s", ids->str, expected);
    g_string_free(ids, TRUE);
    g_free(menu);
}

void test_share_the_menu_follows_what_is_shared(void)
{
    pam_desktop_share_request text = {pgtk_str_from("hello"), pgtk_str_from(""), {NULL, 0}};
    check_ids(&text, false, "copy-text mail");
    pam_desktop_share_request link = {pgtk_str_from(" https://example.com/a?b=1 "), pgtk_str_from(""), {NULL, 0}};
    check_ids(&link, false, "link copy-text mail");
    CHECK(!pgtk_share_is_link("see https://example.com"));
    pam_desktop_str one[1] = {pgtk_str_from("/tmp/report.pdf")};
    pam_desktop_share_request file = {pgtk_str_from(""), pgtk_str_from(""), {one, 1}};
    /* Without a tool that attaches files there is no e-mail entry. */
    check_ids(&file, false, "copy-files - open folder");
    check_ids(&file, true, "copy-files mail - open folder");
    pam_desktop_str two[2] = {pgtk_str_from("/tmp/a.pdf"), pgtk_str_from("/tmp/b.pdf")};
    pam_desktop_share_request both = {pgtk_str_from("Two reports"), pgtk_str_from(""), {two, 2}};
    check_ids(&both, true, "copy-text copy-files mail - folder");
    pam_desktop_share_request empty = {pgtk_str_from(""), pgtk_str_from(""), {NULL, 0}};
    check_ids(&empty, true, "");
}

void test_system_reads_the_color_scheme_whatever_its_nesting(void)
{
    /* `ReadOne` answers `(v)`, `Read` answers `(v)` holding another variant. */
    GVariant *inner = g_variant_new_variant(g_variant_new_uint32(1));
    GVariant *one = g_variant_new_tuple(&inner, 1);
    uint32_t number = 0;
    CHECK(pgtk_unwrap_number(one, &number) && number == 1);
    GVariant *deep = g_variant_new_variant(g_variant_new_variant(g_variant_new_uint32(2)));
    GVariant *nested = g_variant_new_tuple(&deep, 1);
    CHECK(pgtk_unwrap_number(nested, &number) && number == 2);
    CHECK(!pgtk_unwrap_number(g_variant_new_string("dark"), &number));
    CHECK(pgtk_scheme_is_dark(1) == 1);
    CHECK(pgtk_scheme_is_dark(2) == 0);
    CHECK(pgtk_scheme_is_dark(0) == PAM_DESKTOP_UNSET);
}

static void check_trigger(pam_desktop_accelerator accelerator, const char *expected)
{
    char *trigger = pgtk_portal_trigger(&accelerator);
    CHECK_MSG(trigger && strcmp(trigger, expected) == 0, "%s vs %s", trigger ? trigger : "(none)", expected);
    g_free(trigger);
}

void test_hotkeys_keys_map_to_keysyms_and_portal_triggers(void)
{
    CHECK(pgtk_keysym("a") == 0x61);
    CHECK(pgtk_keysym("F5") == 0xFFC2);
    CHECK(pgtk_keysym(" ") == 0x20);
    CHECK(pgtk_keysym("ArrowUp") == 0xFF52);
    CHECK(pgtk_keysym("Unknown") == 0);
    /* Accelerator::parse("Ctrl+Shift+K") and ("Super+Space") of the core. */
    pam_desktop_accelerator control = {{.shift = true, .control = true}, pgtk_str_from("k")};
    check_trigger(control, "CTRL+SHIFT+k");
    pam_desktop_accelerator space = {{.meta = true}, pgtk_str_from(" ")};
    check_trigger(space, "LOGO+space");
}
