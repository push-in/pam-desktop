/* Stage 5f parity, C side: replays `media` … `endmedia` scripts
 * (gen_media_cases.py) against the images, drawings, web view and media
 * controllers, and the `m*` function cases against their helpers, printing
 * what recorder/src/media.rs prints. #included by driver.c (it uses its
 * output and token helpers). */
#include "pd_animator.h"
#include "pd_runtime.h"
#include "pd_backdrop.h"
#include "pd_drawing.h"
#include "pd_images.h"
#include "pd_media.h"
#include "pd_webview.h"

static void m_str(pam_desktop_str s) { w_s(s.ptr ? s.ptr : "", s.ptr ? s.len : 0); }
static void m_point(pam_desktop_point p) {
    w_f(p.x);
    w_f(p.y);
}
static void m_color(pam_desktop_color c) {
    pd_color color = {c.r, c.g, c.b, c.a};
    w_c(color);
}
static void m_rect(pam_desktop_rect r) {
    w_f(r.x);
    w_f(r.y);
    w_f(r.width);
    w_f(r.height);
}

static void m_draw_command(const pam_desktop_draw_command *c) {
    w_raw(">");
    switch (c->kind) {
    case PAM_DESKTOP_DRAW_PATH:
        w_word("path");
        w_u(c->u.path.segment_count);
        for (size_t i = 0; i < c->u.path.segment_count; i++) {
            const pam_desktop_path_segment *s = &c->u.path.segments[i];
            switch (s->kind) {
            case PAM_DESKTOP_SEGMENT_MOVE:
                w_word("M");
                m_point(s->points[0]);
                break;
            case PAM_DESKTOP_SEGMENT_LINE:
                w_word("L");
                m_point(s->points[0]);
                break;
            case PAM_DESKTOP_SEGMENT_CUBIC:
                w_word("C");
                m_point(s->points[0]);
                m_point(s->points[1]);
                m_point(s->points[2]);
                break;
            case PAM_DESKTOP_SEGMENT_CLOSE: w_word("Z"); break;
            }
        }
        if (!c->u.path.has_fill) {
            w_none();
        } else if (c->u.path.fill.kind == PAM_DESKTOP_PAINT_SOLID) {
            w_word("solid");
            m_color(c->u.path.fill.start);
        } else {
            w_word("linear");
            m_point(c->u.path.fill.from);
            m_point(c->u.path.fill.to);
            m_color(c->u.path.fill.start);
            m_color(c->u.path.fill.end);
        }
        if (c->u.path.has_stroke) {
            m_color(c->u.path.stroke);
        } else {
            w_none();
        }
        w_f(c->u.path.width);
        break;
    case PAM_DESKTOP_DRAW_TEXT:
        w_word("text");
        m_str(c->u.text.text);
        m_point(c->u.text.baseline);
        m_str(c->u.text.font.family);
        w_f(c->u.text.font.size);
        w_u(c->u.text.font.weight);
        w_b(c->u.text.font.italic);
        m_str(c->u.text.font.features);
        m_color(c->u.text.color);
        w_u((uint64_t)c->u.text.align);
        break;
    case PAM_DESKTOP_DRAW_RECT:
        w_word("rect");
        m_rect(c->u.rect.rect);
        w_f(c->u.rect.radius);
        m_color(c->u.rect.color);
        break;
    case PAM_DESKTOP_DRAW_CIRCLE:
        w_word("circle");
        m_point(c->u.circle.center);
        w_f(c->u.circle.radius);
        m_color(c->u.circle.color);
        break;
    case PAM_DESKTOP_DRAW_LINE:
        w_word("line");
        m_point(c->u.line.from);
        m_point(c->u.line.to);
        w_f(c->u.line.width);
        m_color(c->u.line.color);
        break;
    case PAM_DESKTOP_DRAW_STROKE:
        w_word("stroke");
        w_u(c->u.stroke.point_count);
        for (size_t i = 0; i < c->u.stroke.point_count; i++) {
            m_point(c->u.stroke.points[i]);
        }
        w_f(c->u.stroke.width);
        m_color(c->u.stroke.color);
        w_b(c->u.stroke.erase);
        break;
    case PAM_DESKTOP_DRAW_PUSH_GROUP:
        w_word("push");
        m_rect(c->u.push_group.clip);
        break;
    case PAM_DESKTOP_DRAW_POP_GROUP: w_word("pop"); break;
    case PAM_DESKTOP_DRAW_BITMAP:
        w_word("bitmap");
        w_f(c->u.bitmap.size.width);
        w_f(c->u.bitmap.size.height);
        w_f(c->u.bitmap.scale_x);
        w_f(c->u.bitmap.scale_y);
        break;
    }
    w_end();
}

/* ---- the backend the host commands are applied to ------------------------------------- */

static void m_load_image(void *self, pam_desktop_image_key key, const pam_desktop_image_source *source, bool has_max,
                         uint32_t max) {
    (void)self;
    w_raw(">");
    w_word("load");
    w_u(key);
    if (source->kind == PAM_DESKTOP_IMAGE_SOURCE_BYTES) {
        w_word("b");
        w_y(source->bytes.data, source->bytes.len);
        /* The backend owns the reference it was handed. */
        if (source->bytes.release) {
            source->bytes.release(source->bytes.owner);
        }
    } else {
        w_word("f");
        m_str(source->path);
    }
    if (has_max) {
        w_u(max);
    } else {
        w_none();
    }
    w_end();
}

static void m_release_image(void *self, pam_desktop_image_key key) {
    (void)self;
    w_raw(">");
    w_word("release");
    w_u(key);
    w_end();
}

static void m_set_image(void *self, pam_desktop_node_id id, const pam_desktop_image_content *c) {
    (void)self;
    w_raw(">");
    w_word("image");
    w_u(id);
    if (!c) {
        w_none();
    } else {
        w_u(c->key);
        w_u((uint64_t)c->fit);
        if (c->has_tint) {
            m_color(c->tint);
        } else {
            w_none();
        }
        if (c->has_overlay) {
            m_color(c->overlay);
        } else {
            w_none();
        }
        w_f(c->insets.left);
        w_f(c->insets.top);
        w_f(c->insets.right);
        w_f(c->insets.bottom);
        w_f(c->opacity);
    }
    w_end();
}

static void m_set_media(void *self, pam_desktop_node_id id, const pam_desktop_media_state *s) {
    (void)self;
    w_raw(">");
    w_word("media");
    w_u(id);
    w_u((uint64_t)s->source_kind);
    m_str(s->source);
    w_b(s->playing);
    w_u(s->seek_serial);
    w_d(s->seek_position);
    w_b(s->controls);
    w_b(s->looping);
    w_b(s->muted);
    w_f(s->volume);
    w_f(s->rate);
    w_u((uint64_t)s->fit);
    w_end();
}

static void m_set_web_view(void *self, pam_desktop_node_id id, const pam_desktop_web_view_state *s) {
    (void)self;
    w_raw(">");
    w_word("web");
    w_u(id);
    w_u((uint64_t)s->source_kind);
    m_str(s->source);
    w_u(s->stop);
    w_b(s->javascript);
    w_b(s->dom_storage);
    m_str(s->user_agent);
    m_str(s->injected_script);
    w_b(s->inline_media);
    w_u(s->allowed_hosts.count);
    for (size_t i = 0; i < s->allowed_hosts.count; i++) {
        m_str(s->allowed_hosts.items[i]);
    }
    w_b(s->scroll_enabled);
    w_end();
}

static void m_set_drawing(void *self, pam_desktop_node_id id, const pam_desktop_draw_command *commands, size_t count) {
    (void)self;
    w_raw(">");
    w_word("drawing");
    w_u(id);
    w_u(count);
    w_end();
    for (size_t i = 0; i < count; i++) {
        m_draw_command(&commands[i]);
    }
}

static const pam_desktop_backend_vtable MEDIA_VTABLE = {
    .load_image = m_load_image,
    .release_image = m_release_image,
    .set_image = m_set_image,
    .set_media = m_set_media,
    .set_web_view = m_set_web_view,
    .set_drawing = m_set_drawing,
};

/* ---- the world ------------------------------------------------------------------------------ */

typedef struct world {
    pd_scene scene;
    struct pd_animator *animator;
    pd_timers timers;
    pd_out_events events;
    pd_host_commands commands;
    uint64_t now_ms;
    pam_desktop_size viewport;
    bool reduced_motion;
    pd_inbox *inbox;
    pd_controller *images, *drawings, *media, *web_views;
} world;

static pd_ctx m_ctx(world *wd) {
    pd_ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.scene = &wd->scene;
    ctx.animator = wd->animator;
    ctx.timers = &wd->timers;
    ctx.events = &wd->events;
    ctx.commands = &wd->commands;
    ctx.now_ms = wd->now_ms;
    ctx.viewport = wd->viewport;
    ctx.reduced_motion = wd->reduced_motion;
    return ctx;
}

static void m_output(world *wd) {
    for (size_t i = 0; i < wd->events.len; i++) {
        const pd_out_event *e = &wd->events.items[i];
        w_raw("> event");
        w_u(e->node);
        w_u(e->kind);
        w_y(e->payload, e->payload_len);
        w_end();
    }
    pd_out_events_clear(&wd->events);
    pam_desktop_backend backend = {&MEDIA_VTABLE, wd};
    for (size_t i = 0; i < wd->commands.len; i++) {
        pd_host_command *c = &wd->commands.items[i];
        if (c->kind == PD_COMMAND_LOAD_IMAGE || c->kind == PD_COMMAND_RELEASE_IMAGE ||
            c->kind == PD_COMMAND_SET_IMAGE || c->kind == PD_COMMAND_SET_MEDIA ||
            c->kind == PD_COMMAND_SET_WEB_VIEW || c->kind == PD_COMMAND_SET_DRAWING) {
            pd_host_command_apply(&backend, c);
        } else {
            w_raw("> other\n");
        }
        pd_host_command_free(c);
    }
    wd->commands.len = 0;
    /* Nobody reads the Rust inbox either. */
    for (pd_inbound *item = pd_inbox_take(wd->inbox); item;) {
        pd_inbound *next = item->next;
        pd_inbound_free(item);
        item = next;
    }
}

static void m_natural(world *wd, pd_ctx *ctx) {
    size_t count;
    pd_image_natural_size *list = pd_images_take_natural_sizes(wd->images, &count);
    for (size_t i = 0; i < count; i++) {
        w_raw("> natural");
        w_u(list[i].id);
        if (list[i].has_size) {
            w_size(list[i].size);
        } else {
            w_none();
        }
        w_end();
        pd_drawings_set_natural_size(wd->drawings, ctx, list[i].id, list[i].has_size, list[i].size);
    }
    free(list);
}

static void m_settle(world *wd) {
    for (int round = 0; round < 2; round++) {
        pd_ctx ctx = m_ctx(wd);
        m_natural(wd, &ctx);
        size_t count;
        pd_poster_change *posters = pd_media_take_poster_changes(wd->media, &count);
        for (size_t i = 0; i < count; i++) {
            w_raw("> poster");
            w_u(posters[i].id);
            w_b(posters[i].hidden);
            w_end();
            pd_images_set_suppressed(wd->images, &ctx, posters[i].id, posters[i].hidden);
        }
        free(posters);
    }
    size_t count;
    pd_change *changes = pd_scene_take_changes(&wd->scene, &count);
    if (count > 0) {
        w_raw("> changes");
        for (size_t i = 0; i < count; i++) {
            const pd_change *c = &changes[i];
            switch (c->kind) {
            case PD_CHANGE_CREATED:
            case PD_CHANGE_REMOVED:
                w_word(c->kind == PD_CHANGE_CREATED ? "C" : "R");
                w_u(c->id);
                w_u(c->node_kind);
                break;
            case PD_CHANGE_UPDATED:
                w_word("U");
                w_u(c->id);
                w_u(c->key);
                break;
            case PD_CHANGE_MOTION:
                w_word("M");
                w_u(c->id);
                break;
            case PD_CHANGE_STYLE:
                w_word("S");
                w_u(c->id);
                w_u(c->key);
                break;
            case PD_CHANGE_CHILDREN:
                w_word("H");
                w_u(c->id);
                break;
            case PD_CHANGE_FRAME:
                w_word("F");
                w_u(c->id);
                break;
            }
        }
        w_end();
    }
    for (size_t i = 0; i < count; i++) {
        pd_ctx ctx = m_ctx(wd);
        pd_images_on_change(wd->images, &ctx, &changes[i]);
        pd_drawings_on_change(wd->drawings, &ctx, &changes[i]);
        pd_media_on_change(wd->media, &ctx, &changes[i]);
        pd_web_views_on_change(wd->web_views, &ctx, &changes[i]);
    }
    free(changes);
}

static double t_f64(tok *t) {
    uint64_t bits = strtoull(t_tok(t), NULL, 16);
    double value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

static char *m_join(const char *root, const char *name) {
    size_t a = strlen(root), b = strlen(name);
    char *out = pd_xmalloc(a + b + 2);
    memcpy(out, root, a);
    out[a] = '/';
    memcpy(out + a + 1, name, b + 1);
    return out;
}

static void media_no_waker(void *context) { (void)context; }

static void media_script(char **lines, size_t count) {
    const char *root = getenv("PD_MEDIA_SANDBOX");
    root = root ? root : "/nonexistent";
    world wd;
    memset(&wd, 0, sizeof wd);
    pd_scene_init(&wd.scene);
    wd.animator = pd_animator_new();
    wd.viewport.width = 800.0f;
    wd.viewport.height = 600.0f;
    wd.inbox = pd_inbox_new(media_no_waker, NULL);
    pd_image_environment images;
    memset(&images, 0, sizeof images);
    images.cache_root = m_join(root, "cache/pam-images-v1");
    images.files_root = m_join(root, "data/pam-files");
    images.assets = m_join(root, "assets");
    images.inbox = pd_inbox_retain(wd.inbox);
    wd.images = pd_images_new_with(images);
    pd_media_environment media;
    memset(&media, 0, sizeof media);
    media.cache_root = m_join(root, "cache/pam-media-v1");
    media.files_root = m_join(root, "data/pam-files");
    media.assets = m_join(root, "assets");
    media.inbox = pd_inbox_retain(wd.inbox);
    wd.media = pd_media_new_with(media);
    pd_controller_env env;
    memset(&env, 0, sizeof env);
    wd.drawings = pd_drawings_new(&env);
    wd.web_views = pd_web_views_new(&env);
    size_t i = 0;
    while (i < count) {
        tok t = {lines[i++]};
        char *op = t_tok(&t);
        w_raw("op ");
        w_raw(op);
        w_end();
        pd_ctx ctx = m_ctx(&wd);
        if (strcmp(op, "apply") == 0) {
            size_t n = (size_t)t_u64(&t);
            batch b;
            memset(&b, 0, sizeof b);
            b.items = pd_xcalloc(n ? n : 1, sizeof(pam_mutation));
            b.nodes = pd_xcalloc(n ? n : 1, sizeof(pam_node));
            b.maps = pd_xcalloc(n ? n : 1, sizeof(pd_propmap));
            b.values = pd_xcalloc(n ? n : 1, sizeof(pam_value));
            for (size_t k = 0; k < n; k++) {
                read_mutation(&b, lines[i++]);
            }
            pd_scene_apply(&wd.scene, b.items, b.len);
            for (size_t k = 0; k < b.node_len; k++) {
                pd_propmap_free(&b.maps[k]);
            }
            for (size_t k = 0; k < b.value_len; k++) {
                pd_value_release(&b.values[k]);
            }
            free(b.items);
            free(b.nodes);
            free(b.maps);
            free(b.values);
        } else if (strcmp(op, "env") == 0) {
            wd.scene.environment.scale = t_f32(&t);
        } else if (strcmp(op, "now") == 0) {
            wd.now_ms = t_u64(&t);
        } else if (strcmp(op, "viewport") == 0) {
            wd.viewport.width = t_f32(&t);
            wd.viewport.height = t_f32(&t);
        } else if (strcmp(op, "reduced") == 0) {
            wd.reduced_motion = t_u64(&t) == 1;
        } else if (strcmp(op, "commit") == 0) {
            pd_images_after_commit(wd.images, &ctx);
            pd_drawings_after_commit(wd.drawings, &ctx);
            m_natural(&wd, &ctx);
            pd_web_views_after_commit(wd.web_views, &ctx);
            pd_media_after_commit(wd.media, &ctx);
        } else if (strcmp(op, "tick") == 0) {
            size_t n;
            pd_sample *samples = pd_animator_tick(wd.animator, wd.now_ms, &n);
            for (size_t k = 0; k < n; k++) {
                const pd_sample *s = &samples[k];
                if (s->owner.kind == PD_OWNER_IMAGE) {
                    w_raw("> sample image");
                    w_u(s->owner.node);
                    w_f(s->value);
                    w_b(s->finished);
                    w_end();
                    pd_images_on_sample(wd.images, &ctx, s->owner.node, s->value);
                } else if (s->owner.kind == PD_OWNER_MEDIA_BAR) {
                    w_raw("> sample bar");
                    w_u(s->owner.node);
                    w_f(s->value);
                    w_b(s->finished);
                    w_end();
                    pd_media_on_bar_sample(wd.media, &ctx, s->owner.node, s->value);
                } else {
                    w_raw("> sample other\n");
                }
            }
            free(samples);
        } else if (strcmp(op, "due") == 0) {
            bool has_position = t_u64(&t) == 1;
            double position = t_f64(&t), duration = t_f64(&t);
            size_t n;
            pd_timer *due = pd_timers_take_due(&wd.timers, wd.now_ms, &n);
            for (size_t k = 0; k < n; k++) {
                if (due[k].kind == PD_TIMER_MEDIA_PROGRESS || due[k].kind == PD_TIMER_MEDIA_RELEASE) {
                    w_raw(due[k].kind == PD_TIMER_MEDIA_PROGRESS ? "> due progress" : "> due release");
                    w_u(due[k].node);
                    w_end();
                    pd_media_on_timer(wd.media, &ctx, due[k], has_position, position, duration);
                } else if (due[k].kind == PD_TIMER_WEB_VIEW_TIMEOUT) {
                    w_raw("> due web");
                    w_u(due[k].node);
                    w_end();
                    pd_web_views_on_timer(wd.web_views, &ctx, due[k].node);
                } else {
                    w_raw("> due other\n");
                }
            }
            free(due);
        } else if (strcmp(op, "img_loaded") == 0) {
            uint64_t key = t_u64(&t);
            pam_desktop_size size;
            size.width = t_f32(&t);
            size.height = t_f32(&t);
            pd_images_loaded(wd.images, &ctx, key, size);
        } else if (strcmp(op, "img_failed") == 0) {
            uint64_t key = t_u64(&t);
            owned_str message = t_string(&t);
            pam_desktop_str abi = {message.ptr, message.len};
            pd_images_failed(wd.images, &ctx, key, abi);
            free(message.ptr);
        } else if (strcmp(op, "img_fetched") == 0) {
            pd_inbound *item = pd_inbound_new(PD_INBOUND_IMAGE_FETCHED);
            item->key = t_u64(&t);
            item->ok = t_u64(&t) == 1;
            if (item->ok) {
                bool bytes = strcmp(t_tok(&t), "b") == 0;
                owned_str data = t_string(&t);
                if (bytes) {
                    item->source_kind = PAM_DESKTOP_IMAGE_SOURCE_BYTES;
                    item->payload = (uint8_t *)data.ptr;
                    item->payload_len = data.len;
                } else {
                    item->source_kind = PAM_DESKTOP_IMAGE_SOURCE_FILE;
                    item->text = data.ptr;
                    item->text_len = data.len;
                }
            } else {
                owned_str message = t_string(&t);
                item->text = message.ptr;
                item->text_len = message.len;
            }
            pd_images_on_inbound(wd.images, &ctx, item);
            pd_inbound_free(item);
        } else if (strcmp(op, "img_progress") == 0) {
            pd_inbound *item = pd_inbound_new(PD_INBOUND_IMAGE_PROGRESS);
            item->key = t_u64(&t);
            item->loaded = t_u64(&t);
            item->total = t_u64(&t);
            pd_images_on_inbound(wd.images, &ctx, item);
            pd_inbound_free(item);
        } else if (strcmp(op, "img_purge") == 0) {
            pd_images_purge_idle(wd.images, &ctx);
        } else if (strcmp(op, "media_event") == 0) {
            uint64_t id = t_u64(&t);
            char *kind = t_tok(&t);
            pam_desktop_media_event event;
            memset(&event, 0, sizeof event);
            owned_str message = {NULL, 0};
            if (strcmp(kind, "ready") == 0) {
                event.kind = PAM_DESKTOP_MEDIA_READY;
                event.width = (uint32_t)t_u64(&t);
                event.height = (uint32_t)t_u64(&t);
                event.duration = t_f64(&t);
            } else if (strcmp(kind, "rendered") == 0) {
                event.kind = PAM_DESKTOP_MEDIA_RENDERED;
            } else if (strcmp(kind, "buffering") == 0) {
                event.kind = PAM_DESKTOP_MEDIA_BUFFERING;
                event.flag = t_u64(&t) == 1;
            } else if (strcmp(kind, "ended") == 0) {
                event.kind = PAM_DESKTOP_MEDIA_ENDED;
            } else if (strcmp(kind, "failed") == 0) {
                event.kind = PAM_DESKTOP_MEDIA_FAILED;
                message = t_string(&t);
                event.message.ptr = message.ptr;
                event.message.len = message.len;
            } else {
                event.kind = PAM_DESKTOP_MEDIA_PLAYING;
                event.flag = t_u64(&t) == 1;
            }
            pd_media_on_event(wd.media, &ctx, id, &event);
            free(message.ptr);
        } else if (strcmp(op, "media_stored") == 0) {
            pd_inbound *item = pd_inbound_new(PD_INBOUND_MEDIA_STORED);
            item->node = t_u64(&t);
            item->ticket = t_u64(&t);
            item->ok = t_u64(&t) == 1;
            owned_str text = t_string(&t);
            item->text = text.ptr;
            item->text_len = text.len;
            if (item->ok) {
                item->size = t_u64(&t);
            }
            pd_media_on_inbound(wd.media, &ctx, item);
            pd_inbound_free(item);
        } else if (strcmp(op, "media_progress") == 0) {
            pd_inbound *item = pd_inbound_new(PD_INBOUND_MEDIA_PROGRESS);
            item->node = t_u64(&t);
            item->ticket = t_u64(&t);
            item->loaded = t_u64(&t);
            item->total = t_u64(&t);
            pd_media_on_inbound(wd.media, &ctx, item);
            pd_inbound_free(item);
        } else if (strcmp(op, "media_scroll") == 0) {
            pd_media_on_scroll(wd.media);
        } else if (strcmp(op, "media_evaluate") == 0) {
            pd_media_evaluate(wd.media, &ctx);
        } else if (strcmp(op, "web_event") == 0) {
            uint64_t id = t_u64(&t);
            char *kind = t_tok(&t);
            pam_desktop_web_view_event event;
            memset(&event, 0, sizeof event);
            owned_str a = t_string(&t), b = {NULL, 0};
            if (strcmp(kind, "loaded") == 0) {
                event.kind = PAM_DESKTOP_WEB_VIEW_LOADED;
                event.url.ptr = a.ptr;
                event.url.len = a.len;
            } else if (strcmp(kind, "failed") == 0) {
                event.kind = PAM_DESKTOP_WEB_VIEW_FAILED;
                event.message.ptr = a.ptr;
                event.message.len = a.len;
            } else if (strcmp(kind, "blocked") == 0) {
                event.kind = PAM_DESKTOP_WEB_VIEW_BLOCKED;
                event.url.ptr = a.ptr;
                event.url.len = a.len;
            } else {
                b = t_string(&t);
                event.kind = PAM_DESKTOP_WEB_VIEW_MESSAGE;
                event.message.ptr = a.ptr;
                event.message.len = a.len;
                event.url.ptr = b.ptr;
                event.url.len = b.len;
            }
            pd_web_views_on_event(wd.web_views, &ctx, id, &event);
            free(a.ptr);
            free(b.ptr);
        } else if (strcmp(op, "pointer") == 0) {
            pam_desktop_pointer_event pointer;
            memset(&pointer, 0, sizeof pointer);
            uint64_t phase = t_u64(&t), button = t_u64(&t);
            pointer.phase = phase > 4 ? PAM_DESKTOP_POINTER_LEAVE : (pam_desktop_pointer_phase)phase;
            pointer.button = button > 2 ? PAM_DESKTOP_POINTER_MIDDLE : (pam_desktop_pointer_button)button;
            pointer.position.x = t_f32(&t);
            pointer.position.y = t_f32(&t);
            pointer.click_count = 1;
            pointer.time_ms = t_u64(&t);
            bool handled = pd_drawings_on_pointer(wd.drawings, &ctx, &pointer);
            w_raw("> handled");
            w_b(handled);
            w_end();
        } else if (strcmp(op, "draw_flush") == 0) {
            pd_drawings_flush(wd.drawings, &ctx);
        } else if (strcmp(op, "draw_cancel") == 0) {
            bool handled = pd_drawings_cancel(wd.drawings, &ctx);
            w_raw("> handled");
            w_b(handled);
            w_end();
        } else {
            fprintf(stderr, "bad media op %s\n", op);
            exit(2);
        }
        m_output(&wd);
        m_settle(&wd);
        m_output(&wd);
    }
    pd_images_free(wd.images);
    pd_drawings_free(wd.drawings);
    pd_media_free(wd.media);
    pd_web_views_free(wd.web_views);
    pd_inbox_release(wd.inbox);
    pd_animator_free(wd.animator);
    pd_timers_free(&wd.timers);
    pd_out_events_free(&wd.events);
    pd_host_commands_free(&wd.commands);
    pd_scene_free(&wd.scene);
}

/* ---- function cases ------------------------------------------------------------------------- */

static uint64_t m_fnv(const uint8_t *bytes, size_t len) {
    uint64_t hash = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < len; i++) {
        hash ^= bytes[i];
        hash *= 0x100000001b3ull;
    }
    return hash;
}

static bool m_color_token(tok *t, pd_color *out) {
    char *token = t_tok(t);
    if (strcmp(token, "-") == 0) {
        return false;
    }
    uint32_t v = (uint32_t)strtoul(token, NULL, 16);
    *out = (pd_color){(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
    return true;
}

static bool media_function_case(const char *op, tok *t) {
    if (strcmp(op, "mcanvas") == 0) {
        owned_str json = t_string(t);
        pd_draw_list list = pd_parse_canvas(view(json));
        w_u(list.len);
        w_end();
        for (size_t i = 0; i < list.len; i++) {
            m_draw_command(&list.items[i]);
        }
        w_raw("<");
        pd_draw_list_free(&list);
        free(json.ptr);
    } else if (strcmp(op, "mcomposite") == 0) {
        size_t width = (size_t)t_u64(t), height = (size_t)t_u64(t), pad = (size_t)t_u64(t);
        size_t stride = width * 4 + pad;
        float sigma = t_f32(t);
        pd_color fill;
        bool has_fill = m_color_token(t, &fill);
        size_t count = (size_t)t_u64(t);
        pd_backdrop_box *boxes = pd_xcalloc(count ? count : 1, sizeof *boxes);
        for (size_t i = 0; i < count; i++) {
            pd_backdrop_box *b = &boxes[i];
            b->rect = t_rect(t);
            b->radii.top_left = t_f32(t);
            b->radii.top_right = t_f32(t);
            b->radii.bottom_right = t_f32(t);
            b->radii.bottom_left = t_f32(t);
            if (t_u64(t) == 1) {
                b->has_shadow = true;
                float x = t_f32(t), y = t_f32(t);
                b->shadow.offset = pd_point_new(x, y);
                b->shadow.blur = t_f32(t);
                b->shadow.spread = t_f32(t);
                if (!m_color_token(t, &b->shadow.color)) {
                    b->shadow.color = (pd_color){0, 0, 0, 0};
                }
                b->shadow.inset = t_u64(t) == 1;
            }
            pd_color c;
            if (m_color_token(t, &c)) {
                b->fill = pd_opt_color_some(c);
            }
            if (t_u64(t) == 1) {
                b->has_clip = true;
                b->clip = t_rect(t);
            }
        }
        float scale = t_f32(t);
        uint64_t state = t_u64(t) | 1;
        size_t length = stride * (height - 1) + width * 4;
        uint8_t *buffer = pd_xmalloc(length);
        for (size_t i = 0; i < length; i++) {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            buffer[i] = i % 4 == 3 ? 255 : (uint8_t)(state >> 24);
        }
        pd_backdrop_composite(buffer, length, width, height, stride, sigma, has_fill ? &fill : NULL, boxes, count,
                              scale);
        char hex[24];
        snprintf(hex, sizeof hex, " %016" PRIx64, m_fnv(buffer, length));
        w_raw(hex);
        free(buffer);
        free(boxes);
    } else if (strcmp(op, "mskia") == 0) {
        pd_color source, under;
        m_color_token(t, &source);
        m_color_token(t, &under);
        w_c(pd_backdrop_skia_over(source, under));
    } else if (strcmp(op, "mboxes") == 0) {
        size_t sizes[3];
        size_t n = pd_backdrop_box_sizes(t_f32(t), sizes);
        for (size_t i = 0; i < n; i++) {
            w_u(sizes[i]);
        }
    } else if (strcmp(op, "mhost") == 0) {
        owned_str url = t_string(t);
        pd_string host = {NULL, 0, 0};
        if (pd_webview_host_of(view(url), &host)) {
            w_str(pd_string_view(&host));
        } else {
            w_none();
        }
        pd_string_free(&host);
        free(url.ptr);
    } else if (strcmp(op, "mallowed") == 0) {
        size_t count = (size_t)t_u64(t);
        owned_str *hosts = pd_xcalloc(count ? count : 1, sizeof *hosts);
        pd_str *views = pd_xcalloc(count ? count : 1, sizeof *views);
        for (size_t i = 0; i < count; i++) {
            hosts[i] = t_string(t);
            views[i] = view(hosts[i]);
        }
        owned_str url = t_string(t);
        w_b(pd_webview_navigation_allowed(views, count, view(url)));
        pd_string message = {NULL, 0, 0};
        pd_webview_blocked_message(view(url), &message);
        w_str(pd_string_view(&message));
        pd_string_free(&message);
        for (size_t i = 0; i < count; i++) {
            free(hosts[i].ptr);
        }
        free(hosts);
        free(views);
        free(url.ptr);
    } else if (strcmp(op, "mclock") == 0) {
        pd_string text = {NULL, 0, 0};
        pd_media_format_clock(t_f64(t), &text);
        w_str(pd_string_view(&text));
        pd_string_free(&text);
    } else {
        return false;
    }
    return true;
}
