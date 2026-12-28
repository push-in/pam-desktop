/* C ports of the #[cfg(test)] tests of backdrop.rs, canvas_path.rs,
 * drawing.rs, webview.rs, images.rs and media.rs. */
#include <stdio.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "pd_backdrop.h"
#include "pd_backend_helpers.h"
#include "pd_drawing.h"
#include "pd_images.h"
#include "pd_media.h"
#include "pd_webview.h"
#include "harness.h"
#include "test.h"

/* ---- backdrop.rs ------------------------------------------------------------------------ */

static uint8_t *gray(size_t width, size_t height, int mode) {
    uint8_t *pixels = malloc(width * height * 4);
    for (size_t y = 0; y < height; y++) {
        for (size_t x = 0; x < width; x++) {
            uint8_t v = mode == 0 ? 255 : mode == 1 ? (x < 600 ? 255 : 0) : 0;
            uint8_t *p = &pixels[(y * width + x) * 4];
            p[0] = p[1] = p[2] = v;
            p[3] = 255;
        }
    }
    return pixels;
}

static pd_backdrop_box dialog_shadow(void) {
    pd_backdrop_box b;
    memset(&b, 0, sizeof b);
    b.rect = pd_rect_new(300.0f, 200.0f, 600.0f, 300.0f);
    b.radii = pd_radii_all(8.0f);
    b.has_shadow = true;
    b.shadow.offset = pd_point_new(0.0f, 24.0f);
    b.shadow.blur = 64.0f;
    b.shadow.color = (pd_color){0, 0, 0, 173};
    return b;
}

static void test_shadows_match_electron(void) {
    size_t width = 1200, height = 800;
    uint8_t *pixels = gray(width, height, 0);
    pd_backdrop_box box = dialog_shadow();
    pd_backdrop_composite(pixels, width * height * 4, width, height, width * 4, 0.0f, NULL, &box, 1, 1.0f);
    static const uint8_t row[30] = {225, 224, 222, 220, 219, 217, 216, 214, 212, 210, 208, 207, 205, 203, 201,
                                    199, 197, 195, 193, 191, 189, 187, 185, 183, 180, 178, 176, 174, 172, 170};
    for (size_t x = 270; x < 300; x++) {
        CHECK(pixels[(374 * width + x) * 4] == row[x - 270]);
    }
    static const uint8_t column[16] = {170, 172, 174, 176, 178, 180, 183, 185,
                                       187, 189, 191, 193, 195, 197, 199, 201};
    for (size_t y = 524; y < 540; y++) {
        CHECK(pixels[(y * width + 600) * 4] == column[y - 524]);
    }
    free(pixels);
}

static void test_box_sizes_follow_skia(void) {
    size_t sizes[3];
    CHECK(pd_backdrop_box_sizes(8.0f, sizes) == 3 && sizes[0] == 15 && sizes[1] == 15 && sizes[2] == 15);
    CHECK(pd_backdrop_box_sizes(3.0f, sizes) == 3 && sizes[0] == 6 && sizes[1] == 6 && sizes[2] == 7);
    CHECK(pd_backdrop_box_sizes(0.5f, sizes) == 0);
}

static void test_blur_matches_electron(void) {
    size_t width = 1200, height = 800;
    uint8_t *pixels = gray(width, height, 1);
    pd_backdrop_composite(pixels, width * height * 4, width, height, width * 4, 8.0f, NULL, NULL, 0, 1.0f);
    static const uint8_t row[20] = {227, 221, 213, 204, 194, 183, 171, 159, 147, 134,
                                    121, 108, 96,  84,  72,  61,  51,  42,  34,  28};
    for (size_t x = 590; x < 610; x++) {
        CHECK(pixels[(150 * width + x) * 4] == row[x - 590]);
    }
    static const uint8_t top[6] = {64, 70, 75, 81, 87, 92};
    static const uint8_t left[6] = {240, 238, 238, 236, 235, 233};
    for (size_t y = 0; y < 6; y++) {
        CHECK(pixels[(y * width + 600) * 4] == top[y]);
        CHECK(pixels[(y * width + 590) * 4] == left[y]);
    }
    free(pixels);
}

static void test_stacked_masks_match_electron(void) {
    pd_color fill = {2, 6, 24, 179};
    uint8_t *pixels = gray(64, 64, 2);
    for (int i = 0; i < 3; i++) {
        pd_backdrop_composite(pixels, 64 * 64 * 4, 64, 64, 64 * 4, 8.0f, &fill, NULL, 0, 1.0f);
    }
    const uint8_t *p = &pixels[(32 * 64 + 32) * 4];
    CHECK(p[0] == 1 && p[1] == 5 && p[2] == 23);
    pd_color over = pd_backdrop_skia_over(fill, (pd_color){255, 255, 255, 255});
    CHECK(over.r == 77 && over.g == 80 && over.b == 93 && over.a == 255);
    /* The ABI adapter gives the same pixels. */
    uint8_t *again = gray(64, 64, 2);
    pam_desktop_color abi_fill = {2, 6, 24, 179};
    for (int i = 0; i < 3; i++) {
        pam_desktop_backdrop_composite(again, 64, 64, 64 * 4, 8.0f, &abi_fill, NULL, 0, 1.0f);
    }
    CHECK(memcmp(pixels, again, 64 * 64 * 4) == 0);
    free(again);
    free(pixels);
}

/* ---- canvas_path.rs ----------------------------------------------------------------------- */

static void test_paths_decode_curves_and_reject_malformed(void) {
    pam_desktop_path_segment *segments;
    size_t count;
    CHECK(pd_canvas_path_parse(pd_str_c("M0 0 Q3 3 6 0 Z"), &segments, &count));
    if (count == 3) {
        CHECK(segments[0].kind == PAM_DESKTOP_SEGMENT_MOVE && segments[0].points[0].x == 0.0f &&
              segments[0].points[0].y == 0.0f);
        CHECK(segments[1].kind == PAM_DESKTOP_SEGMENT_CUBIC && segments[1].points[0].x == 2.0f &&
              segments[1].points[0].y == 2.0f && segments[1].points[1].x == 4.0f &&
              segments[1].points[1].y == 2.0f && segments[1].points[2].x == 6.0f &&
              segments[1].points[2].y == 0.0f);
        CHECK(segments[2].kind == PAM_DESKTOP_SEGMENT_CLOSE);
    } else {
        CHECK(count == 3);
    }
    free(segments);
    static const char *invalid[] = {"", "L1 2", "M1", "M0 0 C1 2", "M0 0 LNaN 1", "M1e99 2", "M0 0 A1 2"};
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; i++) {
        CHECK(!pd_canvas_path_parse(pd_str_c(invalid[i]), &segments, &count));
    }
}

/* ---- drawing.rs ------------------------------------------------------------------------------ */

static void test_canvas_bitmaps_paint_into_the_snapped_box(void) {
    pd_size size;
    float sx, sy;
    pd_drawing_bitmap_space(pd_rect_new(243.0f, 705.6719f, 439.0f, 220.7969f), 1.0f, &size, &sx, &sy);
    CHECK(size.width == 439.0f && size.height == 220.0f && sx == 1.0f && sy == 1.0f);
    pd_drawing_bitmap_space(pd_rect_new(243.0f, 377.0625f, 920.0f, 236.7969f), 1.0f, &size, &sx, &sy);
    CHECK(size.height == 236.0f);
    CHECK(fabsf(sy - 237.0f / 236.0f) < 1e-6f);
    pd_drawing_bitmap_space(pd_rect_new(0.0f, 0.0f, 10.0f, 236.8f), 2.0f, &size, &sx, &sy);
    CHECK(size.height == 236.5f);
}

static bool color_is(pam_desktop_color c, uint32_t argb) {
    return c.a == (uint8_t)(argb >> 24) && c.r == (uint8_t)(argb >> 16) && c.g == (uint8_t)(argb >> 8) &&
           c.b == (uint8_t)argb;
}

static void test_canvas_commands_decode_the_four_primitives(void) {
    pd_draw_list list = pd_parse_canvas(pd_str_c(
        "[{\"kind\":1,\"x\":1,\"y\":2,\"width\":3,\"height\":4,\"color\":4278190335},\n"
        " {\"kind\":2,\"x\":0,\"y\":0,\"width\":10,\"height\":4,\"radius\":9,\"color\":4294901760},\n"
        " {\"kind\":3,\"centerX\":5,\"centerY\":6,\"radius\":-2,\"color\":1},\n"
        " {\"kind\":4,\"startX\":1,\"startY\":1,\"endX\":9,\"endY\":1,\"width\":2,\"color\":4294967295},\n"
        " {\"kind\":9}, 7, {\"kind\":1,\"x\":0,\"y\":0,\"width\":-1,\"height\":4}]"));
    CHECK(list.len == 4);
    if (list.len == 4) {
        const pam_desktop_draw_command *c = list.items;
        CHECK(c[0].kind == PAM_DESKTOP_DRAW_RECT && c[0].u.rect.rect.x == 1.0f && c[0].u.rect.rect.y == 2.0f &&
              c[0].u.rect.rect.width == 3.0f && c[0].u.rect.rect.height == 4.0f && c[0].u.rect.radius == 0.0f &&
              color_is(c[0].u.rect.color, 0xFF0000FFu));
        CHECK(c[1].kind == PAM_DESKTOP_DRAW_RECT && c[1].u.rect.rect.width == 10.0f && c[1].u.rect.radius == 2.0f &&
              color_is(c[1].u.rect.color, 0xFFFF0000u));
        CHECK(c[2].kind == PAM_DESKTOP_DRAW_CIRCLE && c[2].u.circle.center.x == 5.0f &&
              c[2].u.circle.center.y == 6.0f && c[2].u.circle.radius == 0.0f && color_is(c[2].u.circle.color, 1));
        CHECK(c[3].kind == PAM_DESKTOP_DRAW_LINE && c[3].u.line.from.x == 1.0f && c[3].u.line.to.x == 9.0f &&
              c[3].u.line.width == 2.0f && color_is(c[3].u.line.color, 0xFFFFFFFFu));
    }
    pd_draw_list_free(&list);
    list = pd_parse_canvas(pd_str_c("{}"));
    CHECK(list.len == 0);
    pd_draw_list_free(&list);
    list = pd_parse_canvas(pd_str_c("not json"));
    CHECK(list.len == 0);
    pd_draw_list_free(&list);
}

static void test_stroke_documents_round_trip(void) {
    pd_string encoded = {NULL, 0, 0};
    pd_drawing_normalize_strokes(
        pd_str_c("{\"strokes\":[{\"mode\":2,\"points\":[0.25,0.5,2,-1,0.1],\"width\":4.9E-4,\"color\":4278255360},"
                 "{\"points\":[\"x\",1]},{\"points\":[]}],\"version\":1}"),
        &encoded);
    static const char expected[] =
        "{\"version\":1,\"strokes\":[{\"color\":4278255360,\"width\":0.0005,\"mode\":2,\"points\":[0.25,0.5,1,0]}]}";
    CHECK(pd_str_eq_c(pd_string_view(&encoded), expected));
    pd_string again = {NULL, 0, 0};
    pd_drawing_normalize_strokes(pd_string_view(&encoded), &again);
    CHECK(pd_str_eq_c(pd_string_view(&again), expected));
    pd_drawing_normalize_strokes(pd_str_c(""), &again);
    CHECK(pd_str_eq_c(pd_string_view(&again), "{\"version\":1,\"strokes\":[]}"));
    pd_string_free(&again);
    pd_string_free(&encoded);
}

static bool rect_is(pd_rect r, float x, float y, float w, float h) {
    return r.x == x && r.y == y && r.width == w && r.height == h;
}

static void test_the_content_rectangle_fits_the_image(void) {
    CHECK(rect_is(pd_drawing_content_rect(pd_size_new(200.0f, 100.0f), true, pd_size_new(50.0f, 50.0f)), 50.0f, 0.0f,
                  100.0f, 100.0f));
    CHECK(rect_is(pd_drawing_content_rect(pd_size_new(200.0f, 100.0f), false, pd_size_new(0.0f, 0.0f)), 0.0f, 0.0f,
                  200.0f, 100.0f));
    CHECK(rect_is(pd_drawing_content_rect(pd_size_new(100.0f, 100.0f), true, pd_size_new(0.0f, 10.0f)), 0.0f, 0.0f,
                  100.0f, 100.0f));
}

/* ---- webview.rs ------------------------------------------------------------------------------ */

static bool host_is(const char *url, const char *expected) {
    pd_string host = {NULL, 0, 0};
    bool some = pd_webview_host_of(pd_str_c(url), &host);
    bool ok = expected ? some && pd_str_eq_c(pd_string_view(&host), expected) : !some;
    pd_string_free(&host);
    return ok;
}

static void test_hosts_are_extracted_without_credentials_or_port(void) {
    CHECK(host_is("https://Example.com/path", "example.com"));
    CHECK(host_is("https://user:pass@example.com:8443/x?y#z", "example.com"));
    CHECK(host_is("http://[::1]:8080/", "::1"));
    CHECK(host_is("mailto:someone@example.com", NULL));
    CHECK(host_is("https:///nohost", NULL));
}

static void test_the_allow_list_matches_hosts_exactly(void) {
    pd_str hosts[1] = {pd_str_c("example.com")};
    CHECK(pd_webview_navigation_allowed(NULL, 0, pd_str_c("https://anything.test/")));
    CHECK(pd_webview_navigation_allowed(hosts, 1, pd_str_c("https://example.com/page")));
    CHECK(pd_webview_navigation_allowed(hosts, 1, pd_str_c("about:blank")));
    CHECK(pd_webview_navigation_allowed(hosts, 1, pd_str_c("data:text/html,hi")));
    CHECK(!pd_webview_navigation_allowed(hosts, 1, pd_str_c("https://sub.example.com/")));
    CHECK(!pd_webview_navigation_allowed(hosts, 1, pd_str_c("https://evil.test/?example.com")));
    CHECK(!pd_webview_navigation_allowed(hosts, 1, pd_str_c("mailto:a@example.com")));
    /* Only a web page has a host: the same host after another scheme's
     * "://" (a file share, an app's protocol handler) does not pass. */
    CHECK(pd_webview_navigation_allowed(hosts, 1, pd_str_c("HTTPS://example.com/x")));
    CHECK(!pd_webview_navigation_allowed(hosts, 1, pd_str_c("file://example.com/x")));
    CHECK(!pd_webview_navigation_allowed(hosts, 1, pd_str_c("foo://example.com/x")));
    CHECK(!pd_webview_navigation_allowed(hosts, 1, pd_str_c("search-ms://example.com/")));
    CHECK(!pd_webview_navigation_allowed(hosts, 1, pd_str_c("ftp://example.com/")));
    /* A blob: URL passes as the page that made it. */
    CHECK(pd_webview_navigation_allowed(hosts, 1, pd_str_c("blob:https://example.com/7f3c")));
    CHECK(!pd_webview_navigation_allowed(hosts, 1, pd_str_c("blob:https://evil.test/7f3c")));
    CHECK(!pd_webview_navigation_allowed(hosts, 1, pd_str_c("blob:null/7f3c")));
    CHECK(!pd_webview_navigation_allowed(hosts, 1, pd_str_c("blob:file://example.com/x")));
    pd_string message = {NULL, 0, 0};
    pd_webview_blocked_message(pd_str_c("https://evil.test/x"), &message);
    CHECK(pd_str_eq_c(pd_string_view(&message), "WebView blocked navigation to evil.test"));
    message.len = 0;
    pd_webview_blocked_message(pd_str_c("javascript:void(0)"), &message);
    CHECK(pd_str_eq_c(pd_string_view(&message), "WebView blocked navigation to unknown host"));
    pd_string_free(&message);
    /* The ABI adapter of the GTK backend. */
    pam_desktop_str abi_hosts[1] = {{"example.com", 11}};
    pam_desktop_str_list list = {abi_hosts, 1};
    CHECK(pam_desktop_webview_navigation_allowed(&list, "  https://EXAMPLE.com/ "));
    CHECK(!pam_desktop_webview_navigation_allowed(&list, "https://evil.test/"));
    CHECK(strcmp(PAM_DESKTOP_WEBVIEW_BRIDGE_SCRIPT, PD_WEBVIEW_BRIDGE_SCRIPT) == 0);
}

static bool origin_is(const char *url, const char *expected) {
    pd_string origin = {NULL, 0, 0};
    pd_webview_origin_of(pd_str_c(url), &origin);
    bool ok = pd_str_eq_c(pd_string_view(&origin), expected);
    pd_string_free(&origin);
    return ok;
}

static void test_a_page_origin_is_serialized_as_on_mobile(void) {
    CHECK(origin_is("https://Example.com/path?q#f", "https://example.com"));
    CHECK(origin_is("https://user:pa:ss@example.com:443/x", "https://example.com"));
    CHECK(origin_is("http://example.com:80/", "http://example.com"));
    CHECK(origin_is("http://10.0.2.2:8000/app", "http://10.0.2.2:8000"));
    CHECK(origin_is("HTTPS://example.com:8443", "https://example.com:8443"));
    CHECK(origin_is("http://[::1]:8080/", "http://[::1]:8080"));
    CHECK(origin_is("https://[::1]/", "https://[::1]"));
    CHECK(origin_is("about:blank", "null"));
    CHECK(origin_is("data:text/html,<p>hi", "null"));
    CHECK(origin_is("file:///home/a/index.html", "null"));
    CHECK(origin_is("ftp://example.com/", "null"));
    CHECK(origin_is("https:///nohost", "null"));
    CHECK(origin_is("https://example.com:99999/", "null"));
    CHECK(origin_is("https://example.com:8x/", "null"));
    CHECK(origin_is("", "null"));
}

static void test_only_pages_of_allowed_hosts_post_messages(void) {
    pd_str hosts[1] = {pd_str_c("example.com")};
    CHECK(pd_webview_message_allowed(NULL, 0, pd_str_c("https://anything.test/"), false));
    CHECK(pd_webview_message_allowed(NULL, 0, pd_str_c("data:text/html,x"), false));
    CHECK(pd_webview_message_allowed(hosts, 1, pd_str_c("https://example.com:8443/a"), false));
    CHECK(!pd_webview_message_allowed(hosts, 1, pd_str_c("https://evil.test/?example.com"), false));
    CHECK(!pd_webview_message_allowed(hosts, 1, pd_str_c("https://sub.example.com/"), true));
    /* An opaque origin is the app's own inline HTML, not a page a site opened. */
    CHECK(pd_webview_message_allowed(hosts, 1, pd_str_c("about:blank"), true));
    CHECK(!pd_webview_message_allowed(hosts, 1, pd_str_c("about:blank"), false));
    CHECK(!pd_webview_message_allowed(hosts, 1, pd_str_c("data:text/html,x"), false));
    /* A view that starts on inline HTML may navigate to a listed site, which
     * opens a page with an opaque origin: that page is not the inline one. */
    CHECK(!pd_webview_message_allowed(hosts, 1, pd_str_c("blob:https://example.com/7f3c"), true));
    CHECK(!pd_webview_message_allowed(hosts, 1, pd_str_c("data:text/html,x"), true));
    CHECK(!pd_webview_message_allowed(hosts, 1, pd_str_c("about:srcdoc"), true));
    CHECK(!pd_webview_message_allowed(hosts, 1, pd_str_c("file:///tmp/x.html"), true));
    CHECK(pd_webview_message_allowed(hosts, 1, pd_str_c(" ABOUT:BLANK#top "), true));
    CHECK(pd_webview_message_allowed(hosts, 1, pd_str_c("about:blank?x"), true));
    CHECK(!pd_webview_message_allowed(hosts, 1, pd_str_c("about:blankx"), true));
}

static void test_the_inline_page_is_about_blank(void) {
    CHECK(pd_webview_inline_page(pd_str_c("about:blank")));
    CHECK(pd_webview_inline_page(pd_str_c("About:Blank")));
    CHECK(pd_webview_inline_page(pd_str_c("about:blank#a")));
    CHECK(!pd_webview_inline_page(pd_str_c("about:blan")));
    CHECK(!pd_webview_inline_page(pd_str_c("about:blank/x")));
    CHECK(!pd_webview_inline_page(pd_str_c("blob:null/about:blank")));
    CHECK(!pd_webview_inline_page(pd_str_c("")));
}

/* The backends ask before running the app's injected script: only a page
 * that may post gets it, the rule of pd_webview_message_allowed. */
static void test_the_injected_script_runs_only_on_covered_pages(void) {
    pam_desktop_str abi_hosts[1] = {{"localhost", 9}};
    pam_desktop_str_list list = {abi_hosts, 1};
    pam_desktop_str_list none = {NULL, 0};
    CHECK(pam_desktop_webview_page_covered(&none, "https://anything.test/", false));
    CHECK(pam_desktop_webview_page_covered(&none, "blob:http://localhost:8765/7f3c", false));
    CHECK(pam_desktop_webview_page_covered(&list, "http://LOCALHOST:8765/page.html", false));
    CHECK(!pam_desktop_webview_page_covered(&list, "http://127.0.0.1:8765/page.html", false));
    /* A page a listed site opened has an opaque origin: not the app's content. */
    CHECK(!pam_desktop_webview_page_covered(&list, "blob:http://localhost:8765/7f3c", false));
    CHECK(!pam_desktop_webview_page_covered(&list, "data:text/html,x", false));
    CHECK(!pam_desktop_webview_page_covered(&list, "about:blank", false));
    /* The app's own inline HTML is covered, even with allowed hosts. */
    CHECK(pam_desktop_webview_page_covered(&list, "about:blank", true));
    CHECK(!pam_desktop_webview_page_covered(&list, "http://127.0.0.1/", true));
    /* Inline HTML that navigated to a listed site: the blob: or data: page
     * the site opens is not the inline document. */
    CHECK(!pam_desktop_webview_page_covered(&list, "blob:http://localhost:8765/45249dcc", true));
    CHECK(!pam_desktop_webview_page_covered(&list, "data:text/html,x", true));
    CHECK(pam_desktop_webview_page_covered(&list, "http://localhost:8765/blob.html", true));
}

/* The WebViews controller over one web view node: what PHP's onMessage and
 * onError receive for a message the backend reports from the main frame. */
typedef struct web_harness {
    harness h;
    pd_controller *views;
} web_harness;

static void web_harness_init(web_harness *w, const char *source, const char *hosts) {
    tree_node nodes[2] = {
        {1, 0, PD_KIND_COLUMN, {0}, {0, 0, 400, 300}},
        {2, 1, PD_KIND_WEB_VIEW, {0}, {0, 0, 400, 300}},
    };
    pm_str(&nodes[1].props, PD_KEY_WEB_VIEW_SOURCE, source);
    if (hosts) {
        pm_str(&nodes[1].props, PD_KEY_WEB_VIEW_ALLOWED_HOSTS, hosts);
    }
    pm_bool(&nodes[1].props, PD_KEY_ON_WEB_VIEW_MESSAGE, true);
    pm_bool(&nodes[1].props, PD_KEY_ON_WEB_VIEW_ERROR, true);
    harness_init(&w->h, nodes, 2);
    w->views = pd_web_views_new(NULL);
    SETTLE(&w->h, pd_web_views_on_change, w->views);
    pd_ctx ctx = harness_ctx(&w->h);
    pd_web_views_after_commit(w->views, &ctx);
    pd_out_events_clear(&w->h.events);
}

static void web_harness_free(web_harness *w) {
    pd_web_views_free(w->views);
    harness_free(&w->h);
}

static void web_post(web_harness *w, const char *message, size_t length, const char *url) {
    pam_desktop_web_view_event event;
    memset(&event, 0, sizeof event);
    event.kind = PAM_DESKTOP_WEB_VIEW_MESSAGE;
    event.message.ptr = message;
    event.message.len = length;
    event.url.ptr = url;
    event.url.len = strlen(url);
    pd_ctx ctx = harness_ctx(&w->h);
    pd_web_views_on_event(w->views, &ctx, 2, &event);
}

/* The last event is `kind` with `key` = `expected`. */
static bool web_emitted(const web_harness *w, uint16_t kind, const char *key, const char *expected) {
    if (w->h.events.len == 0) {
        return false;
    }
    const pd_out_event *last = &w->h.events.items[w->h.events.len - 1];
    pd_wiremap map = {0};
    if (last->kind != kind || pd_wiremap_decode(last->payload, last->payload_len, &map) != PD_WIREMAP_OK) {
        return false;
    }
    pd_str text = {0};
    bool ok = pd_wiremap_text(&map, key, &text) && pd_str_eq_c(text, expected);
    pd_wiremap_free(&map);
    return ok;
}

static void test_on_message_receives_the_origin_not_the_url(void) {
    web_harness w;
    web_harness_init(&w, "http://10.0.2.2:8000/app", NULL);
    web_post(&w, "hello", 5, "http://10.0.2.2:8000/app/page?token=secret#x");
    CHECK(w.h.events.len == 1);
    CHECK(web_emitted(&w, PD_EVENT_WEBVIEW_MESSAGE, "message", "hello"));
    CHECK(web_emitted(&w, PD_EVENT_WEBVIEW_MESSAGE, "url", "http://10.0.2.2:8000"));
    web_post(&w, "x", 1, "https://example.com:443/");
    CHECK(web_emitted(&w, PD_EVENT_WEBVIEW_MESSAGE, "url", "https://example.com"));
    web_harness_free(&w);

    web_harness_init(&w, "<p>inline</p>", NULL);
    web_post(&w, "hi", 2, "about:blank");
    CHECK(web_emitted(&w, PD_EVENT_WEBVIEW_MESSAGE, "url", "null"));
    web_harness_free(&w);
}

static void test_with_allowed_hosts_only_their_pages_post(void) {
    web_harness w;
    web_harness_init(&w, "https://example.com/", "Example.com\nother.test");
    web_post(&w, "ok", 2, "https://example.com/a");
    CHECK(w.h.events.len == 1 && web_emitted(&w, PD_EVENT_WEBVIEW_MESSAGE, "url", "https://example.com"));
    web_post(&w, "evil", 4, "https://evil.test/");
    web_post(&w, "opened", 6, "data:text/html,<script>post()</script>");
    web_post(&w, "blank", 5, "about:blank");
    CHECK(w.h.events.len == 1);
    web_harness_free(&w);

    /* Inline HTML is the app's own page: it posts with the opaque origin. */
    web_harness_init(&w, "<p>inline</p>", "example.com");
    web_post(&w, "inline", 6, "about:blank");
    CHECK(w.h.events.len == 1 && web_emitted(&w, PD_EVENT_WEBVIEW_MESSAGE, "url", "null"));
    web_harness_free(&w);
}

/* A page message of `count` copies of `unit`, posted from `url`. */
static void web_post_repeated(web_harness *w, const char *unit, size_t count, const char *url) {
    size_t width = strlen(unit), length = width * count;
    char *message = pd_xmalloc(length ? length : 1);
    for (size_t i = 0; i < count; i++) {
        memcpy(message + i * width, unit, width);
    }
    web_post(w, message, length, url);
    free(message);
}

/* The bound is PHP's Wire::decodeMap one: 1 MiB of the encoded map, in
 * bytes. The map is a u16 count, then per entry a u16 key length, the key,
 * a tag byte and a u32 text length: 26 bytes plus the origin around the
 * message. */
static void test_the_message_payload_is_bounded_in_bytes_of_the_map(void) {
    CHECK(PD_MAX_WIRE_MAP_BYTES == 1048576);
    const char *origin = "https://example.com";
    size_t fits = PD_MAX_WIRE_MAP_BYTES - 26 - strlen(origin);
    char *big = pd_xmalloc(fits + 1);
    memset(big, 'a', fits + 1);
    size_t len = 0;
    uint8_t *payload = pd_webview_message_payload((pd_str){big, fits}, pd_str_c(origin), &len);
    CHECK(payload && len == PD_MAX_WIRE_MAP_BYTES);
    pd_wiremap map = {0};
    pd_str text = {0};
    CHECK(payload && pd_wiremap_decode(payload, len, &map) == PD_WIREMAP_OK);
    CHECK(pd_wiremap_text(&map, "message", &text) && text.len == fits);
    CHECK(pd_wiremap_text(&map, "url", &text) && pd_str_eq_c(text, origin));
    pd_wiremap_free(&map);
    free(payload);

    len = 7;
    CHECK(pd_webview_message_payload((pd_str){big, fits + 1}, pd_str_c(origin), &len) == NULL && len == 0);
    /* A longer origin leaves less room for the message. */
    CHECK(pd_webview_message_payload((pd_str){big, fits}, pd_str_c("https://example.com:8443"), &len) == NULL);
    free(big);
}

/* The QA's cases (push-in/pam-team#760): every message the host lets
 * through decodes in PHP, and the rest reach onError instead of being lost
 * in the worker. With the `https://example.com` origin, the room for the
 * message is 1048576 - 45 = 1048531 bytes, whatever the characters. */
static void test_a_message_over_the_limit_reaches_on_error(void) {
    const char *url = "https://example.com/";
    web_harness w;
    web_harness_init(&w, url, NULL);
    struct {
        const char *unit;
        size_t count;
        bool delivered;
    } cases[] = {
        {"a", 1048531, true},          /* ASCII, at the limit */
        {"a", 1048532, false},         /* one byte over */
        {"a", 1048576, false},         /* 1,048,576 characters: the old limit let it through */
        {"\xc3\xa9", 524265, true},   /* é: 1048530 bytes */
        {"\xc3\xa9", 600000, false},  /* é: 600,000 characters, 1.2 MB */
        {"\xf0\x9f\x98\x80", 262132, true},  /* emoji: 1048528 bytes */
        {"\xf0\x9f\x98\x80", 262133, false}, /* emoji: 1048532 bytes */
        {"\xf0\x9f\x98\x80", 300000, false}, /* emoji: 300,000 characters */
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        size_t before = w.h.events.len;
        web_post_repeated(&w, cases[i].unit, cases[i].count, url);
        CHECK(w.h.events.len == before + 1);
        if (cases[i].delivered) {
            const pd_out_event *last = &w.h.events.items[w.h.events.len - 1];
            CHECK(last->kind == PD_EVENT_WEBVIEW_MESSAGE && last->payload_len <= PD_MAX_WIRE_MAP_BYTES);
            CHECK(web_emitted(&w, PD_EVENT_WEBVIEW_MESSAGE, "url", "https://example.com"));
        } else {
            CHECK(web_emitted(&w, PD_EVENT_WEBVIEW_ERROR, "message", PD_WEBVIEW_MESSAGE_TOO_LARGE));
        }
    }
    CHECK(pd_str_eq_c(pd_str_c(PD_WEBVIEW_MESSAGE_TOO_LARGE),
                      "WebView dropped a page message larger than 1048576 bytes"));
    web_harness_free(&w);

    /* A page that may not post is not reported either. */
    web_harness_init(&w, url, "example.com");
    web_post_repeated(&w, "a", 1048576, "https://evil.test/");
    CHECK(w.h.events.len == 0);
    web_harness_free(&w);
}

/* ---- images.rs ------------------------------------------------------------------------------- */

static bool picks(const char *set, float scale, float width, const char *expected) {
    pd_str out;
    bool some = pd_images_pick_from_source_set(pd_str_c(set), scale, width, &out);
    return expected ? some && pd_str_eq_c(out, expected) : !some;
}

static void test_source_sets_pick_the_closest_candidate(void) {
    const char *set = "a.png 1x, b.png 2x, c.png 3x";
    CHECK(picks(set, 1.0f, 100.0f, "a.png"));
    CHECK(picks(set, 2.2f, 100.0f, "b.png"));
    CHECK(picks("s.png 320w, m.png 640w, l.png 1280w", 1.0f, 600.0f, "m.png"));
    CHECK(picks("plain.png, other", 1.0f, 100.0f, NULL));
    CHECK(picks("", 1.0f, 100.0f, NULL));
}

static bool data_bytes(const char *uri, const char *bytes, size_t len) {
    pd_image_location location = pd_images_data_uri(pd_str_c(uri));
    bool ok = location.kind == PD_IMAGE_LOCATION_BYTES && location.len == len && memcmp(location.bytes, bytes, len) == 0;
    pd_image_location_free(&location);
    return ok;
}

static bool data_invalid(const char *uri) {
    pd_image_location location = pd_images_data_uri(pd_str_c(uri));
    bool ok = location.kind == PD_IMAGE_LOCATION_INVALID;
    pd_image_location_free(&location);
    return ok;
}

static void test_data_uris_decode_base64_and_percent_forms(void) {
    CHECK(data_bytes("data:image/png;base64,AAEC", "\0\1\2", 3));
    CHECK(data_bytes("data:image/svg+xml,%3Csvg%3E", "<svg>", 5));
    CHECK(data_invalid("data:text/plain;base64,AAEC"));
    CHECK(data_invalid("data:image/png;base64"));
    CHECK(data_invalid("data:image/png;base64,"));
    /* base64 0.22 details: padding is trimmed, trailing bits and lone symbols fail. */
    CHECK(data_bytes("data:image/png;base64,AA==", "\0", 1));
    CHECK(data_invalid("data:image/png;base64,AB"));
    CHECK(data_invalid("data:image/png;base64,AAAAA"));
    CHECK(data_bytes("data:image/png,%+a", "\n", 1));
}

static bool asset_is(const char *relative, const char *expected) {
    char *path = pd_images_asset_path("/app", pd_str_c(relative));
    bool ok = expected ? path && strcmp(path, expected) == 0 : !path;
    free(path);
    return ok;
}

static void test_asset_paths_stay_inside_the_bundle(void) {
    CHECK(asset_is("assets/logo.png", "/app/assets/logo.png"));
    CHECK(asset_is("/assets/logo.png", "/app/assets/logo.png"));
    CHECK(asset_is("../secret", NULL));
    CHECK(asset_is("a//b", NULL));
    CHECK(asset_is("a/./b", NULL));
    CHECK(asset_is("a?b", NULL));
    CHECK(asset_is("C:/Windows/win.ini", NULL));
    CHECK(asset_is("", NULL));
}

static void test_decode_buckets_cover_the_box(void) {
    CHECK(pd_images_bucket_for(48.0f) == 128);
    CHECK(pd_images_bucket_for(128.0f) == 128);
    CHECK(pd_images_bucket_for(129.0f) == 256);
    CHECK(pd_images_bucket_for(2048.0f) == 2048);
    CHECK(pd_images_bucket_for(4000.0f) == 0);
}

/* ---- media.rs ------------------------------------------------------------------------------- */

static bool clock_is(double seconds, const char *expected) {
    pd_string out = {NULL, 0, 0};
    pd_media_format_clock(seconds, &out);
    bool ok = pd_str_eq_c(pd_string_view(&out), expected);
    pd_string_free(&out);
    return ok;
}

static void test_clocks_use_minutes_and_hours(void) {
    CHECK(clock_is(0.0, "0:00"));
    CHECK(clock_is(65.9, "1:05"));
    CHECK(clock_is(3725.0, "1:02:05"));
    CHECK(clock_is(NAN, "0:00"));
    CHECK(clock_is(-3.0, "0:00"));
}

static char *temp_path(const char *prefix) {
    char id[37];
    pd_uuid(id);
    const char *dir = getenv("TMPDIR");
    size_t len = strlen(dir ? dir : "/tmp") + strlen(prefix) + 40;
    char *path = malloc(len);
    snprintf(path, len, "%s/%s%s", dir ? dir : "/tmp", prefix, id);
    return path;
}

static void write_file(const char *path, const void *bytes, size_t len) {
    FILE *f = fopen(path, "wb");
    if (f) {
        fwrite(bytes, 1, len, f);
        fclose(f);
    }
}

static void test_files_are_hashed_in_chunks(void) {
    char *path = temp_path("pam-media-hash-");
    write_file(path, "abc", 3);
    char hex[65];
    CHECK(pd_media_file_sha256(path, hex) &&
          strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
    unlink(path);
    CHECK(!pd_media_file_sha256(path, hex));
    free(path);
}

static void test_cache_files_are_named_by_the_identity(void) {
    char *path = pd_media_cache_file("/cache", pd_str_c("abc"));
    CHECK_STR(path, "/cache/ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad.media");
    free(path);
}

static bool exists(const char *root, const char *name) {
    char path[4096];
    snprintf(path, sizeof path, "%s/%s", root, name);
    struct stat st;
    return stat(path, &st) == 0;
}

static void test_trimming_spares_the_newest_and_pinned_files(void) {
    char *root = temp_path("pam-media-trim-");
    mkdir(root, 0777);
    static const char *names[3] = {"old", "pinned", "new"};
    static const int ages[3] = {300, 200, 0};
    uint8_t zeros[1024] = {0};
    struct timeval now;
    gettimeofday(&now, NULL);
    for (int i = 0; i < 3; i++) {
        char path[4096];
        snprintf(path, sizeof path, "%s/%s.media", root, names[i]);
        write_file(path, zeros, sizeof zeros);
        struct timeval times[2] = {now, now};
        times[1].tv_sec -= ages[i];
        utimes(path, times);
    }
    char pin[4096];
    snprintf(pin, sizeof pin, "%s/pinned.pin", root);
    write_file(pin, "", 0);
    pd_media_trim_cache(root, 1024);
    CHECK(exists(root, "new.media"));
    CHECK(exists(root, "pinned.media"));
    CHECK(!exists(root, "old.media"));
    static const char *left[4] = {"old.media", "pinned.media", "new.media", "pinned.pin"};
    for (int i = 0; i < 4; i++) {
        char path[4096];
        snprintf(path, sizeof path, "%s/%s", root, left[i]);
        unlink(path);
    }
    rmdir(root);
    free(root);
}

static void test_sha256_of_long_inputs(void) {
    /* FIPS 180-2 example: one million 'a'. */
    size_t len = 1000000;
    uint8_t *bytes = malloc(len);
    memset(bytes, 'a', len);
    char hex[65];
    pd_media_sha256_hex(bytes, len, hex);
    CHECK_STR(hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    pd_media_sha256_hex((const uint8_t *)"", 0, hex);
    CHECK_STR(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    free(bytes);
}

static void test_bound_clock_texts(void) {
    pd_string out = {NULL, 0, 0};
    pd_media_clock_text(3, 65.0, 3725.0, &out);
    CHECK(pd_str_eq_c(pd_string_view(&out), "1:05 / 1:02:05"));
    out.len = 0;
    pd_media_clock_text(2, 10.0, 70.5, &out);
    CHECK(pd_str_eq_c(pd_string_view(&out), "1:01"));
    out.len = 0;
    pd_media_clock_text(5, 10.0, 70.5, &out);
    CHECK(pd_str_eq_c(pd_string_view(&out), "61"));
    out.len = 0;
    pd_media_clock_text(4, 10.0, 70.5, &out);
    CHECK(pd_str_eq_c(pd_string_view(&out), "1:10"));
    pd_string_free(&out);
}

const pd_test pd_media_tests[] = {
    {"backdrop::shadows_match_electron", test_shadows_match_electron},
    {"backdrop::box_sizes_follow_skia", test_box_sizes_follow_skia},
    {"backdrop::blur_matches_electron", test_blur_matches_electron},
    {"backdrop::stacked_masks_match_electron", test_stacked_masks_match_electron},
    {"canvas_path::decodes_curves_and_rejects_malformed_or_unbounded_paths",
     test_paths_decode_curves_and_reject_malformed},
    {"drawing::canvas_bitmaps_paint_into_the_snapped_box_like_chromium", test_canvas_bitmaps_paint_into_the_snapped_box},
    {"drawing::canvas_commands_decode_the_four_primitives", test_canvas_commands_decode_the_four_primitives},
    {"drawing::stroke_documents_round_trip", test_stroke_documents_round_trip},
    {"drawing::the_content_rectangle_fits_the_image", test_the_content_rectangle_fits_the_image},
    {"webview::hosts_are_extracted_without_credentials_or_port", test_hosts_are_extracted_without_credentials_or_port},
    {"webview::the_allow_list_matches_hosts_exactly", test_the_allow_list_matches_hosts_exactly},
    {"webview::a_page_origin_is_serialized_as_on_mobile", test_a_page_origin_is_serialized_as_on_mobile},
    {"webview::only_pages_of_allowed_hosts_post_messages", test_only_pages_of_allowed_hosts_post_messages},
    {"webview::the_inline_page_is_about_blank", test_the_inline_page_is_about_blank},
    {"webview::the_injected_script_runs_only_on_covered_pages", test_the_injected_script_runs_only_on_covered_pages},
    {"webview::on_message_receives_the_origin_not_the_url", test_on_message_receives_the_origin_not_the_url},
    {"webview::with_allowed_hosts_only_their_pages_post", test_with_allowed_hosts_only_their_pages_post},
    {"webview::the_message_payload_is_bounded_in_bytes_of_the_map", test_the_message_payload_is_bounded_in_bytes_of_the_map},
    {"webview::a_message_over_the_limit_reaches_on_error", test_a_message_over_the_limit_reaches_on_error},
    {"images::source_sets_pick_the_closest_candidate", test_source_sets_pick_the_closest_candidate},
    {"images::data_uris_decode_base64_and_percent_forms", test_data_uris_decode_base64_and_percent_forms},
    {"images::asset_paths_stay_inside_the_bundle", test_asset_paths_stay_inside_the_bundle},
    {"images::decode_buckets_cover_the_box", test_decode_buckets_cover_the_box},
    {"media::clocks_use_minutes_and_hours", test_clocks_use_minutes_and_hours},
    {"media::files_are_hashed_in_chunks", test_files_are_hashed_in_chunks},
    {"media::cache_files_are_named_by_the_identity", test_cache_files_are_named_by_the_identity},
    {"media::trimming_spares_the_newest_and_pinned_files", test_trimming_spares_the_newest_and_pinned_files},
    {"media::sha256_of_long_inputs (C only)", test_sha256_of_long_inputs},
    {"media::bound_clock_texts (C only)", test_bound_clock_texts},
};
const size_t pd_media_test_count = sizeof pd_media_tests / sizeof *pd_media_tests;
