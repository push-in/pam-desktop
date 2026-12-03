/* media.rs: the media player of a `Media` view: a Media Foundation media
 * engine in frame-server mode.
 *
 * The engine decodes on its own threads and hands each video frame to a
 * Direct3D texture on request; the texture is drawn inside the Direct2D scene
 * like any image. That keeps video under the same clipping, rounded corners,
 * opacity and overlays as the rest of the tree, which a child window
 * (windowed mode) could not do. Frames are only pulled on vertical blanks
 * while a player has something new to show. */
#include "w32.h"

#include <mfapi.h>
#include <mfmediaengine.h>

/* winbase.h's GetCurrentTime() macro would rename the engine method. */
#ifdef GetCurrentTime
#undef GetCurrentTime
#endif

/* Largest side of the texture video frames are copied to. */
#define MAX_FRAME_SIDE 4096u
/* Ticks spent waiting for a frame after a load or a seek. */
#define FRAME_WAIT_TICKS 90
#define CONTROLS_HEIGHT 36.0f
#define CONTROLS_MARGIN 8.0f

/* The GUIDs mingw-w64 only declares. */
static const GUID PD_CLSID_MFMediaEngineClassFactory = {
    0xb44392da, 0x499b, 0x446b, {0xa4, 0xcb, 0x00, 0x5f, 0xea, 0xd0, 0xe6, 0xd5}};
static const GUID PD_IID_IMFMediaEngineClassFactory = {
    0x4d645ace, 0x26aa, 0x4688, {0x9b, 0xe1, 0xdf, 0x35, 0x16, 0x99, 0x0b, 0x93}};
static const GUID PD_IID_IMFMediaEngineNotify = {
    0xfee7c112, 0xe776, 0x42b5, {0x9b, 0xbf, 0x00, 0x48, 0x52, 0x4e, 0x2b, 0xd5}};
static const GUID PD_MF_MEDIA_ENGINE_CALLBACK = {
    0xc60381b8, 0x83a4, 0x41f8, {0xa3, 0xd0, 0xde, 0x05, 0x07, 0x68, 0x49, 0xa9}};
static const GUID PD_MF_MEDIA_ENGINE_DXGI_MANAGER = {
    0x065702da, 0x1094, 0x486d, {0x86, 0x17, 0xee, 0x7c, 0xc4, 0xee, 0x46, 0x48}};
static const GUID PD_MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT = {
    0x5066893c, 0x8cf9, 0x42bc, {0x8b, 0x8a, 0x47, 0x22, 0x12, 0xe5, 0x27, 0x26}};

/* ---- engine notifications ------------------------------------------------------ */

/* Posts engine events (raised on Media Foundation threads) to the UI thread. */
typedef struct engine_notify {
    IMFMediaEngineNotify iface;
    LONG refs;
    uint64_t player;
    w32_mailbox *mailbox;
} engine_notify;

/* Engine events the player acts on. Everything else (time updates four
   times a second, download progress…) never wakes the UI thread. */
static bool handled_event(DWORD event)
{
    switch (event) {
    case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA:
    case MF_MEDIA_ENGINE_EVENT_LOADEDDATA:
    case MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY:
    case MF_MEDIA_ENGINE_EVENT_SEEKED:
    case MF_MEDIA_ENGINE_EVENT_PLAYING:
    case MF_MEDIA_ENGINE_EVENT_PAUSE:
    case MF_MEDIA_ENGINE_EVENT_WAITING:
    case MF_MEDIA_ENGINE_EVENT_BUFFERINGSTARTED:
    case MF_MEDIA_ENGINE_EVENT_CANPLAY:
    case MF_MEDIA_ENGINE_EVENT_BUFFERINGENDED:
    case MF_MEDIA_ENGINE_EVENT_ENDED:
    case MF_MEDIA_ENGINE_EVENT_ERROR: return true;
    default: return false;
    }
}

static HRESULT STDMETHODCALLTYPE notify_query(IMFMediaEngineNotify *self, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &PD_IID_IMFMediaEngineNotify)) {
        InterlockedIncrement(&((engine_notify *)self)->refs);
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE notify_add_ref(IMFMediaEngineNotify *self)
{
    return (ULONG)InterlockedIncrement(&((engine_notify *)self)->refs);
}

static ULONG STDMETHODCALLTYPE notify_release(IMFMediaEngineNotify *self)
{
    LONG refs = InterlockedDecrement(&((engine_notify *)self)->refs);
    if (!refs)
        free(self);
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE notify_event(IMFMediaEngineNotify *self, DWORD event, DWORD_PTR first, DWORD second)
{
    engine_notify *notify = (engine_notify *)self;
    if (handled_event(event)) {
        w32_mail mail;
        memset(&mail, 0, sizeof mail);
        mail.kind = MAIL_MEDIA;
        mail.player = notify->player;
        mail.event = event;
        mail.first = first;
        mail.second = second;
        mailbox_post(notify->mailbox, mail);
    }
    return S_OK;
}

static IMFMediaEngineNotifyVtbl NOTIFY_VTBL = {notify_query, notify_add_ref, notify_release, notify_event};

/* ---- shared state ------------------------------------------------------------------ */

typedef VEC(IMFMediaEngine *) engine_vec;

/* Media Foundation objects shared by every player. */
struct w32_media_shared {
    bool started;
    IMFMediaEngineClassFactory *factory;
    IMFDXGIDeviceManager *manager;
    /* Device generation the manager was bound to. */
    uint64_t manager_generation;
    uint64_t next_token;
    /* Engines of a lost device, waiting to be shut down outside the state borrow. */
    engine_vec retired;
};

static w32_media_shared *shared_of(w32_app *app)
{
    if (!app->media)
        app->media = calloc(1, sizeof *app->media);
    return app->media;
}

static char *failure_text(const char *prefix, HRESULT hr)
{
    char *message = hresult_message(hr);
    size_t n = strlen(prefix) + strlen(message) + 4;
    char *text = malloc(n);
    snprintf(text, n, "%s (%s)", prefix, message);
    free(message);
    return text;
}

/* Starts Media Foundation and binds its device manager to the current
   device. NULL on success, else the failure (malloc'ed). The factory and
   manager (manager may be NULL) are AddRef'ed for the caller. */
static char *shared_prepare(w32_media_shared *shared, w32_graphics *graphics, IMFMediaEngineClassFactory **factory,
                            IMFDXGIDeviceManager **manager)
{
    const char *unavailable = "Media Foundation is not available";
    if (!shared->started) {
        HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
        if (FAILED(hr))
            return failure_text(unavailable, hr);
        shared->started = true;
    }
    if (!shared->factory) {
        HRESULT hr = CoCreateInstance(&PD_CLSID_MFMediaEngineClassFactory, NULL, CLSCTX_INPROC_SERVER,
                                      &PD_IID_IMFMediaEngineClassFactory, (void **)&shared->factory);
        if (FAILED(hr))
            return failure_text(unavailable, hr);
    }
    graphics_ensure_device(graphics);
    if (!shared->manager || shared->manager_generation != graphics->generation) {
        RELEASE(shared->manager);
        w32_device *device = graphics->device;
        if (device && device->video) {
            UINT token = 0;
            IMFDXGIDeviceManager *created = NULL;
            if (SUCCEEDED(MFCreateDXGIDeviceManager(&token, &created)) && created) {
                if (SUCCEEDED(IMFDXGIDeviceManager_ResetDevice(created, (IUnknown *)device->d3d, token))) {
                    shared->manager = created;
                    shared->manager_generation = graphics->generation;
                } else {
                    RELEASE(created);
                }
            }
        }
    }
    *factory = shared->factory;
    IMFMediaEngineClassFactory_AddRef(*factory);
    *manager = shared->manager;
    if (*manager)
        IMFDXGIDeviceManager_AddRef(*manager);
    return NULL;
}

/* ---- the player ------------------------------------------------------------------- */

/* A press held on the seek bar of the drawn controls. */
typedef struct scrub {
    /* Where the pointer is along the track, from 0 to 1: the bar shows it. */
    float fraction;
    /* The last position the engine was asked for. */
    float sought;
    /* What one pixel of the track is worth: a smaller move is not sought. */
    float step;
} scrub;

struct w32_media {
    /* Identifies the current engine in events (0 = none). */
    uint64_t token;
    IMFMediaEngine *engine;
    /* What the player was last asked to be (owned copy). */
    bool has_state;
    pam_desktop_media_state state;
    /* Position to start at once the media is prepared, in seconds. */
    double start_at;
    /* Whether to play once prepared. */
    bool play_when_ready;
    bool ready;
    bool rendered;
    bool buffering;
    /* Video size in pixels (0 for audio). */
    uint32_t natural_width, natural_height;
    double duration;
    ID3D11Texture2D *texture;
    ID2D1Bitmap1 *frame;
    /* A frame was copied into the texture. */
    bool has_frame;
    /* Ticks left to wait for a frame while paused (after a load or seek). */
    uint8_t awaiting_frame;
    pam_desktop_image_fit fit;
    bool controls;
    bool hovered;
    bool has_scrub;
    scrub scrub;
    /* Position to resume from after a device loss. */
    bool has_resume;
    double resume_position;
    bool resume_playing;
};

w32_media *media_player_new(void)
{
    w32_media *player = calloc(1, sizeof *player);
    player->fit = PAM_DESKTOP_IMAGE_FIT_COVER;
    return player;
}

static void state_clear(w32_media *player)
{
    if (player->has_state)
        str_clear(&player->state.source);
    player->has_state = false;
}

/* Detaches the engine and forgets everything about its media. The caller
   shuts the engine down. */
static IMFMediaEngine *player_detach(w32_media *player)
{
    player->token = 0;
    player->ready = false;
    player->rendered = false;
    player->buffering = false;
    player->natural_width = player->natural_height = 0;
    player->duration = 0.0;
    RELEASE(player->texture);
    RELEASE(player->frame);
    player->has_frame = false;
    player->awaiting_frame = 0;
    player->has_scrub = false;
    IMFMediaEngine *engine = player->engine;
    player->engine = NULL;
    return engine;
}

static void shut_down(IMFMediaEngine *engine)
{
    /* Shutting down releases its decoder and threads. Called with no state
       borrow held. */
    IMFMediaEngine_Shutdown(engine);
    IMFMediaEngine_Release(engine);
}

/* NULL on success, else the failure (malloc'ed). */
static char *player_open(w32_media *player, w32_media_shared *shared, w32_graphics *graphics, w32_mailbox *mailbox,
                         const pam_desktop_media_state *source)
{
    IMFMediaEngineClassFactory *factory = NULL;
    IMFDXGIDeviceManager *manager = NULL;
    char *error = shared_prepare(shared, graphics, &factory, &manager);
    if (error)
        return error;
    shared->next_token++;
    uint64_t token = shared->next_token;
    const char *failed = "Media playback failed";
    engine_notify *notify = calloc(1, sizeof *notify);
    notify->iface.lpVtbl = &NOTIFY_VTBL;
    notify->refs = 1;
    notify->player = token;
    notify->mailbox = mailbox;
    /* URL or path, as given. */
    WCHAR *url = wide_n(source->source.ptr, source->source.len);
    IMFAttributes *attributes = NULL;
    IMFMediaEngine *engine = NULL;
    HRESULT hr = MFCreateAttributes(&attributes, 3);
    if (SUCCEEDED(hr) && !attributes)
        hr = E_POINTER;
    if (SUCCEEDED(hr))
        hr = IMFAttributes_SetUnknown(attributes, &PD_MF_MEDIA_ENGINE_CALLBACK, (IUnknown *)&notify->iface);
    if (SUCCEEDED(hr))
        hr = IMFAttributes_SetUINT32(attributes, &PD_MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM);
    if (SUCCEEDED(hr) && manager)
        hr = IMFAttributes_SetUnknown(attributes, &PD_MF_MEDIA_ENGINE_DXGI_MANAGER, (IUnknown *)manager);
    /* No flags: frame-server mode with audio and video. */
    if (SUCCEEDED(hr))
        hr = IMFMediaEngineClassFactory_CreateInstance(factory, 0, attributes, &engine);
    if (SUCCEEDED(hr)) {
        IMFMediaEngine_SetAutoPlay(engine, FALSE);
        BSTR bstr = SysAllocString(url);
        hr = IMFMediaEngine_SetSource(engine, bstr);
        SysFreeString(bstr);
        if (SUCCEEDED(hr))
            hr = IMFMediaEngine_Load(engine);
        if (FAILED(hr)) {
            /* An engine is only released by its shutdown. */
            shut_down(engine);
            engine = NULL;
        }
    }
    RELEASE(attributes);
    notify_release(&notify->iface);
    RELEASE(manager);
    RELEASE(factory);
    free(url);
    if (FAILED(hr))
        return failure_text(failed, hr);
    player->token = token;
    player->engine = engine;
    return NULL;
}

/* Applies what changes live. `previous` is the state the same engine was
   last brought to (NULL for a new engine: everything is set). */
static void apply_live(const w32_media *player, const pam_desktop_media_state *state,
                       const pam_desktop_media_state *previous)
{
    IMFMediaEngine *engine = player->engine;
    if (!engine)
        return;
    double rate = (double)clampf(state->rate, 0.25f, 4.0f);
    if (!previous || previous->looping != state->looping)
        IMFMediaEngine_SetLoop(engine, state->looping);
    if (!previous || previous->muted != state->muted)
        IMFMediaEngine_SetMuted(engine, state->muted);
    if (!previous || previous->volume != state->volume)
        IMFMediaEngine_SetVolume(engine, (double)clampf(state->volume, 0.0f, 1.0f));
    /* Setting the rate again mid-playback can glitch the audio. */
    if (!previous || previous->rate != state->rate) {
        /* The default rate is the one `Play` starts with. */
        IMFMediaEngine_SetDefaultPlaybackRate(engine, rate);
        IMFMediaEngine_SetPlaybackRate(engine, rate);
    }
}

static bool is_playing(const w32_media *player)
{
    return player->engine && !IMFMediaEngine_IsPaused(player->engine) && !IMFMediaEngine_IsEnded(player->engine);
}

static bool player_position(const w32_media *player, double *time, double *duration)
{
    if (!player->engine || !player->ready)
        return false;
    double now = IMFMediaEngine_GetCurrentTime(player->engine);
    *time = isfinite(now) ? (now > 0.0 ? now : 0.0) : 0.0;
    *duration = player->duration;
    return true;
}

static void frame_side(const w32_media *player, uint32_t *width, uint32_t *height)
{
    *width = player->natural_width < MAX_FRAME_SIDE ? player->natural_width : MAX_FRAME_SIDE;
    *height = player->natural_height < MAX_FRAME_SIDE ? player->natural_height : MAX_FRAME_SIDE;
}

/* The texture video frames are copied to, and its Direct2D bitmap. */
static void create_frame(w32_media *player, w32_device *device)
{
    uint32_t width, height;
    frame_side(player, &width, &height);
    if (!width || !height)
        return;
    D3D11_TEXTURE2D_DESC description;
    memset(&description, 0, sizeof description);
    description.Width = width;
    description.Height = height;
    description.MipLevels = 1;
    description.ArraySize = 1;
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    /* Video frames are opaque. */
    D2D1_BITMAP_PROPERTIES1 properties;
    memset(&properties, 0, sizeof properties);
    properties.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    properties.pixelFormat.alphaMode = D2D1_ALPHA_MODE_IGNORE;
    properties.dpiX = properties.dpiY = 96.0f;
    ID3D11Texture2D *texture = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(device->d3d, &description, NULL, &texture)) || !texture)
        return;
    IDXGISurface *surface = NULL;
    if (FAILED(ID3D11Texture2D_QueryInterface(texture, &PD_IID_IDXGISurface, (void **)&surface))) {
        RELEASE(texture);
        return;
    }
    ID2D1Bitmap1 *bitmap = NULL;
    if (SUCCEEDED(D2(ID2D1DeviceContext, device->context, CreateBitmapFromDxgiSurface, surface, &properties,
                     (void **)&bitmap))) {
        RELEASE(player->texture);
        RELEASE(player->frame);
        player->texture = texture;
        player->frame = bitmap;
        texture = NULL;
    }
    RELEASE(surface);
    RELEASE(texture);
}

/* Copies the frame due now, if the engine has a new one. Returns whether
   the picture changed. */
static bool pull_frame(w32_media *player)
{
    if (!player->engine || !player->texture)
        return false;
    uint32_t width, height;
    frame_side(player, &width, &height);
    LONGLONG presentation_time = 0;
    /* S_FALSE is "no new frame". */
    if (IMFMediaEngine_OnVideoStreamTick(player->engine, &presentation_time) != S_OK)
        return false;
    RECT target = {0, 0, (LONG)width, (LONG)height};
    return SUCCEEDED(IMFMediaEngine_TransferVideoFrame(player->engine, (IUnknown *)player->texture, NULL, &target, NULL));
}

static bool controls_visible(const w32_media *player)
{
    /* A scrub keeps them while the captured pointer is off the player. */
    return player->controls && (player->hovered || player->has_scrub) && player->ready;
}

/* Whether the scrub is a visible step away from the last seek. */
static bool scrub_pending(const w32_media *player)
{
    return player->has_scrub && fabsf(player->scrub.fraction - player->scrub.sought) >= player->scrub.step;
}

/* Seeks to where the scrub is. While the button is held, only a visible
   step seeks, and not before the engine is done with the previous seek (the
   tick tries again), so a drag does not flood it. The release (`last`)
   seeks whatever is left. */
static void seek_scrub(w32_media *player, bool last)
{
    if (!player->engine || !player->has_scrub)
        return;
    scrub *s = &player->scrub;
    float moved = fabsf(s->fraction - s->sought);
    if (player->duration <= 0.0 || moved == 0.0f)
        return;
    if (!last && (moved < s->step || IMFMediaEngine_IsSeeking(player->engine)))
        return;
    IMFMediaEngine_SetCurrentTime(player->engine, player->duration * (double)s->fraction);
    s->sought = s->fraction;
    player->awaiting_frame = FRAME_WAIT_TICKS;
}

/* The video frame, fitted in the box (the view's clip cuts the overflow).
   Returns whether the player wants the next vertical blank: a player is only
   asked for frames while it is painted. */
bool media_paint_video(w32_media *player, ID2D1DeviceContext *context, w32_device *device, size2 size)
{
    bool wants_frames = player->texture && (is_playing(player) || player->awaiting_frame > 0);
    if (!player->frame || !player->has_frame)
        return wants_frames;
    size2 natural = {(float)player->natural_width, (float)player->natural_height};
    if (size_is_empty(natural) || size_is_empty(size))
        return wants_frames;
    float sx = size.width / natural.width, sy = size.height / natural.height, scale;
    switch (player->fit) {
    case PAM_DESKTOP_IMAGE_FIT_COVER: scale = fmaxf(sx, sy); break;
    case PAM_DESKTOP_IMAGE_FIT_CONTAIN: scale = fminf(sx, sy); break;
    /* Natural size, but never larger than the box. */
    case PAM_DESKTOP_IMAGE_FIT_CENTER:
    case PAM_DESKTOP_IMAGE_FIT_REPEAT: scale = fminf(fminf(sx, sy), 1.0f); break;
    default: scale = 1.0f; break;
    }
    rect target;
    if (player->fit == PAM_DESKTOP_IMAGE_FIT_FILL) {
        target = rect_from_size(size);
    } else {
        float width = natural.width * scale, height = natural.height * scale;
        target = rc((size.width - width) / 2.0f, (size.height - height) / 2.0f, width, height);
    }
    D2D1_RECT_F clip = rect_f(rect_from_size(size)), destination = rect_f(target);
    D2(ID2D1DeviceContext, context, PushAxisAlignedClip, &clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    D2(ID2D1DeviceContext, context, DrawBitmap, player->frame, &destination, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR,
       NULL, NULL);
    D2(ID2D1DeviceContext, context, PopAxisAlignedClip);
    return wants_frames;
}

/* Where the transport controls go in a player of a given size. */
typedef struct controls_layout {
    rect bar, play, time, track, mute;
} controls_layout;

static bool controls_layout_new(size2 size, controls_layout *out)
{
    if (size.width < 200.0f || size.height < CONTROLS_HEIGHT + 2.0f * CONTROLS_MARGIN)
        return false;
    out->bar = rc(CONTROLS_MARGIN, size.height - CONTROLS_HEIGHT - CONTROLS_MARGIN, size.width - 2.0f * CONTROLS_MARGIN,
                  CONTROLS_HEIGHT);
    out->play = rc(out->bar.x, out->bar.y, CONTROLS_HEIGHT, CONTROLS_HEIGHT);
    out->mute = rc(rect_right(out->bar) - CONTROLS_HEIGHT, out->bar.y, CONTROLS_HEIGHT, CONTROLS_HEIGHT);
    out->time = rc(rect_right(out->play), out->bar.y, 96.0f, CONTROLS_HEIGHT);
    float track_start = rect_right(out->time) + 8.0f;
    out->track = rc(track_start, out->bar.y + (CONTROLS_HEIGHT - 4.0f) / 2.0f,
                    fmaxf(out->mute.x - 8.0f - track_start, 0.0f), 4.0f);
    return true;
}

static point rect_mid(rect r) { return pt(r.x + r.width / 2.0f, r.y + r.height / 2.0f); }

/* `m:ss` (or `h:mm:ss`) of a time in seconds. */
static void clock_text(double seconds, char *out, size_t capacity)
{
    uint64_t total = isfinite(seconds) ? (uint64_t)(seconds > 0.0 ? seconds : 0.0) : 0;
    uint64_t hours = total / 3600, minutes = (total / 60) % 60, rest = total % 60;
    if (hours > 0)
        snprintf(out, capacity, "%llu:%02llu:%02llu", (unsigned long long)hours, (unsigned long long)minutes,
                 (unsigned long long)rest);
    else
        snprintf(out, capacity, "%llu:%02llu", (unsigned long long)minutes, (unsigned long long)rest);
}

static color rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) { return (color){r, g, b, a}; }

static D2D1_ROUNDED_RECT rounded(rect r, float radius)
{
    D2D1_ROUNDED_RECT out = {rect_f(r), radius, radius};
    return out;
}

/* Fills a closed polygon. */
static void fill_polygon(ID2D1DeviceContext *context, w32_graphics *graphics, ID2D1Brush *brush, const point *points,
                         size_t count)
{
    ID2D1PathGeometry *path = NULL;
    ID2D1GeometrySink *sink = NULL;
    if (FAILED(D2(ID2D1Factory1, graphics->factory, CreatePathGeometry, (void **)&path)))
        return;
    if (SUCCEEDED(D2(ID2D1PathGeometry, path, Open, (void **)&sink))) {
        D2(ID2D1GeometrySink, sink, BeginFigure, vec2(points[0].x, points[0].y), D2D1_FIGURE_BEGIN_FILLED);
        for (size_t i = 1; i < count; i++)
            D2(ID2D1GeometrySink, sink, AddLine, vec2(points[i].x, points[i].y));
        D2(ID2D1GeometrySink, sink, EndFigure, D2D1_FIGURE_END_CLOSED);
        if (SUCCEEDED(D2(ID2D1GeometrySink, sink, Close)))
            D2(ID2D1DeviceContext, context, FillGeometry, path, brush, NULL);
        RELEASE(sink);
    }
    RELEASE(path);
}

/* Transport controls over the player while the pointer is on it. */
void media_paint_controls(w32_media *player, ID2D1DeviceContext *context, w32_device *device, w32_graphics *graphics,
                          w32_text_engine *text, size2 size)
{
    controls_layout layout;
    if (!controls_visible(player) || !controls_layout_new(size, &layout) || !player->engine)
        return;
    IMFMediaEngine *engine = player->engine;
    bool paused = IMFMediaEngine_IsPaused(engine) || IMFMediaEngine_IsEnded(engine);
    bool muted = IMFMediaEngine_GetMuted(engine) != 0;
    double time = IMFMediaEngine_GetCurrentTime(engine);
    color white = rgba(255, 255, 255, 235);
    D2D1_ROUNDED_RECT bar = rounded(layout.bar, 8.0f);
    D2(ID2D1DeviceContext, context, FillRoundedRectangle, &bar, device_solid(device, rgba(0, 0, 0, 150)));
    point center = rect_mid(layout.play);
    if (paused) {
        /* A triangle pointing right. */
        point triangle[3] = {pt(center.x - 5.0f, center.y - 7.0f), pt(center.x + 7.0f, center.y),
                             pt(center.x - 5.0f, center.y + 7.0f)};
        fill_polygon(context, graphics, device_solid(device, white), triangle, 3);
    } else {
        D2D1_RECT_F left = rect_f(rc(center.x - 6.0f, center.y - 7.0f, 4.0f, 14.0f));
        D2D1_RECT_F right = rect_f(rc(center.x + 2.0f, center.y - 7.0f, 4.0f, 14.0f));
        D2(ID2D1DeviceContext, context, FillRectangle, &left, device_solid(device, white));
        D2(ID2D1DeviceContext, context, FillRectangle, &right, device_solid(device, white));
    }
    /* Seek track and progress. */
    rect track = layout.track;
    float radius = track.height / 2.0f;
    D2D1_ROUNDED_RECT whole = rounded(track, radius);
    D2(ID2D1DeviceContext, context, FillRoundedRectangle, &whole, device_solid(device, rgba(255, 255, 255, 70)));
    /* A scrub shows where the pointer is, ahead of the engine. */
    if (player->has_scrub)
        time = player->duration * (double)player->scrub.fraction;
    float progress = 0.0f;
    if (player->duration > 0.0 && isfinite(time)) {
        double ratio = time / player->duration;
        progress = (float)(ratio < 0.0 ? 0.0 : ratio > 1.0 ? 1.0 : ratio);
    }
    rect played = rc(track.x, track.y, track.width * progress, track.height);
    if (played.width > 0.5f) {
        D2D1_ROUNDED_RECT done = rounded(played, radius);
        D2(ID2D1DeviceContext, context, FillRoundedRectangle, &done, device_solid(device, white));
    }
    /* Elapsed and total time. */
    char elapsed[32], total[32], label_text[72];
    clock_text(time, elapsed, sizeof elapsed);
    clock_text(player->duration, total, sizeof total);
    snprintf(label_text, sizeof label_text, "%s / %s", elapsed, total);
    pam_desktop_text_run run;
    memset(&run, 0, sizeof run);
    run.text = (pam_desktop_str){label_text, strlen(label_text)};
    run.font.size = 12.0f;
    run.font.weight = 400;
    pam_desktop_text_block block;
    memset(&block, 0, sizeof block);
    block.runs = &run;
    block.run_count = 1;
    block.max_lines = 1;
    w32_layout *built = text_engine_build(text, graphics->dwrite, &block, layout.time.width);
    if (built) {
        float top = layout.time.y + (layout.time.height - built->height) / 2.0f;
        D2(ID2D1DeviceContext, context, DrawTextLayout, vec2(layout.time.x, top), built->layout,
           device_solid(device, white), D2D1_DRAW_TEXT_OPTIONS_NONE);
        layout_free(built);
    }
    /* Speaker: a box and a cone, crossed out when muted. */
    point speaker = rect_mid(layout.mute);
    D2D1_RECT_F box = rect_f(rc(speaker.x - 7.0f, speaker.y - 3.0f, 4.0f, 6.0f));
    D2(ID2D1DeviceContext, context, FillRectangle, &box, device_solid(device, white));
    point cone[4] = {pt(speaker.x - 3.0f, speaker.y - 3.0f), pt(speaker.x + 3.0f, speaker.y - 7.0f),
                     pt(speaker.x + 3.0f, speaker.y + 7.0f), pt(speaker.x - 3.0f, speaker.y + 3.0f)};
    fill_polygon(context, graphics, device_solid(device, white), cone, 4);
    if (muted)
        D2(ID2D1DeviceContext, context, DrawLine, vec2(speaker.x - 8.0f, speaker.y - 8.0f),
           vec2(speaker.x + 8.0f, speaker.y + 8.0f), device_solid(device, rgba(255, 90, 90, 255)), 2.0f,
           graphics->round_stroke);
}

/* ---- backend entry points ------------------------------------------------------------ */

static w32_media *player_of(w32_app *app, node_id id)
{
    w32_view *view = scene_view(&app->scene, id);
    return view ? view->media : NULL;
}

static bool same_source(const pam_desktop_media_state *a, const pam_desktop_media_state *b)
{
    bool a_none = a->source_kind == PAM_DESKTOP_MEDIA_SOURCE_NONE, b_none = b->source_kind == PAM_DESKTOP_MEDIA_SOURCE_NONE;
    if (a_none || b_none)
        return a_none == b_none;
    return a->source_kind == b->source_kind && a->source.len == b->source.len &&
           (!a->source.len || !memcmp(a->source.ptr, b->source.ptr, a->source.len));
}

static void emit_media(w32_app *app, node_id id, pam_desktop_media_event event, bool later)
{
    pam_desktop_backend_event out = {.kind = PAM_DESKTOP_EVENT_MEDIA};
    out.u.media.id = id;
    out.u.media.event = event;
    if (later)
        app_outbox_push(app, &out);
    else
        app_emit(app, &out);
}

static void emit_failed(w32_app *app, node_id id, const char *message)
{
    pam_desktop_media_event event = {.kind = PAM_DESKTOP_MEDIA_FAILED};
    event.message = str_from(message);
    emit_media(app, id, event, false);
}

/* `Backend::set_media`: brings the player of `id` to `wanted`. */
void media_apply(w32_app *app, node_id id, const pam_desktop_media_state *wanted)
{
    if (!app_borrow(app))
        return;
    w32_media *player = player_of(app, id);
    if (!player) {
        app_release(app);
        return;
    }
    bool had = player->has_state;
    pam_desktop_media_state previous = player->state;
    player->has_state = false;
    bool source_changed = !had || !same_source(&previous, wanted);
    bool seek_changed = had && previous.seek_serial != wanted->seek_serial;
    double seek = wanted->seek_position > 0.0 ? wanted->seek_position : 0.0;
    IMFMediaEngine *retired = NULL;
    char *failure = NULL;
    if (source_changed) {
        retired = player_detach(player);
        /* Whatever was to be resumed after a device loss belonged to the old source. */
        player->has_resume = false;
        player->start_at = seek;
        if (wanted->source_kind != PAM_DESKTOP_MEDIA_SOURCE_NONE)
            failure = player_open(player, shared_of(app), &app->graphics, &app->mailbox, wanted);
    }
    player->play_when_ready = wanted->playing;
    player->fit = wanted->fit;
    player->controls = wanted->controls;
    apply_live(player, wanted, had && !source_changed ? &previous : NULL);
    /* An engine reopening after a device loss resumes with what is wanted now. */
    if (player->has_resume) {
        player->resume_playing = wanted->playing;
        if (seek_changed)
            player->resume_position = seek;
    }
    IMFMediaEngine *engine = player->engine;
    if (engine) {
        if (seek_changed && !source_changed) {
            if (player->ready) {
                IMFMediaEngine_SetCurrentTime(engine, seek);
                player->awaiting_frame = FRAME_WAIT_TICKS;
            } else {
                player->start_at = seek;
            }
        }
        if (player->ready && is_playing(player) != wanted->playing) {
            if (wanted->playing) {
                /* A finished media restarts from the beginning. */
                if (IMFMediaEngine_IsEnded(engine))
                    IMFMediaEngine_SetCurrentTime(engine, 0.0);
                IMFMediaEngine_Play(engine);
            } else {
                IMFMediaEngine_Pause(engine);
            }
        }
    }
    if (had)
        str_clear(&previous.source);
    player->state = *wanted;
    player->state.source = str_dup(wanted->source);
    player->has_state = true;
    scene_damage_view(&app->scene, id);
    app_request_tick(app);
    app_release(app);
    if (retired)
        shut_down(retired);
    if (failure) {
        emit_failed(app, id, failure);
        free(failure);
    }
}

/* `Backend::media_position`. */
bool media_position(w32_app *app, node_id id, double *position, double *duration)
{
    bool found = false;
    if (app_borrow(app)) {
        w32_media *player = player_of(app, id);
        found = player && player_position(player, position, duration);
        app_release(app);
    }
    return found;
}

/* Releases the player of a destroyed view. */
void media_release(w32_app *app, w32_media *player)
{
    IMFMediaEngine *engine = player_detach(player);
    if (engine)
        shut_down(engine);
    state_clear(player);
    free(player);
}

static char *error_text(uintptr_t code, uint32_t detail)
{
    const char *reason;
    switch ((int)code) {
    case MF_MEDIA_ENGINE_ERR_ABORTED: reason = "aborted"; break;
    case MF_MEDIA_ENGINE_ERR_NETWORK: reason = "network error"; break;
    case MF_MEDIA_ENGINE_ERR_DECODE: reason = "decoding error"; break;
    case MF_MEDIA_ENGINE_ERR_SRC_NOT_SUPPORTED: reason = "source not supported"; break;
    case MF_MEDIA_ENGINE_ERR_ENCRYPTED: reason = "encrypted media"; break;
    default: reason = "unknown error"; break;
    }
    char *text = malloc(96);
    snprintf(text, 96, "Media playback failed (%s, 0x%08X)", reason, detail);
    return text;
}

/* An engine event, delivered on the UI thread. */
void media_on_engine_event(w32_app *app, uint64_t token, uint32_t event, uintptr_t first, uint32_t second)
{
    if (!app_borrow(app))
        return;
    node_id id = 0;
    w32_media *player = NULL;
    for (size_t i = 0; i < app->scene.players.len && token; i++) {
        w32_media *candidate = player_of(app, app->scene.players.data[i]);
        if (candidate && candidate->token == token) {
            id = app->scene.players.data[i];
            player = candidate;
            break;
        }
    }
    if (!player || !player->engine) {
        app_release(app);
        return;
    }
    pam_desktop_media_event events[2];
    size_t count = 0;
    char *failure = NULL;
    /* Whether the picture or the controls may have changed. */
    bool repaint = false;
    IMFMediaEngine *engine = player->engine;
    switch (event) {
    case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA:
        if (!player->ready) {
            player->ready = true;
            DWORD width = 0, height = 0;
            if (IMFMediaEngine_HasVideo(engine))
                IMFMediaEngine_GetNativeVideoSize(engine, &width, &height);
            player->natural_width = width;
            player->natural_height = height;
            double duration = IMFMediaEngine_GetDuration(engine);
            player->duration = isfinite(duration) ? (duration > 0.0 ? duration : 0.0) : 0.0;
            if (app->graphics.device)
                create_frame(player, app->graphics.device);
            /* After a device loss the application already knows the media. */
            bool resumed = player->has_resume;
            player->has_resume = false;
            if (!resumed) {
                pam_desktop_media_event ready = {.kind = PAM_DESKTOP_MEDIA_READY};
                ready.width = width;
                ready.height = height;
                ready.duration = player->duration;
                events[count++] = ready;
            }
            double start = resumed ? player->resume_position : player->start_at;
            if (start > 0.0)
                IMFMediaEngine_SetCurrentTime(engine, start);
            if (resumed ? player->resume_playing : player->play_when_ready)
                IMFMediaEngine_Play(engine);
            player->awaiting_frame = FRAME_WAIT_TICKS;
            repaint = true;
        }
        break;
    case MF_MEDIA_ENGINE_EVENT_LOADEDDATA:
    case MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY:
    case MF_MEDIA_ENGINE_EVENT_SEEKED:
        player->awaiting_frame = FRAME_WAIT_TICKS;
        repaint = true;
        break;
    case MF_MEDIA_ENGINE_EVENT_PLAYING:
        /* `Playing` is only reported for the transport controls (see
           `press`): echoing the application's own commands back, late,
           would make it toggle them again. */
        if (player->buffering) {
            player->buffering = false;
            events[count++] = (pam_desktop_media_event){.kind = PAM_DESKTOP_MEDIA_BUFFERING, .flag = false};
        }
        repaint = true;
        break;
    case MF_MEDIA_ENGINE_EVENT_PAUSE: repaint = true; break;
    case MF_MEDIA_ENGINE_EVENT_WAITING:
    case MF_MEDIA_ENGINE_EVENT_BUFFERINGSTARTED:
        if (!player->buffering) {
            player->buffering = true;
            events[count++] = (pam_desktop_media_event){.kind = PAM_DESKTOP_MEDIA_BUFFERING, .flag = true};
        }
        break;
    case MF_MEDIA_ENGINE_EVENT_CANPLAY:
    case MF_MEDIA_ENGINE_EVENT_BUFFERINGENDED:
        if (player->buffering) {
            player->buffering = false;
            events[count++] = (pam_desktop_media_event){.kind = PAM_DESKTOP_MEDIA_BUFFERING, .flag = false};
        }
        break;
    case MF_MEDIA_ENGINE_EVENT_ENDED:
        /* A looping engine restarts by itself and never ends. */
        if (!IMFMediaEngine_GetLoop(engine))
            events[count++] = (pam_desktop_media_event){.kind = PAM_DESKTOP_MEDIA_ENDED};
        repaint = true;
        break;
    case MF_MEDIA_ENGINE_EVENT_ERROR:
        /* The engine of a lost device fails on its way out: that player is
           being reopened, not broken. */
        if (!player->has_resume)
            failure = error_text(first, second);
        break;
    default: break;
    }
    if (repaint)
        /* Painting the player asks for the frames it needs. */
        scene_damage_view(&app->scene, id);
    app_release(app);
    for (size_t i = 0; i < count; i++)
        emit_media(app, id, events[i], false);
    if (failure) {
        emit_failed(app, id, failure);
        free(failure);
    }
}

/* One vertical blank: players pull the frame that is due. Returns whether
   any player needs the next blank too. Runs inside the state borrow. */
bool media_tick(w32_app *app)
{
    bool again = false;
    for (size_t index = 0; index < app->scene.players.len; index++) {
        node_id id = app->scene.players.data[index];
        /* A player nobody can see (hidden, or in a minimized window) pulls no
           frames; painting it again resumes them. */
        window_id window;
        w32_window *entry = scene_window_of(&app->scene, id, &window) ? scene_window(&app->scene, window) : NULL;
        if (!entry || entry->state.minimized || !scene_is_shown(&app->scene, id))
            continue;
        w32_media *player = player_of(app, id);
        if (!player || !player->ready || !player->engine)
            continue;
        bool playing = is_playing(player);
        bool changed = false, first_frame = false;
        if (player->texture) {
            if (pull_frame(player)) {
                player->has_frame = true;
                player->awaiting_frame = 0;
                first_frame = !player->rendered;
                player->rendered = true;
                changed = true;
            } else if (!playing && player->awaiting_frame > 0) {
                /* Paused: the frame of a load or seek arrives a little later. */
                player->awaiting_frame--;
                again = true;
            }
            again |= playing;
        }
        /* The seek bar follows playback while the controls show. */
        if (playing && controls_visible(player)) {
            changed = true;
            again = true;
        }
        /* A scrub that got ahead of the engine seeks once the engine is free. */
        if (scrub_pending(player)) {
            seek_scrub(player, false);
            again = true;
        }
        if (first_frame)
            emit_media(app, id, (pam_desktop_media_event){.kind = PAM_DESKTOP_MEDIA_RENDERED}, true);
        if (changed)
            scene_damage_view(&app->scene, id);
    }
    return again;
}

static bool has_player(w32_app *app, node_id id)
{
    w32_view *view = scene_view(&app->scene, id);
    return view && view->media;
}

/* The pointer moved: controls show on the player under it. Runs inside the
   state borrow. */
void media_hover(w32_app *app, window_id window, point position)
{
    w32_window *entry = scene_window(&app->scene, window);
    node_vec path = {0};
    if (entry) {
        path = entry->path;
        entry->path = (node_vec){0};
    }
    if (position.x >= 0.0f) {
        if (!path.len)
            scene_hit_path(&app->scene, window, position, &path);
    } else {
        path.len = 0;
    }
    bool has_hovered = false;
    node_id hovered = 0;
    for (size_t i = path.len; i-- > 0;) {
        if (has_player(app, path.data[i])) {
            hovered = path.data[i];
            has_hovered = true;
            break;
        }
    }
    node_vec changed = {0};
    for (size_t i = 0; i < app->scene.players.len; i++) {
        node_id id = app->scene.players.data[i];
        w32_media *player = player_of(app, id);
        if (!player)
            continue;
        bool now = has_hovered && hovered == id;
        if (player->hovered != now) {
            player->hovered = now;
            if (player->controls)
                VEC_PUSH(changed, id);
        }
    }
    entry = scene_window(&app->scene, window);
    if (entry) {
        VEC_FREE(entry->path);
        entry->path = path;
    } else {
        VEC_FREE(path);
    }
    if (changed.len) {
        for (size_t i = 0; i < changed.len; i++)
            scene_damage_view(&app->scene, changed.data[i]);
        app_request_tick(app);
    }
    VEC_FREE(changed);
}

static bool local_point(w32_app *app, node_id id, point position, point *out)
{
    window_id window;
    affine transform, inverse;
    if (!scene_world_transform(&app->scene, id, &window, &transform) || !affine_invert(&transform, &inverse))
        return false;
    *out = affine_apply(&inverse, position);
    return true;
}

/* A primary press: the transport controls take it when it lands on them.
   Runs inside the state borrow. */
media_press media_press_at(w32_app *app, const node_id *path, size_t count, point position, node_id *scrub_id)
{
    bool found = false;
    node_id id = 0;
    for (size_t i = count; i-- > 0;) {
        if (has_player(app, path[i])) {
            id = path[i];
            found = true;
            break;
        }
    }
    point local;
    if (!found || !local_point(app, id, position, &local))
        return MEDIA_MISSED;
    w32_view *view = scene_view(&app->scene, id);
    if (!view || !view->media)
        return MEDIA_MISSED;
    size2 size = rect_size(view->frame);
    w32_media *player = view->media;
    controls_layout layout;
    if (!controls_visible(player) || !controls_layout_new(size, &layout) || !rect_contains(layout.bar, local))
        return MEDIA_MISSED;
    IMFMediaEngine *engine = player->engine;
    if (!engine)
        return MEDIA_TAKEN;
    double duration = player->duration;
    bool has_toggled = false, toggled = false, scrubbing = false;
    scrub fresh = {0};
    if (rect_contains(layout.play, local)) {
        if (IMFMediaEngine_IsPaused(engine) || IMFMediaEngine_IsEnded(engine)) {
            if (IMFMediaEngine_IsEnded(engine))
                IMFMediaEngine_SetCurrentTime(engine, 0.0);
            IMFMediaEngine_Play(engine);
            toggled = true;
        } else {
            IMFMediaEngine_Pause(engine);
            toggled = false;
        }
        has_toggled = true;
    } else if (rect_contains(layout.mute, local)) {
        IMFMediaEngine_SetMuted(engine, !IMFMediaEngine_GetMuted(engine));
    } else if (local.x >= layout.track.x - 4.0f && local.x <= rect_right(layout.track) + 4.0f && duration > 0.0 &&
               layout.track.width > 0.0f) {
        float fraction = clampf((local.x - layout.track.x) / layout.track.width, 0.0f, 1.0f);
        IMFMediaEngine_SetCurrentTime(engine, duration * (double)fraction);
        /* The press already sought: moves seek from here on. */
        fresh = (scrub){fraction, fraction, 1.0f / layout.track.width};
        scrubbing = true;
    }
    player->has_scrub = scrubbing;
    player->scrub = fresh;
    player->awaiting_frame = FRAME_WAIT_TICKS;
    if (has_toggled) {
        player->play_when_ready = toggled;
        /* The user played or paused with the controls: the application follows. */
        emit_media(app, id, (pam_desktop_media_event){.kind = PAM_DESKTOP_MEDIA_PLAYING, .flag = toggled}, true);
    }
    scene_damage_view(&app->scene, id);
    app_request_tick(app);
    if (scrubbing) {
        *scrub_id = id;
        return MEDIA_SCRUB;
    }
    return MEDIA_TAKEN;
}

/* The pointer that holds the seek bar of a player moved to `position` (NULL
   when the capture was lost: the bar stays where the pointer last was).
   `last` ends the scrub. Runs inside the state borrow. */
void media_scrub(w32_app *app, node_id id, const point *position, bool last)
{
    point local;
    bool has_local = position && local_point(app, id, *position, &local);
    w32_view *view = scene_view(&app->scene, id);
    if (!view || !view->media)
        return;
    size2 size = rect_size(view->frame);
    w32_media *player = view->media;
    /* A scrub ends on its own when the media is replaced under it. */
    if (!player->has_scrub)
        return;
    controls_layout layout;
    if (has_local && controls_layout_new(size, &layout) && layout.track.width > 0.0f) {
        player->scrub.fraction = clampf((local.x - layout.track.x) / layout.track.width, 0.0f, 1.0f);
        player->scrub.step = 1.0f / layout.track.width;
    }
    seek_scrub(player, last);
    if (last)
        player->has_scrub = false;
    scene_damage_view(&app->scene, id);
    app_request_tick(app);
}

/* The graphics device was lost: frames and decoders died with it. The
   engines are retired here and opened again by `recover`. Runs inside the
   state borrow. */
void media_device_lost(w32_app *app)
{
    w32_media_shared *shared = shared_of(app);
    RELEASE(shared->manager);
    for (size_t i = 0; i < app->scene.players.len; i++) {
        w32_media *player = player_of(app, app->scene.players.data[i]);
        if (!player || !player->engine)
            continue;
        double time, duration;
        double position = player->start_at;
        bool playing = player->play_when_ready;
        if (player_position(player, &time, &duration)) {
            position = time;
            playing = is_playing(player);
        }
        IMFMediaEngine *engine = player_detach(player);
        if (engine)
            VEC_PUSH(shared->retired, engine);
        player->has_resume = true;
        player->resume_position = position;
        player->resume_playing = playing;
    }
}

/* Opens the players again after a device loss. Runs outside any state borrow. */
void media_recover(w32_app *app)
{
    if (!app_borrow(app))
        return;
    w32_media_shared *shared = shared_of(app);
    engine_vec retired = shared->retired;
    shared->retired = (engine_vec){0};
    VEC(node_id) failed_ids = {0};
    VEC(char *) failures = {0};
    for (size_t i = 0; i < app->scene.players.len; i++) {
        node_id id = app->scene.players.data[i];
        w32_media *player = player_of(app, id);
        if (!player || !player->has_resume || player->engine)
            continue;
        if (!player->has_state || player->state.source_kind == PAM_DESKTOP_MEDIA_SOURCE_NONE)
            continue;
        char *failure = player_open(player, shared, &app->graphics, &app->mailbox, &player->state);
        if (!failure) {
            apply_live(player, &player->state, NULL);
        } else {
            player->has_resume = false;
            VEC_PUSH(failed_ids, id);
            VEC_PUSH(failures, failure);
        }
    }
    app_release(app);
    for (size_t i = 0; i < retired.len; i++)
        shut_down(retired.data[i]);
    VEC_FREE(retired);
    for (size_t i = 0; i < failures.len; i++) {
        emit_failed(app, failed_ids.data[i], failures.data[i]);
        free(failures.data[i]);
    }
    VEC_FREE(failures);
    VEC_FREE(failed_ids);
}

/* Stops Media Foundation at application shutdown. */
void media_shutdown(w32_app *app)
{
    if (!app_borrow(app))
        return;
    w32_media_shared *shared = shared_of(app);
    engine_vec engines = shared->retired;
    shared->retired = (engine_vec){0};
    for (size_t i = 0; i < app->scene.players.len; i++) {
        w32_media *player = player_of(app, app->scene.players.data[i]);
        IMFMediaEngine *engine = player ? player_detach(player) : NULL;
        if (engine)
            VEC_PUSH(engines, engine);
    }
    RELEASE(shared->factory);
    RELEASE(shared->manager);
    bool started = shared->started;
    shared->started = false;
    app_release(app);
    for (size_t i = 0; i < engines.len; i++)
        shut_down(engines.data[i]);
    VEC_FREE(engines);
    /* Balances the MFStartup of `shared_prepare`, after every engine was
       shut down. */
    if (started)
        MFShutdown();
}
