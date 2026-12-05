/* Toasts (toast.rs): one short message over the application, drawn as host
 * chrome. Two forms share the `toast.show` request: a plain capsule near the
 * bottom, and a card with a title, an accent strip and an optional icon at
 * the top or the bottom. Presses outside the toast reach the application. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "pd_chrome_controllers.h"
#include "pd_keys.h"

#define ENTER_MS 250
#define EXIT_MS 200
/* How far the toast travels while it fades. */
#define TRAVEL 24.0f

typedef struct toasts {
    bool has_root;
    pd_node_id root;
    bool from_top; /* slides in from above (top toasts) or from below */
    bool leaving;
    pd_node_id roots[1];
    size_t root_count;
} toasts;

static float clampf(float value, float minimum, float maximum) {
    if (value < minimum) {
        value = minimum;
    }
    if (value > maximum) {
        value = maximum;
    }
    return value;
}

static int64_t clampi(int64_t value, int64_t minimum, int64_t maximum) {
    return value < minimum ? minimum : value > maximum ? maximum : value;
}

static int64_t color_of(const pd_wiremap *request, const char *key, int64_t fallback) {
    int64_t value;
    return pd_wiremap_integer(request, key, &value) ? value : fallback;
}

static float length_of(const pd_wiremap *request, const char *key, float fallback, float minimum, float maximum) {
    double value;
    return clampf(pd_wiremap_number(request, key, &value) ? (float)value : fallback, minimum, maximum);
}

static bool flag_is_true(const pd_wiremap *request, const char *key) {
    bool value;
    return pd_wiremap_boolean(request, key, &value) && value;
}

static pd_str text_or_empty(const pd_wiremap *request, const char *key) {
    pd_str value;
    return pd_wiremap_text(request, key, &value) ? value : pd_str_make("", 0);
}

pd_controller *pd_toasts_new(const pd_controller_env *env) {
    (void)env;
    return (pd_controller *)pd_xcalloc(1, sizeof(toasts));
}

void pd_toasts_free(pd_controller *self) { free(self); }

const uint64_t *pd_toasts_roots(const pd_controller *self, size_t *count) {
    const toasts *t = (const toasts *)self;
    *count = t->root_count;
    return t->roots;
}

/* The plain form: a dark capsule above the bottom edge. */
static pd_node_id capsule(pd_builder *builder, const pd_wiremap *request, float window_width, float window_height) {
    pd_str message = text_or_empty(request, "message");
    pd_text_style style = pd_text_style_centered(pd_text_style_lines(pd_text_style_new(14.0f, 500, 0xFFFFFFFF), 3));
    float limit = fmaxf(window_width - 32.0f - 32.0f, 80.0f);
    float text_width = ceilf(fminf(pd_builder_text_width(builder, message, &style), limit));
    float text_height = pd_builder_text_height(builder, text_width, message, &style);
    float width = text_width + 32.0f, height = text_height + 18.0f;
    pd_rect frame = pd_rect_new((window_width - width) / 2.0f, window_height - 48.0f - height, width, height);
    pd_propmap props = {0};
    pd_props_put_int(&props, PD_KEY_BACKGROUND_COLOR, 0xD1000000);
    pd_props_put_float(&props, PD_KEY_BORDER_RADIUS, 18.0);
    pd_props_put_int(&props, PD_KEY_ACCESSIBILITY_ROLE, 7);
    pd_props_put_str(&props, PD_KEY_ACCESSIBILITY_LABEL, message);
    pd_props_put_int(&props, PD_KEY_ACCESSIBILITY_LIVE_REGION, 2);
    pd_node_id root = pd_builder_view(builder, 0, PD_KIND_VIEW, frame, &props, PD_TOAST_DISMISS);
    pd_builder_text(builder, root, frame.x + 16.0f, frame.y + 9.0f, text_width, message, &style);
    return root;
}

/* The card form: accent strip, optional icon, title and message. */
static pd_node_id card(pd_builder *builder, const pd_wiremap *request, float window_width, float window_height) {
    pd_str title = text_or_empty(request, "title");
    pd_str message = text_or_empty(request, "message");
    float accent_width = length_of(request, "accentWidth", 5.0f, 0.0f, 32.0f);
    float padding_x = length_of(request, "paddingHorizontal", 15.0f, 0.0f, 64.0f);
    float padding_y = length_of(request, "paddingVertical", 10.0f, 0.0f, 64.0f);
    float radius = length_of(request, "cornerRadius", 6.0f, 0.0f, 64.0f);
    float elevation = length_of(request, "elevation", 2.0f, 0.0f, 24.0f);
    pd_str family = text_or_empty(request, "fontFamily");
    int64_t title_color = color_of(request, "titleColor", 0xFF000000);
    int64_t title_lines;
    if (!pd_wiremap_integer(request, "titleLines", &title_lines)) {
        title_lines = 1;
    }
    pd_text_style title_style = pd_text_style_lines(
        pd_text_style_new(length_of(request, "titleSize", 12.0f, 1.0f, 96.0f), 700, title_color),
        clampi(title_lines, 1, 4));
    pd_text_style message_style = pd_text_style_lines(
        pd_text_style_new(length_of(request, "messageSize", 10.0f, 1.0f, 96.0f), 400,
                          color_of(request, "messageColor", 0xFF979797)),
        2);
    title_style.family = family;
    message_style.family = family;

    pd_str glyph, image;
    bool has_glyph = pd_wiremap_text(request, "iconGlyph", &glyph) && glyph.len > 0;
    bool has_image = pd_wiremap_text(request, "iconSource", &image) && image.len > 0;
    float icon_size = has_glyph || has_image ? length_of(request, "iconSize", 18.0f, 1.0f, 64.0f) : 0.0f;
    float icon_space = icon_size > 0.0f ? icon_size + 10.0f : 0.0f;

    float left = padding_x + accent_width;
    float chrome = left + icon_space + padding_x;
    float width = clampf(window_width - 32.0f, 120.0f, 340.0f);
    if (flag_is_true(request, "fitContent")) {
        float title_width = pd_builder_text_width(builder, title, &title_style);
        float message_width = message.len == 0 ? 0.0f : pd_builder_text_width(builder, message, &message_style);
        float content = fmaxf(title_width, message_width);
        width = fminf(ceilf(content) + chrome, fmaxf(window_width - 32.0f, 120.0f));
    }
    float text_width = fmaxf(width - chrome, 40.0f);
    float title_height = pd_builder_text_height(builder, text_width, title, &title_style);
    float message_height =
        message.len == 0 ? 0.0f : pd_builder_text_height(builder, text_width, message, &message_style) + 2.0f;
    float content_height = fmaxf(title_height + message_height, icon_size);
    float height = fmaxf(content_height + padding_y * 2.0f, length_of(request, "minHeight", 60.0f, 0.0f, 200.0f));
    float offset = length_of(request, "offset", 40.0f, 0.0f, 10000.0f);
    float top = flag_is_true(request, "bottom") ? window_height - offset - height : offset;
    pd_rect frame = pd_rect_new((window_width - width) / 2.0f, top, width, height);

    pd_string label = {0};
    pd_string_push_str(&label, title);
    if (message.len > 0) {
        pd_string_push(&label, ", ", 2);
        pd_string_push_str(&label, message);
    }
    pd_propmap props = {0};
    pd_props_put_int(&props, PD_KEY_BACKGROUND_COLOR, color_of(request, "backgroundColor", 0xFFFFFFFF));
    pd_props_put_float(&props, PD_KEY_BORDER_RADIUS, (double)radius);
    pd_props_put_int(&props, PD_KEY_OVERFLOW, 2);
    pd_props_put_int(&props, PD_KEY_ACCESSIBILITY_ROLE, 7);
    pd_props_put_str(&props, PD_KEY_ACCESSIBILITY_LABEL, pd_string_view(&label));
    pd_props_put_int(&props, PD_KEY_ACCESSIBILITY_LIVE_REGION, 2);
    pd_string_free(&label);
    if (elevation > 0.0f) {
        /* offset x, offset y, blur, spread, colour, inset. */
        pd_string shadow = {0};
        pd_string_push(&shadow, "[[0,", 4);
        pd_display_f32(&shadow, elevation);
        pd_string_push(&shadow, ",", 1);
        pd_display_f32(&shadow, elevation * 3.0f);
        char tail[32];
        snprintf(tail, sizeof tail, ",0,%u,0]]", 0x33000000u);
        pd_string_push(&shadow, tail, strlen(tail));
        pd_props_put_str(&props, PD_KEY_BOX_SHADOWS, pd_string_view(&shadow));
        pd_string_free(&shadow);
    }
    int64_t border_color;
    double border_width;
    if (pd_wiremap_integer(request, "borderColor", &border_color) &&
        pd_wiremap_number(request, "borderWidth", &border_width)) {
        pd_props_put_int(&props, PD_KEY_BORDER_COLOR, border_color);
        double clamped = border_width;
        if (clamped < 0.0) {
            clamped = 0.0;
        }
        if (clamped > 8.0) {
            clamped = 8.0;
        }
        pd_props_put_float(&props, PD_KEY_BORDER_WIDTH, clamped);
    }
    pd_node_id root = pd_builder_view(builder, 0, PD_KIND_VIEW, frame, &props, PD_TOAST_DISMISS);
    if (accent_width > 0.0f) {
        pd_propmap accent = {0};
        pd_props_put_int(&accent, PD_KEY_BACKGROUND_COLOR, color_of(request, "accentColor", 0xFF87CEFA));
        pd_props_put_int(&accent, PD_KEY_POINTER_EVENTS, 2);
        pd_builder_view(builder, root, PD_KIND_VIEW, pd_rect_new(frame.x, frame.y, accent_width, height), &accent, -1);
    }
    float center = frame.y + height / 2.0f;
    if (icon_size > 0.0f) {
        pd_rect icon_frame = pd_rect_new(frame.x + left, center - icon_size / 2.0f, icon_size, icon_size);
        pd_propmap icon = {0};
        if (has_glyph) {
            pd_props_put_str(&icon, PD_KEY_TEXT, glyph);
            pd_props_put_float(&icon, PD_KEY_FONT_SIZE, (double)icon_size);
            pd_props_put_int(&icon, PD_KEY_TEXT_COLOR, color_of(request, "iconColor", title_color));
            pd_props_put_int(&icon, PD_KEY_TEXT_ALIGN, 2);
            pd_props_put_int(&icon, PD_KEY_POINTER_EVENTS, 2);
            pd_str font;
            if (pd_wiremap_text(request, "iconFontFamily", &font) && font.len > 0) {
                pd_props_put_str(&icon, PD_KEY_FONT_FAMILY, font);
            }
            pd_builder_view(builder, root, PD_KIND_TEXT, icon_frame, &icon, -1);
        } else {
            pd_props_put_str(&icon, PD_KEY_SOURCE, image);
            pd_props_put_int(&icon, PD_KEY_IMAGE_FIT, 2);
            pd_props_put_int(&icon, PD_KEY_POINTER_EVENTS, 2);
            int64_t tint;
            if (pd_wiremap_integer(request, "iconColor", &tint)) {
                pd_props_put_int(&icon, PD_KEY_TINT_COLOR, tint);
            }
            pd_builder_view(builder, root, PD_KIND_IMAGE, icon_frame, &icon, -1);
        }
    }
    float text_x = frame.x + left + icon_space;
    float text_top = center - (title_height + message_height) / 2.0f;
    pd_builder_text(builder, root, text_x, text_top, text_width, title, &title_style);
    if (message.len > 0) {
        pd_builder_text(builder, root, text_x, text_top + title_height + 2.0f, text_width, message, &message_style);
    }
    return root;
}

/* Fade and slide for the animation progress (0 away, 1 in place). */
static void apply(const toasts *t, pd_ctx *ctx, float progress) {
    if (!t->has_root) {
        return;
    }
    float travel = (1.0f - progress) * TRAVEL * (t->from_top ? -1.0f : 1.0f);
    pd_layer_override value = PD_LAYER_OVERRIDE_NONE;
    if (!(progress >= 1.0f)) {
        value.opacity = clampf(progress, 0.0f, 1.0f);
        value.transform = pd_affine_translation(0.0f, travel);
        value.hidden = false;
    }
    pd_scene_set_layer_override(ctx->scene, t->root, PD_LAYER_SLOT_PRESENTER, value);
}

void pd_toasts_remove(pd_controller *self, pd_ctx *ctx) {
    toasts *t = (toasts *)self;
    pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_TOAST_DISMISS, 0));
    float ignored;
    pd_animator_cancel(ctx->animator, pd_owner_make(PD_OWNER_TOAST, 0, 0), ctx->now_ms, &ignored);
    if (t->has_root) {
        t->has_root = false;
        pd_scene_remove_synthetic(ctx->scene, t->root);
    }
    t->root_count = 0;
    t->leaving = false;
}

void pd_toasts_show(pd_controller *self, pd_ctx *ctx, pd_measure *measure, const struct pd_wiremap *request) {
    toasts *t = (toasts *)self;
    pd_toasts_remove(self, ctx);
    pam_desktop_size viewport = ctx->viewport;
    bool reduced_motion = ctx->reduced_motion;
    uint64_t now = ctx->now_ms;
    pd_builder builder;
    pd_builder_init(&builder, ctx, measure);
    pd_node_id root;
    uint64_t duration;
    pd_str title;
    if (pd_wiremap_text(request, "title", &title)) {
        t->from_top = !flag_is_true(request, "bottom");
        root = card(&builder, request, viewport.width, viewport.height);
        int64_t milliseconds;
        if (!pd_wiremap_integer(request, "durationMs", &milliseconds)) {
            milliseconds = 4000;
        }
        duration = (uint64_t)clampi(milliseconds, 500, 60000);
    } else {
        t->from_top = false;
        root = capsule(&builder, request, viewport.width, viewport.height);
        duration = flag_is_true(request, "long") ? 3500 : 2000;
    }
    t->has_root = true;
    t->root = root;
    t->roots[0] = root;
    t->root_count = 1;
    t->leaving = false;
    pd_timers_schedule(ctx->timers, pd_timer_make(PD_TIMER_TOAST_DISMISS, 0), now + duration);
    pd_owner owner = pd_owner_make(PD_OWNER_TOAST, 0, 0);
    if (reduced_motion) {
        float ignored;
        pd_animator_cancel(ctx->animator, owner, now, &ignored);
    } else {
        apply(t, ctx, 0.0f);
        pd_animator_start(ctx->animator, owner, 0.0f, 1.0f,
                          pd_curve_timing(ENTER_MS, pd_easing_simple(PD_EASING_OUT_CUBIC)), 0, now);
    }
}

bool pd_toasts_on_sample(pd_controller *self, pd_ctx *ctx, float value, bool finished) {
    toasts *t = (toasts *)self;
    apply(t, ctx, value);
    if (finished && t->leaving) {
        pd_toasts_remove(self, ctx);
        return true;
    }
    return false;
}

bool pd_toasts_dismiss(pd_controller *self, pd_ctx *ctx) {
    toasts *t = (toasts *)self;
    if (!t->has_root || t->leaving) {
        return false;
    }
    pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_TOAST_DISMISS, 0));
    if (ctx->reduced_motion) {
        pd_toasts_remove(self, ctx);
        return true;
    }
    t->leaving = true;
    pd_owner owner = pd_owner_make(PD_OWNER_TOAST, 0, 0);
    float from;
    if (!pd_animator_cancel(ctx->animator, owner, ctx->now_ms, &from)) {
        from = 1.0f;
    }
    pd_animator_start(ctx->animator, owner, from, 0.0f, pd_curve_timing(EXIT_MS, pd_easing_simple(PD_EASING_IN_CUBIC)),
                      0, ctx->now_ms);
    return false;
}
