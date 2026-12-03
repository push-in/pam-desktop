/* gfx.rs: the Direct3D 11 / Direct2D 1.1 device, offscreen contexts, the
 * effects backdrops use, and the flip-model swap chain of a window. */
#include "w32.h"


static void configure_context(ID2D1DeviceContext *context)
{
    D2(ID2D1DeviceContext, context, SetUnitMode, D2D1_UNIT_MODE_DIPS);
    D2(ID2D1DeviceContext, context, SetTextAntialiasMode, D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
}

static HRESULT create_d3d(D3D_DRIVER_TYPE driver, UINT flags, ID3D11Device **device, ID3D11DeviceContext **context)
{
    static const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                               D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    *device = NULL;
    *context = NULL;
    HRESULT hr = D3D11CreateDevice(NULL, driver, NULL, flags, levels, 4, D3D11_SDK_VERSION, device, NULL, context);
    if (SUCCEEDED(hr) && (!*device || !*context)) {
        RELEASE(*device);
        RELEASE(*context);
        hr = E_FAIL;
    }
    return hr;
}

static void device_free(w32_device *device)
{
    if (!device)
        return;
    for (size_t i = 0; i < device->offscreen.len; i++)
        RELEASE(device->offscreen.data[i]);
    VEC_FREE(device->offscreen);
    RELEASE(device->backdrop);
    RELEASE(device->backdrop_composite);
    RELEASE(device->backdrop_matrix);
    RELEASE(device->brush);
    RELEASE(device->context);
    RELEASE(device->d2d);
    RELEASE(device->dxgi_factory);
    RELEASE(device->d3d_context);
    RELEASE(device->d3d);
    free(device);
}

static HRESULT device_new(ID2D1Factory1 *factory, w32_device **out)
{
    static const struct {
        D3D_DRIVER_TYPE driver;
        UINT flags;
        bool video;
    } attempts[] = {
        {D3D_DRIVER_TYPE_HARDWARE, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, true},
        {D3D_DRIVER_TYPE_HARDWARE, D3D11_CREATE_DEVICE_BGRA_SUPPORT, false},
        {D3D_DRIVER_TYPE_WARP, D3D11_CREATE_DEVICE_BGRA_SUPPORT, false},
    };
    w32_device *device = calloc(1, sizeof *device);
    HRESULT hr = E_FAIL;
    bool created = false;
    for (size_t i = 0; i < 3; i++) {
        hr = create_d3d(attempts[i].driver, attempts[i].flags, &device->d3d, &device->d3d_context);
        if (SUCCEEDED(hr)) {
            device->video = attempts[i].video;
            created = true;
            break;
        }
    }
    if (!created) {
        free(device);
        return hr;
    }
    ID3D11Multithread *multithread = NULL;
    if (SUCCEEDED(ID3D11DeviceContext_QueryInterface(device->d3d_context, &PD_IID_ID3D11Multithread,
                                                     (void **)&multithread)) ||
        SUCCEEDED(ID3D11Device_QueryInterface(device->d3d, &PD_IID_ID3D11Multithread, (void **)&multithread))) {
        ID3D11Multithread_SetMultithreadProtected(multithread, TRUE);
        RELEASE(multithread);
    }
    IDXGIDevice *dxgi_device = NULL;
    IDXGIAdapter *adapter = NULL;
    hr = ID3D11Device_QueryInterface(device->d3d, &PD_IID_IDXGIDevice, (void **)&dxgi_device);
    if (SUCCEEDED(hr))
        hr = IDXGIDevice_GetAdapter(dxgi_device, &adapter);
    if (SUCCEEDED(hr))
        hr = IDXGIAdapter_GetParent(adapter, &PD_IID_IDXGIFactory2, (void **)&device->dxgi_factory);
    if (SUCCEEDED(hr))
        hr = D2(ID2D1Factory1, factory, CreateDevice, dxgi_device, (void **)&device->d2d);
    if (SUCCEEDED(hr))
        hr = D2(ID2D1Device, device->d2d, CreateDeviceContext, D2D1_DEVICE_CONTEXT_OPTIONS_NONE, (void **)&device->context);
    if (SUCCEEDED(hr)) {
        configure_context(device->context);
        D2D1_COLOR_F black = color_f(COLOR_BLACK);
        hr = D2(ID2D1DeviceContext, device->context, CreateSolidColorBrush, &black, NULL, (void **)&device->brush);
    }
    RELEASE(adapter);
    RELEASE(dxgi_device);
    if (FAILED(hr)) {
        device_free(device);
        return hr;
    }
    *out = device;
    return S_OK;
}

bool device_is_removed(w32_device *device) { return FAILED(ID3D11Device_GetDeviceRemovedReason(device->d3d)); }

ID2D1DeviceContext *device_offscreen(w32_device *device, size_t depth)
{
    while (device->offscreen.len <= depth) {
        ID2D1DeviceContext *context = NULL;
        if (FAILED(D2(ID2D1Device, device->d2d, CreateDeviceContext, D2D1_DEVICE_CONTEXT_OPTIONS_NONE, (void **)&context)))
            return NULL;
        configure_context(context);
        VEC_PUSH(device->offscreen, context);
    }
    return device->offscreen.data[depth];
}

ID2D1Effect *device_backdrop_blur(w32_device *device)
{
    if (!device->backdrop) {
        ID2D1Effect *effect = NULL;
        if (FAILED(D2(ID2D1DeviceContext, device->context, CreateEffect, &PD_CLSID_D2D1GaussianBlur, (void **)&effect)))
            return NULL;
        UINT32 mode = D2D1_BORDER_MODE_SOFT;
        if (FAILED(D2(ID2D1Effect, effect, SetValue, D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_PROPERTY_TYPE_UNKNOWN,
                       (const BYTE *)&mode, sizeof mode))) {
            RELEASE(effect);
            return NULL;
        }
        device->backdrop = effect;
    }
    return device->backdrop;
}

bool device_backdrop_fill(w32_device *device)
{
    if (!device->backdrop_composite) {
        ID2D1Effect *composite = NULL, *matrix = NULL;
        if (FAILED(D2(ID2D1DeviceContext, device->context, CreateEffect, &PD_CLSID_D2D1Composite, (void **)&composite)))
            return false;
        if (FAILED(D2(ID2D1Effect, composite, SetInputCount, 2)) ||
            FAILED(D2(ID2D1DeviceContext, device->context, CreateEffect, &PD_CLSID_D2D1ColorMatrix, (void **)&matrix))) {
            RELEASE(composite);
            return false;
        }
        device->backdrop_composite = composite;
        device->backdrop_matrix = matrix;
    }
    return true;
}

void device_release_backdrop(w32_device *device)
{
    if (device->backdrop)
        D2(ID2D1Effect, device->backdrop, SetInput, 0, NULL, TRUE);
    if (device->backdrop_composite) {
        D2(ID2D1Effect, device->backdrop_composite, SetInput, 0, NULL, TRUE);
        D2(ID2D1Effect, device->backdrop_composite, SetInput, 1, NULL, TRUE);
        D2(ID2D1Effect, device->backdrop_matrix, SetInput, 0, NULL, TRUE);
    }
}

ID2D1Brush *device_solid(w32_device *device, color c)
{
    D2D1_COLOR_F value = color_f(c);
    D2(ID2D1SolidColorBrush, device->brush, SetColor, &value);
    return (ID2D1Brush *)device->brush;
}

HRESULT device_create_target_bitmap(w32_device *device, uint32_t width, uint32_t height, float dpi,
                                    ID2D1Bitmap1 **out)
{
    D2D1_BITMAP_PROPERTIES1 properties = {
        {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED}, dpi, dpi, D2D1_BITMAP_OPTIONS_TARGET, NULL};
    D2D1_SIZE_U size = {width ? width : 1, height ? height : 1};
    return D2(ID2D1DeviceContext, device->context, CreateBitmap, size, NULL, 0, &properties, (void **)out);
}

HRESULT device_create_pixel_bitmap(w32_device *device, uint32_t width, uint32_t height, uint32_t stride,
                                   const uint8_t *pixels, size_t len, ID2D1Bitmap1 **out)
{
    if (width == 0 || height == 0 || (size_t)stride * height > len)
        return E_INVALIDARG;
    D2D1_BITMAP_PROPERTIES1 properties = {
        {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED}, 96.0f, 96.0f, D2D1_BITMAP_OPTIONS_NONE, NULL};
    D2D1_SIZE_U size = {width, height};
    return D2(ID2D1DeviceContext, device->context, CreateBitmap, size, pixels, stride, &properties, (void **)out);
}

/* ---- Graphics --------------------------------------------------------------- */

HRESULT graphics_new(w32_graphics *g)
{
    memset(g, 0, sizeof *g);
    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, &PD_IID_ID2D1Factory1, NULL, (void **)&g->factory);
    if (FAILED(hr))
        return hr;
    hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, &PD_IID_IDWriteFactory, (IUnknown **)&g->dwrite);
    if (FAILED(hr)) {
        RELEASE(g->factory);
        return hr;
    }
    D2D1_STROKE_STYLE_PROPERTIES stroke = {D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                           D2D1_LINE_JOIN_ROUND, 10.0f, D2D1_DASH_STYLE_SOLID, 0.0f};
    hr = D2(ID2D1Factory1, g->factory, CreateStrokeStyle_v1, &stroke, NULL, 0, (void **)&g->round_stroke);
    if (SUCCEEDED(hr)) {
        D2D1_STROKE_STYLE_PROPERTIES path = stroke;
        path.startCap = D2D1_CAP_STYLE_FLAT;
        path.endCap = D2D1_CAP_STYLE_FLAT;
        hr = D2(ID2D1Factory1, g->factory, CreateStrokeStyle_v1, &path, NULL, 0, (void **)&g->path_stroke);
    }
    if (FAILED(hr)) {
        graphics_free(g);
        return hr;
    }
    if (FAILED(device_new(g->factory, &g->device)))
        g->device = NULL;
    g->generation = 1;
    return S_OK;
}

void graphics_free(w32_graphics *g)
{
    device_free(g->device);
    g->device = NULL;
    RELEASE(g->path_stroke);
    RELEASE(g->round_stroke);
    RELEASE(g->dwrite);
    RELEASE(g->factory);
}

bool graphics_ensure_device(w32_graphics *g)
{
    if (!g->device) {
        if (SUCCEEDED(device_new(g->factory, &g->device)))
            g->generation++;
        else
            g->device = NULL;
    }
    return g->device != NULL;
}

void graphics_lose_device(w32_graphics *g)
{
    device_free(g->device);
    g->device = NULL;
    g->generation++;
}

/* ---- Surface ------------------------------------------------------------------ */

HRESULT surface_new(w32_graphics *graphics, HWND hwnd, uint32_t width, uint32_t height, w32_surface **out)
{
    w32_device *device = graphics->device;
    if (!device)
        return E_FAIL;
    DXGI_SWAP_CHAIN_DESC1 description = {0};
    description.Width = width ? width : 1;
    description.Height = height ? height : 1;
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.BufferCount = 2;
    description.Scaling = DXGI_SCALING_NONE;
    description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    description.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    IDXGISwapChain1 *swap_chain = NULL;
    HRESULT hr = IDXGIFactory2_CreateSwapChainForHwnd(device->dxgi_factory, (IUnknown *)device->d3d, hwnd,
                                                      &description, NULL, NULL, &swap_chain);
    if (FAILED(hr))
        return hr;
    IDXGIFactory2_MakeWindowAssociation(device->dxgi_factory, hwnd, DXGI_MWA_NO_ALT_ENTER);
    w32_surface *surface = calloc(1, sizeof *surface);
    surface->swap_chain = swap_chain;
    surface->width = description.Width;
    surface->height = description.Height;
    surface->generation = graphics->generation;
    *out = surface;
    return S_OK;
}

void surface_free(w32_surface *surface)
{
    if (!surface)
        return;
    RELEASE(surface->target);
    RELEASE(surface->swap_chain);
    free(surface);
}

HRESULT surface_resize(w32_surface *surface, uint32_t width, uint32_t height)
{
    width = width ? width : 1;
    height = height ? height : 1;
    if (width == surface->width && height == surface->height)
        return S_OK;
    RELEASE(surface->target);
    surface->presented = false;
    HRESULT hr = IDXGISwapChain1_ResizeBuffers(surface->swap_chain, 0, width, height, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr))
        return hr;
    surface->width = width;
    surface->height = height;
    return S_OK;
}

/* Returns a new reference (`target.clone()`), released by the caller. */
HRESULT surface_target(w32_surface *surface, w32_device *device, float dpi, ID2D1Bitmap1 **out)
{
    if (surface->target) {
        IUnknown_AddRef((IUnknown *)surface->target);
        *out = surface->target;
        return S_OK;
    }
    D2D1_BITMAP_PROPERTIES1 properties = {{DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE},
                                          dpi,
                                          dpi,
                                          D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                          NULL};
    IDXGISurface *buffer = NULL;
    HRESULT hr = IDXGISwapChain1_GetBuffer(surface->swap_chain, 0, &PD_IID_IDXGISurface, (void **)&buffer);
    if (FAILED(hr))
        return hr;
    hr = D2(ID2D1DeviceContext, device->context, CreateBitmapFromDxgiSurface, buffer, &properties, (void **)&surface->target);
    RELEASE(buffer);
    if (FAILED(hr))
        return hr;
    IUnknown_AddRef((IUnknown *)surface->target);
    *out = surface->target;
    return S_OK;
}
