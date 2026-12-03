/* accessibility.rs: UI Automation over the retained view tree.
 *
 * The window answers `WM_GETOBJECT` with a fragment root; every exposed view
 * is a fragment created on demand (providers hold a node id, never a pointer
 * into the scene). UI Automation is asked to call on the UI thread
 * (`ProviderOptions_UseComThreading`), where the scene lives. Native text
 * controls and web views bring their own providers and are left out of this
 * tree.
 *
 * The providers are plain C COM objects: one allocation per provider with
 * one vtable pointer per interface, recovered with `CONTAINER`. */
#include "w32.h"

#include <oleacc.h>
#include <uiautomation.h>

#define CONTAINER(pointer, type, member) ((type *)((char *)(pointer) - offsetof(type, member)))

static const GUID PD_Name_Property_GUID = {0xc3a6921b, 0x4a99, 0x44f1, {0xbc, 0xa6, 0x61, 0x18, 0x70, 0x52, 0xc4, 0x31}};
static const GUID PD_CLSID_AccPropServices = {0xb5f8350b, 0x0548, 0x48b1, {0xa6, 0xee, 0x88, 0xbd, 0x00, 0xb4, 0xa5, 0xe7}};
static const GUID PD_IID_IAccPropServices = {0x6e26e776, 0x04f0, 0x495d, {0x80, 0xe4, 0x33, 0x30, 0x35, 0x2e, 0x31, 0x69}};
static const GUID PD_IID_IAgileObject = {0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};
static const GUID PD_IID_IRawElementProviderSimple = {
    0xd6dd68d1, 0x86fd, 0x4332, {0x86, 0x66, 0x9a, 0xbe, 0xde, 0xa2, 0xd2, 0x4c}};
static const GUID PD_IID_IRawElementProviderFragment = {
    0xf7063da8, 0x8359, 0x439c, {0x92, 0x97, 0xbb, 0xc5, 0x29, 0x9a, 0x7d, 0x87}};
static const GUID PD_IID_IRawElementProviderFragmentRoot = {
    0x620ce2a5, 0xab8f, 0x40a9, {0x86, 0xcb, 0xde, 0x3c, 0x75, 0x59, 0x9b, 0x58}};
static const GUID PD_IID_IInvokeProvider = {0x54fcb24b, 0xe18e, 0x47a2, {0xb4, 0xd3, 0xec, 0xcb, 0xe7, 0x75, 0x99, 0xa2}};
static const GUID PD_IID_IToggleProvider = {0x56d00bd0, 0xc4f4, 0x433c, {0xa8, 0x36, 0x1a, 0x52, 0xa5, 0x7e, 0x08, 0x92}};
static const GUID PD_IID_ISelectionItemProvider = {
    0x2acad808, 0xb2d4, 0x452d, {0xa4, 0x07, 0x91, 0xff, 0x1a, 0xd1, 0x67, 0xb2}};
static const GUID PD_IID_IExpandCollapseProvider = {
    0xd847d3a5, 0xcab0, 0x4a98, {0x8c, 0x32, 0xec, 0xb4, 0x5c, 0x59, 0xad, 0x24}};
static const GUID PD_IID_IRangeValueProvider = {
    0x36dc7aef, 0x33e6, 0x4691, {0xaf, 0xe1, 0x2b, 0xe7, 0x27, 0x4b, 0x3d, 0x33}};

#define E_UNAVAILABLE ((HRESULT)UIA_E_ELEMENTNOTAVAILABLE)
#define E_INVALID_OPERATION ((HRESULT)UIA_E_INVALIDOPERATION)
#define E_NOT_ENABLED ((HRESULT)UIA_E_ELEMENTNOTENABLED)

/* ---- the exposed tree ---------------------------------------------------------- */

/* Neither the view nor anything inside it is exposed. */
static bool subtree_hidden(const w32_view *view)
{
    return !view->layer.visible || (view->accessibility && view->accessibility->hide_descendants);
}

/* Whether a view is an element of the tree (its children are in any case,
   promoted to its parent when it is not). */
static bool exposed(const w32_view *view)
{
    /* Native controls and web pages describe themselves through their own windows. */
    return !view->input && !view->web && !(view->accessibility && view->accessibility->hidden);
}

static void collect_children(const w32_scene *scene, const node_id *children, size_t count, node_vec *out,
                             size_t depth)
{
    for (size_t i = 0; i < count; i++) {
        const w32_view *view = scene_view(scene, children[i]);
        if (!view || subtree_hidden(view) || depth > 256)
            continue;
        if (exposed(view))
            VEC_PUSH(*out, children[i]);
        else
            collect_children(scene, view->children.data, view->children.len, out, depth + 1);
    }
}

/* Exposed children of an element (`has_node` false is the window root). */
static void children_of(const w32_scene *scene, window_id window, bool has_node, node_id node, node_vec *out)
{
    if (has_node) {
        const w32_view *view = scene_view(scene, node);
        if (view)
            collect_children(scene, view->children.data, view->children.len, out, 0);
        return;
    }
    const w32_window *entry = scene_window(scene, window);
    if (!entry)
        return;
    node_vec layers = {0};
    if (entry->has_root)
        VEC_PUSH(layers, entry->root);
    for (size_t i = 0; i < entry->overlays.len; i++)
        VEC_PUSH(layers, entry->overlays.data[i]);
    collect_children(scene, layers.data, layers.len, out, 0);
    VEC_FREE(layers);
}

/* The exposed parent of a view: true with *has_parent false is the window
   root; false means the view is not in a window. */
static bool parent_of(const w32_scene *scene, node_id id, bool *has_parent, node_id *parent)
{
    const w32_view *current = scene_view(scene, id);
    if (!current)
        return false;
    for (int i = 0; i < 4096; i++) {
        if (!current->has_parent) {
            *has_parent = false;
            return current->has_layer_of;
        }
        const w32_view *view = scene_view(scene, current->parent);
        if (!view)
            return false;
        if (exposed(view)) {
            *has_parent = true;
            *parent = current->parent;
            return true;
        }
        current = view;
    }
    return false;
}

/* The accessible name: the label, or the text the view shows (malloc'ed). */
static char *name_of(const w32_view *view)
{
    if (view->accessibility && view->accessibility->label.len) {
        pam_desktop_str label = view->accessibility->label;
        char *name = malloc(label.len + 1);
        memcpy(name, label.ptr, label.len);
        name[label.len] = 0;
        return name;
    }
    char *text = view_plain_text(view);
    return text ? text : _strdup("");
}

static int control_type(const w32_view *view)
{
    const pam_desktop_accessibility *a = view->accessibility;
    /* A plain view that shows text is static text. */
    if (!a)
        return view->text ? UIA_TextControlTypeId : UIA_GroupControlTypeId;
    switch (a->role) {
    case PAM_DESKTOP_ROLE_BUTTON:
    case PAM_DESKTOP_ROLE_TOGGLE_BUTTON: return UIA_ButtonControlTypeId;
    case PAM_DESKTOP_ROLE_TEXT_INPUT: return UIA_EditControlTypeId;
    case PAM_DESKTOP_ROLE_IMAGE: return UIA_ImageControlTypeId;
    case PAM_DESKTOP_ROLE_SWITCH:
    case PAM_DESKTOP_ROLE_CHECKBOX: return UIA_CheckBoxControlTypeId;
    case PAM_DESKTOP_ROLE_SLIDER: return UIA_SliderControlTypeId;
    case PAM_DESKTOP_ROLE_COMBO_BOX: return UIA_ComboBoxControlTypeId;
    case PAM_DESKTOP_ROLE_HEADING:
    case PAM_DESKTOP_ROLE_TEXT: return UIA_TextControlTypeId;
    case PAM_DESKTOP_ROLE_LINK: return UIA_HyperlinkControlTypeId;
    case PAM_DESKTOP_ROLE_MENU: return UIA_MenuControlTypeId;
    case PAM_DESKTOP_ROLE_MENU_BAR: return UIA_MenuBarControlTypeId;
    case PAM_DESKTOP_ROLE_MENU_ITEM: return UIA_MenuItemControlTypeId;
    case PAM_DESKTOP_ROLE_PROGRESS_BAR: return UIA_ProgressBarControlTypeId;
    case PAM_DESKTOP_ROLE_RADIO: return UIA_RadioButtonControlTypeId;
    case PAM_DESKTOP_ROLE_SCROLL_BAR: return UIA_ScrollBarControlTypeId;
    case PAM_DESKTOP_ROLE_SPIN_BUTTON: return UIA_SpinnerControlTypeId;
    case PAM_DESKTOP_ROLE_TAB: return UIA_TabItemControlTypeId;
    case PAM_DESKTOP_ROLE_TAB_LIST: return UIA_TabControlTypeId;
    case PAM_DESKTOP_ROLE_TOOLBAR: return UIA_ToolBarControlTypeId;
    case PAM_DESKTOP_ROLE_GRID: return UIA_TableControlTypeId;
    case PAM_DESKTOP_ROLE_LIST: return UIA_ListControlTypeId;
    case PAM_DESKTOP_ROLE_LIST_ITEM: return UIA_ListItemControlTypeId;
    case PAM_DESKTOP_ROLE_DIALOG: return UIA_WindowControlTypeId;
    default: return UIA_GroupControlTypeId;
    }
}

/* Whether assistive technology should stop on the element (a bare layout box
   only exists in the raw tree). */
static bool is_control(const w32_view *view) { return view->accessibility || view->text || view->focusable; }

/* Whether the item is selected, for elements that are selection items: those
   with a selected state, and radio buttons (their checked state).
   PAM_DESKTOP_UNSET when it is not one. */
static int8_t selection_of(const pam_desktop_accessibility *a)
{
    if (a->selected != PAM_DESKTOP_UNSET)
        return a->selected;
    if (a->role == PAM_DESKTOP_ROLE_RADIO)
        return a->checked == PAM_DESKTOP_CHECKED_CHECKED;
    return PAM_DESKTOP_UNSET;
}

/* Whether the view is part of the tree assistive technology walks: exposed
   itself, in a window, and under no ancestor that hides it. */
static bool reachable(const w32_scene *scene, node_id id)
{
    const w32_view *view = scene_view(scene, id);
    if (!view || !exposed(view) || subtree_hidden(view))
        return false;
    const w32_view *current = view;
    for (int i = 0; i < 4096; i++) {
        if (!current->has_parent)
            return current->has_layer_of;
        const w32_view *parent = scene_view(scene, current->parent);
        if (!parent || subtree_hidden(parent))
            return false;
        current = parent;
    }
    return false;
}

/* Whether the default action (a press) makes sense for the element. */
static bool invokable(const w32_view *view)
{
    if (view->focusable)
        return true;
    if (!view->accessibility)
        return false;
    switch (view->accessibility->role) {
    case PAM_DESKTOP_ROLE_BUTTON:
    case PAM_DESKTOP_ROLE_LINK:
    case PAM_DESKTOP_ROLE_MENU_ITEM:
    case PAM_DESKTOP_ROLE_TAB:
    case PAM_DESKTOP_ROLE_LIST_ITEM: return true;
    default: return false;
    }
}

/* ---- providers ------------------------------------------------------------------- */

typedef struct root_provider {
    IRawElementProviderSimple simple;
    IRawElementProviderFragment fragment;
    IRawElementProviderFragmentRoot root;
    LONG refs;
    HWND hwnd;
    window_id window;
} root_provider;

typedef struct node_provider {
    IRawElementProviderSimple simple;
    IRawElementProviderFragment fragment;
    IInvokeProvider invoke;
    IToggleProvider toggle;
    ISelectionItemProvider selection;
    IExpandCollapseProvider expand;
    IRangeValueProvider range;
    LONG refs;
    HWND hwnd;
    window_id window;
    node_id node;
} node_provider;

static IRawElementProviderFragment *node_fragment(HWND hwnd, window_id window, node_id node);
static root_provider *root_new(HWND hwnd, window_id window);

static enum ProviderOptions options(void)
{
    /* Calls arrive on the thread that owns the scene. */
    return ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading;
}

/* The root provider of a window, created once so its identity is stable
   (AddRef'ed; NULL when the window is unknown or the state is busy). */
static root_provider *root_of(w32_app *app, HWND hwnd, window_id window)
{
    root_provider *root = NULL;
    if (app_borrow(app)) {
        w32_window *entry = scene_window(&app->scene, window);
        if (entry) {
            if (!entry->automation)
                entry->automation = &root_new(hwnd, window)->simple;
            root = CONTAINER(entry->automation, root_provider, simple);
            InterlockedIncrement(&root->refs);
        }
        app_release(app);
    }
    return root;
}

static HRESULT runtime_id(node_id node, SAFEARRAY **out)
{
    int parts[3] = {UiaAppendRuntimeId, (int)(uint32_t)(node & 0xFFFFFFFFu), (int)(uint32_t)(node >> 32)};
    SAFEARRAY *array = SafeArrayCreateVector(VT_I4, 0, 3);
    if (!array)
        return E_OUTOFMEMORY;
    for (LONG index = 0; index < 3; index++) {
        HRESULT hr = SafeArrayPutElement(array, &index, &parts[index]);
        if (FAILED(hr)) {
            SafeArrayDestroy(array);
            return hr;
        }
    }
    *out = array;
    return S_OK;
}

/* ---- root provider -------------------------------------------------------------------- */

static HRESULT root_query(root_provider *self, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &PD_IID_IRawElementProviderSimple) ||
        IsEqualGUID(iid, &PD_IID_IAgileObject))
        *out = &self->simple;
    else if (IsEqualGUID(iid, &PD_IID_IRawElementProviderFragment))
        *out = &self->fragment;
    else if (IsEqualGUID(iid, &PD_IID_IRawElementProviderFragmentRoot))
        *out = &self->root;
    else {
        *out = NULL;
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&self->refs);
    return S_OK;
}

static ULONG root_release(root_provider *self)
{
    LONG refs = InterlockedDecrement(&self->refs);
    if (!refs)
        free(self);
    return (ULONG)refs;
}

#define ROOT_UNKNOWN(prefix, Iface, member)                                                                            \
    static HRESULT STDMETHODCALLTYPE prefix##_query(Iface *This, REFIID iid, void **out)                               \
    {                                                                                                                  \
        return root_query(CONTAINER(This, root_provider, member), iid, out);                                           \
    }                                                                                                                  \
    static ULONG STDMETHODCALLTYPE prefix##_add_ref(Iface *This)                                                       \
    {                                                                                                                  \
        return (ULONG)InterlockedIncrement(&CONTAINER(This, root_provider, member)->refs);                             \
    }                                                                                                                  \
    static ULONG STDMETHODCALLTYPE prefix##_release(Iface *This)                                                       \
    {                                                                                                                  \
        return root_release(CONTAINER(This, root_provider, member));                                                   \
    }

ROOT_UNKNOWN(rs, IRawElementProviderSimple, simple)
ROOT_UNKNOWN(rf, IRawElementProviderFragment, fragment)
ROOT_UNKNOWN(rr, IRawElementProviderFragmentRoot, root)

static HRESULT STDMETHODCALLTYPE rs_options(IRawElementProviderSimple *This, enum ProviderOptions *out)
{
    *out = options();
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE rs_pattern(IRawElementProviderSimple *This, PATTERNID pattern, IUnknown **out)
{
    *out = NULL;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE rs_property(IRawElementProviderSimple *This, PROPERTYID property, VARIANT *out)
{
    /* The window's own provider (the host) answers for the root. */
    VariantInit(out);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE rs_host(IRawElementProviderSimple *This, IRawElementProviderSimple **out)
{
    return UiaHostProviderFromHwnd(CONTAINER(This, root_provider, simple)->hwnd, out);
}

static HRESULT STDMETHODCALLTYPE rf_navigate(IRawElementProviderFragment *This, enum NavigateDirection direction,
                                             IRawElementProviderFragment **out)
{
    root_provider *self = CONTAINER(This, root_provider, fragment);
    *out = NULL;
    w32_app *app = app_current();
    if (!app || !app_borrow(app))
        return E_UNAVAILABLE;
    node_vec children = {0};
    children_of(&app->scene, self->window, false, 0, &children);
    app_release(app);
    if (children.len && direction == NavigateDirection_FirstChild)
        *out = node_fragment(self->hwnd, self->window, children.data[0]);
    else if (children.len && direction == NavigateDirection_LastChild)
        *out = node_fragment(self->hwnd, self->window, children.data[children.len - 1]);
    VEC_FREE(children);
    return S_OK;
}

/* The host window supplies the root's runtime id and rectangle. */
static HRESULT STDMETHODCALLTYPE rf_runtime_id(IRawElementProviderFragment *This, SAFEARRAY **out)
{
    *out = NULL;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE rf_bounds(IRawElementProviderFragment *This, struct UiaRect *out)
{
    memset(out, 0, sizeof *out);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE rf_embedded(IRawElementProviderFragment *This, SAFEARRAY **out)
{
    *out = NULL;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE rf_set_focus(IRawElementProviderFragment *This) { return S_OK; }

static HRESULT fragment_root(HWND hwnd, window_id window, IRawElementProviderFragmentRoot **out)
{
    *out = NULL;
    w32_app *app = app_current();
    root_provider *root = app ? root_of(app, hwnd, window) : NULL;
    if (!root)
        return E_UNAVAILABLE;
    *out = &root->root;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE rf_root(IRawElementProviderFragment *This, IRawElementProviderFragmentRoot **out)
{
    root_provider *self = CONTAINER(This, root_provider, fragment);
    return fragment_root(self->hwnd, self->window, out);
}

static HRESULT STDMETHODCALLTYPE rr_from_point(IRawElementProviderFragmentRoot *This, double x, double y,
                                               IRawElementProviderFragment **out)
{
    root_provider *self = CONTAINER(This, root_provider, root);
    *out = NULL;
    w32_app *app = app_current();
    if (!app)
        return E_UNAVAILABLE;
    POINT p = {(LONG)round(x), (LONG)round(y)};
    ScreenToClient(self->hwnd, &p);
    bool hit = false;
    node_id node = 0;
    if (app_borrow(app)) {
        w32_window *entry = scene_window(&app->scene, self->window);
        if (entry) {
            float scale = window_scale(entry);
            node_vec path = {0};
            scene_hit_path(&app->scene, self->window, pt((float)p.x / scale, (float)p.y / scale), &path);
            /* The deepest exposed view on the path, unless an ancestor hides it. */
            size_t hidden_from = path.len;
            for (size_t i = 0; i < path.len; i++) {
                const w32_view *view = scene_view(&app->scene, path.data[i]);
                if (!view || subtree_hidden(view)) {
                    hidden_from = i;
                    break;
                }
            }
            for (size_t i = hidden_from; i-- > 0;) {
                const w32_view *view = scene_view(&app->scene, path.data[i]);
                if (view && exposed(view)) {
                    node = path.data[i];
                    hit = true;
                    break;
                }
            }
            VEC_FREE(path);
        }
        app_release(app);
    }
    if (hit) {
        *out = node_fragment(self->hwnd, self->window, node);
        return S_OK;
    }
    root_provider *root = root_of(app, self->hwnd, self->window);
    if (!root)
        return E_UNAVAILABLE;
    *out = &root->fragment;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE rr_focus(IRawElementProviderFragmentRoot *This, IRawElementProviderFragment **out)
{
    root_provider *self = CONTAINER(This, root_provider, root);
    *out = NULL;
    w32_app *app = app_current();
    if (!app)
        return E_UNAVAILABLE;
    bool found = false;
    node_id focus = 0;
    if (app_borrow(app)) {
        window_id window;
        const w32_view *view = app->scene.has_focus ? scene_view(&app->scene, app->scene.focus) : NULL;
        if (view && scene_window_of(&app->scene, app->scene.focus, &window) && window == self->window &&
            exposed(view)) {
            focus = app->scene.focus;
            found = true;
        }
        app_release(app);
    }
    if (found)
        *out = node_fragment(self->hwnd, self->window, focus);
    return S_OK;
}

static IRawElementProviderSimpleVtbl ROOT_SIMPLE = {rs_query, rs_add_ref, rs_release, rs_options,
                                                    rs_pattern, rs_property, rs_host};
static IRawElementProviderFragmentVtbl ROOT_FRAGMENT = {rf_query,    rf_add_ref,  rf_release,   rf_navigate, rf_runtime_id,
                                                        rf_bounds,   rf_embedded, rf_set_focus, rf_root};
static IRawElementProviderFragmentRootVtbl ROOT_ROOT = {rr_query, rr_add_ref, rr_release, rr_from_point, rr_focus};

static root_provider *root_new(HWND hwnd, window_id window)
{
    root_provider *root = calloc(1, sizeof *root);
    root->simple.lpVtbl = &ROOT_SIMPLE;
    root->fragment.lpVtbl = &ROOT_FRAGMENT;
    root->root.lpVtbl = &ROOT_ROOT;
    root->refs = 1;
    root->hwnd = hwnd;
    root->window = window;
    return root;
}

/* ---- node provider ---------------------------------------------------------------------- */

static HRESULT node_query(node_provider *self, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &PD_IID_IRawElementProviderSimple) ||
        IsEqualGUID(iid, &PD_IID_IAgileObject))
        *out = &self->simple;
    else if (IsEqualGUID(iid, &PD_IID_IRawElementProviderFragment))
        *out = &self->fragment;
    else if (IsEqualGUID(iid, &PD_IID_IInvokeProvider))
        *out = &self->invoke;
    else if (IsEqualGUID(iid, &PD_IID_IToggleProvider))
        *out = &self->toggle;
    else if (IsEqualGUID(iid, &PD_IID_ISelectionItemProvider))
        *out = &self->selection;
    else if (IsEqualGUID(iid, &PD_IID_IExpandCollapseProvider))
        *out = &self->expand;
    else if (IsEqualGUID(iid, &PD_IID_IRangeValueProvider))
        *out = &self->range;
    else {
        *out = NULL;
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&self->refs);
    return S_OK;
}

static ULONG node_release(node_provider *self)
{
    LONG refs = InterlockedDecrement(&self->refs);
    if (!refs)
        free(self);
    return (ULONG)refs;
}

#define NODE_UNKNOWN(prefix, Iface, member)                                                                            \
    static HRESULT STDMETHODCALLTYPE prefix##_query(Iface *This, REFIID iid, void **out)                               \
    {                                                                                                                  \
        return node_query(CONTAINER(This, node_provider, member), iid, out);                                           \
    }                                                                                                                  \
    static ULONG STDMETHODCALLTYPE prefix##_add_ref(Iface *This)                                                       \
    {                                                                                                                  \
        return (ULONG)InterlockedIncrement(&CONTAINER(This, node_provider, member)->refs);                             \
    }                                                                                                                  \
    static ULONG STDMETHODCALLTYPE prefix##_release(Iface *This)                                                       \
    {                                                                                                                  \
        return node_release(CONTAINER(This, node_provider, member));                                                   \
    }

NODE_UNKNOWN(ns, IRawElementProviderSimple, simple)
NODE_UNKNOWN(nf, IRawElementProviderFragment, fragment)
NODE_UNKNOWN(ni, IInvokeProvider, invoke)
NODE_UNKNOWN(nt, IToggleProvider, toggle)
NODE_UNKNOWN(nsel, ISelectionItemProvider, selection)
NODE_UNKNOWN(ne, IExpandCollapseProvider, expand)
NODE_UNKNOWN(nr, IRangeValueProvider, range)

/* The view of the provider under the state borrow, or NULL (then nothing is
   borrowed). The caller releases the app. */
static const w32_view *borrow_view(node_provider *self, w32_app **app_out)
{
    w32_app *app = app_current();
    if (!app || !app_borrow(app))
        return NULL;
    const w32_view *view = scene_view(&app->scene, self->node);
    if (!view) {
        app_release(app);
        return NULL;
    }
    *app_out = app;
    return view;
}

/* A copy of the description, for the pattern getters: E_UNAVAILABLE when the
   view is gone, E_INVALID_OPERATION when it has no description. */
static HRESULT described(node_provider *self, pam_desktop_accessibility *out)
{
    w32_app *app;
    const w32_view *view = borrow_view(self, &app);
    if (!view)
        return E_UNAVAILABLE;
    HRESULT hr = view->accessibility ? S_OK : E_INVALID_OPERATION;
    if (view->accessibility) {
        *out = *view->accessibility;
        /* Only the scalar fields are read: the strings are not kept. */
        out->label = out->hint = out->identifier = out->value_text = (pam_desktop_str){NULL, 0};
        out->actions = NULL;
        out->action_count = 0;
    }
    app_release(app);
    return hr;
}

/* The default action: the core presses the node. */
static HRESULT activate(node_provider *self)
{
    w32_app *app;
    const w32_view *view = borrow_view(self, &app);
    if (!view)
        return E_UNAVAILABLE;
    bool enabled = !(view->accessibility && view->accessibility->disabled);
    app_release(app);
    if (!enabled)
        return E_NOT_ENABLED;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_ACCESSIBILITY_ACTION};
    event.u.accessibility_action.id = self->node;
    event.u.accessibility_action.name = str_from("activate");
    app_emit(app, &event);
    app_pump(app);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ns_options(IRawElementProviderSimple *This, enum ProviderOptions *out)
{
    *out = options();
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ns_pattern(IRawElementProviderSimple *This, PATTERNID pattern, IUnknown **out)
{
    node_provider *self = CONTAINER(This, node_provider, simple);
    *out = NULL;
    w32_app *app;
    const w32_view *view = borrow_view(self, &app);
    if (!view)
        return E_UNAVAILABLE;
    const pam_desktop_accessibility *a = view->accessibility;
    bool supported;
    switch (pattern) {
    case UIA_InvokePatternId: supported = invokable(view); break;
    case UIA_TogglePatternId: supported = a && a->checked != PAM_DESKTOP_UNSET; break;
    case UIA_SelectionItemPatternId: supported = a && selection_of(a) != PAM_DESKTOP_UNSET; break;
    case UIA_ExpandCollapsePatternId: supported = a && a->expanded != PAM_DESKTOP_UNSET; break;
    case UIA_RangeValuePatternId: supported = a && a->has_range; break;
    default: supported = false; break;
    }
    app_release(app);
    if (supported) {
        InterlockedIncrement(&self->refs);
        *out = (IUnknown *)&self->simple;
    }
    return S_OK;
}

static void variant_text(VARIANT *out, const char *text)
{
    WCHAR *units = wide(text);
    out->vt = VT_BSTR;
    out->bstrVal = SysAllocString(units);
    free(units);
}

static void variant_str(VARIANT *out, pam_desktop_str text)
{
    WCHAR *units = wide_n(text.ptr, text.len);
    out->vt = VT_BSTR;
    out->bstrVal = SysAllocString(units);
    free(units);
}

static void variant_bool(VARIANT *out, bool value)
{
    out->vt = VT_BOOL;
    out->boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
}

static void variant_i4(VARIANT *out, int value)
{
    out->vt = VT_I4;
    out->lVal = value;
}

static HRESULT STDMETHODCALLTYPE ns_property(IRawElementProviderSimple *This, PROPERTYID property, VARIANT *out)
{
    node_provider *self = CONTAINER(This, node_provider, simple);
    VariantInit(out);
    w32_app *app;
    const w32_view *view = borrow_view(self, &app);
    if (!view)
        return E_UNAVAILABLE;
    const pam_desktop_accessibility *a = view->accessibility;
    switch (property) {
    case UIA_ControlTypePropertyId: variant_i4(out, control_type(view)); break;
    case UIA_NamePropertyId: {
        char *name = name_of(view);
        variant_text(out, name);
        free(name);
        break;
    }
    case UIA_HelpTextPropertyId:
        if (a && a->hint.len)
            variant_str(out, a->hint);
        break;
    case UIA_AutomationIdPropertyId:
        if (a && a->identifier.len)
            variant_str(out, a->identifier);
        break;
    case UIA_IsEnabledPropertyId: variant_bool(out, !(a && a->disabled)); break;
    case UIA_ItemStatusPropertyId:
        if (a && a->value_text.len)
            variant_str(out, a->value_text);
        else if (a && a->busy)
            variant_text(out, "busy");
        break;
    case UIA_IsControlElementPropertyId:
    case UIA_IsContentElementPropertyId: variant_bool(out, is_control(view)); break;
    case UIA_IsKeyboardFocusablePropertyId: variant_bool(out, view->focusable); break;
    case UIA_HasKeyboardFocusPropertyId:
        variant_bool(out, app->scene.has_focus && app->scene.focus == self->node);
        break;
    case UIA_IsOffscreenPropertyId: variant_bool(out, !scene_is_shown(&app->scene, self->node)); break;
    case UIA_LiveSettingPropertyId: {
        pam_desktop_live_region live = a ? a->live : PAM_DESKTOP_LIVE_OFF;
        variant_i4(out, live == PAM_DESKTOP_LIVE_ASSERTIVE ? Assertive : live == PAM_DESKTOP_LIVE_POLITE ? Polite : Off);
        break;
    }
    case UIA_FrameworkIdPropertyId: variant_text(out, "PAM"); break;
    default: break;
    }
    app_release(app);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ns_host(IRawElementProviderSimple *This, IRawElementProviderSimple **out)
{
    /* Only the root is hosted in a window. */
    *out = NULL;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE nf_navigate(IRawElementProviderFragment *This, enum NavigateDirection direction,
                                             IRawElementProviderFragment **out)
{
    node_provider *self = CONTAINER(This, node_provider, fragment);
    *out = NULL;
    w32_app *app = app_current();
    if (!app || !app_borrow(app))
        return E_UNAVAILABLE;
    const w32_scene *scene = &app->scene;
    if (!scene_view(scene, self->node)) {
        app_release(app);
        return E_UNAVAILABLE;
    }
    /* `found` with `has_target` false is the window root. */
    bool found = false, has_target = false;
    node_id target = 0;
    bool has_parent = false;
    node_id parent = 0;
    if (parent_of(scene, self->node, &has_parent, &parent)) {
        node_vec list = {0};
        switch (direction) {
        case NavigateDirection_Parent:
            found = true;
            has_target = has_parent;
            target = parent;
            break;
        case NavigateDirection_FirstChild:
        case NavigateDirection_LastChild:
            children_of(scene, self->window, true, self->node, &list);
            if (list.len) {
                found = has_target = true;
                target = direction == NavigateDirection_FirstChild ? list.data[0] : list.data[list.len - 1];
            }
            break;
        case NavigateDirection_NextSibling:
        case NavigateDirection_PreviousSibling:
            children_of(scene, self->window, has_parent, parent, &list);
            for (size_t i = 0; i < list.len; i++) {
                if (list.data[i] != self->node)
                    continue;
                if (direction == NavigateDirection_NextSibling && i + 1 < list.len) {
                    found = has_target = true;
                    target = list.data[i + 1];
                } else if (direction == NavigateDirection_PreviousSibling && i > 0) {
                    found = has_target = true;
                    target = list.data[i - 1];
                }
                break;
            }
            break;
        default: break;
        }
        VEC_FREE(list);
    }
    app_release(app);
    if (!found)
        return S_OK;
    if (has_target) {
        *out = node_fragment(self->hwnd, self->window, target);
        return S_OK;
    }
    root_provider *root = root_of(app, self->hwnd, self->window);
    if (!root)
        return E_UNAVAILABLE;
    *out = &root->fragment;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE nf_runtime_id(IRawElementProviderFragment *This, SAFEARRAY **out)
{
    *out = NULL;
    return runtime_id(CONTAINER(This, node_provider, fragment)->node, out);
}

static HRESULT STDMETHODCALLTYPE nf_bounds(IRawElementProviderFragment *This, struct UiaRect *out)
{
    node_provider *self = CONTAINER(This, node_provider, fragment);
    memset(out, 0, sizeof *out);
    w32_app *app = app_current();
    if (!app || !app_borrow(app))
        return E_UNAVAILABLE;
    bool found = false;
    rect r = {0};
    float scale = 1.0f;
    window_id window;
    affine transform;
    const w32_view *view = scene_view(&app->scene, self->node);
    if (view && scene_world_transform(&app->scene, self->node, &window, &transform)) {
        w32_window *entry = scene_window(&app->scene, window);
        if (entry) {
            scale = window_scale(entry);
            r = affine_bounds(&transform, view_bounds(view));
            found = true;
        }
    }
    app_release(app);
    if (!found)
        return E_UNAVAILABLE;
    POINT origin = {sat_i32(roundf(r.x * scale)), sat_i32(roundf(r.y * scale))};
    ClientToScreen(self->hwnd, &origin);
    out->left = origin.x;
    out->top = origin.y;
    out->width = (double)(r.width * scale);
    out->height = (double)(r.height * scale);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE nf_embedded(IRawElementProviderFragment *This, SAFEARRAY **out)
{
    *out = NULL;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE nf_set_focus(IRawElementProviderFragment *This)
{
    w32_app *app = app_current();
    if (!app)
        return E_UNAVAILABLE;
    focus_set(app, true, CONTAINER(This, node_provider, fragment)->node);
    app_pump(app);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE nf_root(IRawElementProviderFragment *This, IRawElementProviderFragmentRoot **out)
{
    node_provider *self = CONTAINER(This, node_provider, fragment);
    return fragment_root(self->hwnd, self->window, out);
}

static HRESULT STDMETHODCALLTYPE ni_invoke(IInvokeProvider *This) { return activate(CONTAINER(This, node_provider, invoke)); }

static HRESULT STDMETHODCALLTYPE nt_toggle(IToggleProvider *This) { return activate(CONTAINER(This, node_provider, toggle)); }

static enum ToggleState toggle_state(int8_t checked)
{
    return checked == PAM_DESKTOP_CHECKED_CHECKED ? ToggleState_On
           : checked == PAM_DESKTOP_CHECKED_MIXED ? ToggleState_Indeterminate
                                                  : ToggleState_Off;
}

static HRESULT STDMETHODCALLTYPE nt_state(IToggleProvider *This, enum ToggleState *out)
{
    pam_desktop_accessibility a;
    HRESULT hr = described(CONTAINER(This, node_provider, toggle), &a);
    if (FAILED(hr))
        return hr;
    if (a.checked == PAM_DESKTOP_UNSET)
        return E_INVALID_OPERATION;
    *out = toggle_state(a.checked);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE nsel_select(ISelectionItemProvider *This)
{
    node_provider *self = CONTAINER(This, node_provider, selection);
    pam_desktop_accessibility a;
    HRESULT hr = described(self, &a);
    if (FAILED(hr))
        return hr;
    int8_t selected = selection_of(&a);
    if (selected == PAM_DESKTOP_UNSET)
        return E_INVALID_OPERATION;
    return selected ? S_OK : activate(self);
}

static HRESULT STDMETHODCALLTYPE nsel_add(ISelectionItemProvider *This) { return nsel_select(This); }

static HRESULT STDMETHODCALLTYPE nsel_remove(ISelectionItemProvider *This)
{
    /* Selection is single: an item is deselected by selecting another. */
    return E_INVALID_OPERATION;
}

static HRESULT STDMETHODCALLTYPE nsel_is_selected(ISelectionItemProvider *This, BOOL *out)
{
    pam_desktop_accessibility a;
    HRESULT hr = described(CONTAINER(This, node_provider, selection), &a);
    if (FAILED(hr))
        return hr;
    int8_t selected = selection_of(&a);
    if (selected == PAM_DESKTOP_UNSET)
        return E_INVALID_OPERATION;
    *out = selected ? TRUE : FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE nsel_container(ISelectionItemProvider *This, IRawElementProviderSimple **out)
{
    *out = NULL;
    return S_OK;
}

static HRESULT expanded_of(IExpandCollapseProvider *This, bool *out)
{
    pam_desktop_accessibility a;
    HRESULT hr = described(CONTAINER(This, node_provider, expand), &a);
    if (FAILED(hr))
        return hr;
    if (a.expanded == PAM_DESKTOP_UNSET)
        return E_INVALID_OPERATION;
    *out = a.expanded == 1;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ne_expand(IExpandCollapseProvider *This)
{
    bool expanded;
    HRESULT hr = expanded_of(This, &expanded);
    if (FAILED(hr))
        return hr;
    return expanded ? S_OK : activate(CONTAINER(This, node_provider, expand));
}

static HRESULT STDMETHODCALLTYPE ne_collapse(IExpandCollapseProvider *This)
{
    bool expanded;
    HRESULT hr = expanded_of(This, &expanded);
    if (FAILED(hr))
        return hr;
    return expanded ? activate(CONTAINER(This, node_provider, expand)) : S_OK;
}

static HRESULT STDMETHODCALLTYPE ne_state(IExpandCollapseProvider *This, enum ExpandCollapseState *out)
{
    bool expanded;
    HRESULT hr = expanded_of(This, &expanded);
    if (FAILED(hr))
        return hr;
    *out = expanded ? ExpandCollapseState_Expanded : ExpandCollapseState_Collapsed;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE nr_set(IRangeValueProvider *This, double value)
{
    /* The value belongs to the application; it changes through its own controls. */
    return E_INVALID_OPERATION;
}

/* `which`: 0 minimum, 1 maximum, 2 current. */
static HRESULT range_part(IRangeValueProvider *This, int which, double *out)
{
    pam_desktop_accessibility a;
    HRESULT hr = described(CONTAINER(This, node_provider, range), &a);
    if (FAILED(hr))
        return hr;
    if (!a.has_range)
        return E_INVALID_OPERATION;
    *out = (double)a.range[which];
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE nr_value(IRangeValueProvider *This, double *out) { return range_part(This, 2, out); }

static HRESULT STDMETHODCALLTYPE nr_read_only(IRangeValueProvider *This, BOOL *out)
{
    *out = TRUE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE nr_maximum(IRangeValueProvider *This, double *out) { return range_part(This, 1, out); }
static HRESULT STDMETHODCALLTYPE nr_minimum(IRangeValueProvider *This, double *out) { return range_part(This, 0, out); }

static HRESULT STDMETHODCALLTYPE nr_change(IRangeValueProvider *This, double *out)
{
    *out = 0.0;
    return S_OK;
}

static IRawElementProviderSimpleVtbl NODE_SIMPLE = {ns_query, ns_add_ref, ns_release, ns_options,
                                                    ns_pattern, ns_property, ns_host};
static IRawElementProviderFragmentVtbl NODE_FRAGMENT = {nf_query,    nf_add_ref,  nf_release,   nf_navigate, nf_runtime_id,
                                                        nf_bounds,   nf_embedded, nf_set_focus, nf_root};
static IInvokeProviderVtbl NODE_INVOKE = {ni_query, ni_add_ref, ni_release, ni_invoke};
static IToggleProviderVtbl NODE_TOGGLE = {nt_query, nt_add_ref, nt_release, nt_toggle, nt_state};
static ISelectionItemProviderVtbl NODE_SELECTION = {nsel_query,  nsel_add_ref,     nsel_release,  nsel_select,
                                                    nsel_add,    nsel_remove,      nsel_is_selected, nsel_container};
static IExpandCollapseProviderVtbl NODE_EXPAND = {ne_query, ne_add_ref, ne_release, ne_expand, ne_collapse, ne_state};
static IRangeValueProviderVtbl NODE_RANGE = {nr_query,   nr_add_ref, nr_release, nr_set,    nr_value,
                                             nr_read_only, nr_maximum, nr_minimum, nr_change, nr_change};

static node_provider *node_new(HWND hwnd, window_id window, node_id node)
{
    node_provider *p = calloc(1, sizeof *p);
    p->simple.lpVtbl = &NODE_SIMPLE;
    p->fragment.lpVtbl = &NODE_FRAGMENT;
    p->invoke.lpVtbl = &NODE_INVOKE;
    p->toggle.lpVtbl = &NODE_TOGGLE;
    p->selection.lpVtbl = &NODE_SELECTION;
    p->expand.lpVtbl = &NODE_EXPAND;
    p->range.lpVtbl = &NODE_RANGE;
    p->refs = 1;
    p->hwnd = hwnd;
    p->window = window;
    p->node = node;
    return p;
}

static IRawElementProviderFragment *node_fragment(HWND hwnd, window_id window, node_id node)
{
    return &node_new(hwnd, window, node)->fragment;
}

/* ---- backend hooks ------------------------------------------------------------------------- */

/* `WM_GETOBJECT`: hands the window's fragment root to UI Automation. */
bool accessibility_get_object(w32_app *app, HWND hwnd, window_id window, WPARAM wparam, LPARAM lparam,
                              LRESULT *result)
{
    /* The object id travels in the low 32 bits. */
    if ((LONG)lparam != UiaRootObjectId)
        return false;
    root_provider *root = root_of(app, hwnd, window);
    if (!root)
        return false;
    /* No state borrow is held (UI Automation may call the provider back at once). */
    *result = UiaReturnRawElementProvider(hwnd, wparam, lparam, &root->simple);
    root_release(root);
    return true;
}

/* Releases what UI Automation holds for a destroyed window. */
void accessibility_window_destroyed(HWND hwnd) { UiaReturnRawElementProvider(hwnd, 0, 0, NULL); }

static bool listening(void) { return UiaClientsAreListening() != FALSE; }

/* A node provider of `id` (simple interface), NULL when not in a window. */
static node_provider *simple_provider(w32_app *app, node_id id)
{
    HWND hwnd = NULL;
    window_id window = 0;
    if (app_borrow(app)) {
        w32_window *entry = scene_window_of(&app->scene, id, &window) ? scene_window(&app->scene, window) : NULL;
        hwnd = entry ? entry->hwnd : NULL;
        app_release(app);
    }
    return hwnd ? node_new(hwnd, window, id) : NULL;
}

/* Keyboard focus moved to a view that is not a native control. */
void accessibility_focus_changed(w32_app *app, node_id id)
{
    if (!listening())
        return;
    node_provider *provider = simple_provider(app, id);
    if (provider) {
        UiaRaiseAutomationEvent(&provider->simple, UIA_AutomationFocusChangedEventId);
        node_release(provider);
    }
}

/* Names a native text control after its label (dynamic annotation: the
   control keeps its own provider). */
static void annotate_control(HWND hwnd, const char *name)
{
    IAccPropServices *services = NULL;
    if (FAILED(CoCreateInstance(&PD_CLSID_AccPropServices, NULL, CLSCTX_INPROC_SERVER, &PD_IID_IAccPropServices,
                                (void **)&services)))
        return;
    if (!name[0]) {
        MSAAPROPID props[1] = {PD_Name_Property_GUID};
        IAccPropServices_ClearHwndProps(services, hwnd, (DWORD)OBJID_CLIENT, CHILDID_SELF, props, 1);
    } else {
        WCHAR *text = wide(name);
        IAccPropServices_SetHwndPropStr(services, hwnd, (DWORD)OBJID_CLIENT, CHILDID_SELF, PD_Name_Property_GUID, text);
        free(text);
    }
    IAccPropServices_Release(services);
}

static BSTR bstr(const char *text)
{
    WCHAR *units = wide(text);
    BSTR out = SysAllocString(units);
    free(units);
    return out;
}

/* The text or the description of a view changed: assistive technology learns
   the new name, and live regions speak it. */
void accessibility_content_changed(w32_app *app, node_id id)
{
    bool is_listening = listening();
    char *name = NULL, *previous = NULL;
    HWND control = NULL;
    pam_desktop_live_region live = PAM_DESKTOP_LIVE_OFF;
    bool change = false;
    if (app_borrow(app)) {
        bool is_reachable = reachable(&app->scene, id);
        w32_view *view = scene_view(&app->scene, id);
        if (view) {
            control = view->input ? input_hwnd(view->input) : NULL;
            /* Nobody to tell: the name is read when somebody asks. */
            if (is_listening || control) {
                name = name_of(view);
                live = view->accessibility ? view->accessibility->live : PAM_DESKTOP_LIVE_OFF;
                const char *announced = view->announced ? view->announced : "";
                if (strcmp(name, announced)) {
                    previous = view->announced ? view->announced : _strdup("");
                    view->announced = _strdup(name);
                    /* A view assistive technology cannot reach raises nothing. */
                    change = is_reachable || control;
                }
            }
        }
        app_release(app);
    }
    if (!change)
        goto done;
    if (control) {
        annotate_control(control, name);
        goto done;
    }
    /* The first name of a view is read when it is visited; only a change (or
       a live region) is worth an event. */
    if (!previous[0] && live == PAM_DESKTOP_LIVE_OFF)
        goto done;
    node_provider *provider = simple_provider(app, id);
    if (!provider)
        goto done;
    VARIANT before, after;
    VariantInit(&before);
    VariantInit(&after);
    before.vt = after.vt = VT_BSTR;
    before.bstrVal = bstr(previous);
    after.bstrVal = bstr(name);
    UiaRaiseAutomationPropertyChangedEvent(&provider->simple, UIA_NamePropertyId, before, after);
    VariantClear(&before);
    VariantClear(&after);
    if (live != PAM_DESKTOP_LIVE_OFF && name[0]) {
        enum NotificationProcessing processing =
            live == PAM_DESKTOP_LIVE_ASSERTIVE ? NotificationProcessing_ImportantAll : NotificationProcessing_All;
        BSTR display = bstr(name), activity = bstr("pam-live-region");
        UiaRaiseNotificationEvent(&provider->simple, NotificationKind_Other, processing, display, activity);
        SysFreeString(display);
        SysFreeString(activity);
    }
    node_release(provider);
done:
    free(name);
    free(previous);
}

typedef struct property_change {
    PROPERTYID property;
    VARIANT before, after;
} property_change;

/* The description of a view was replaced: the states that changed are
   announced (a toggled switch, a selected tab, an expanded section…). */
void accessibility_state_changed(w32_app *app, node_id id, const pam_desktop_accessibility *previous)
{
    if (!listening())
        return;
    bool known = false;
    pam_desktop_accessibility now;
    memset(&now, 0, sizeof now);
    now.checked = now.selected = now.expanded = PAM_DESKTOP_UNSET;
    if (app_borrow(app)) {
        if (reachable(&app->scene, id)) {
            w32_view *view = scene_view(&app->scene, id);
            if (view) {
                known = true;
                if (view->accessibility)
                    now = *view->accessibility;
            }
        }
        app_release(app);
    }
    if (!known)
        return;
    pam_desktop_accessibility plain;
    memset(&plain, 0, sizeof plain);
    plain.checked = plain.selected = plain.expanded = PAM_DESKTOP_UNSET;
    const pam_desktop_accessibility *before = previous ? previous : &plain;
    property_change changes[5];
    size_t count = 0;
    if (before->checked != now.checked && before->checked != PAM_DESKTOP_UNSET && now.checked != PAM_DESKTOP_UNSET) {
        property_change *c = &changes[count++];
        c->property = UIA_ToggleToggleStatePropertyId;
        variant_i4(&c->before, toggle_state(before->checked));
        variant_i4(&c->after, toggle_state(now.checked));
    }
    int8_t old_selection = selection_of(before), new_selection = selection_of(&now);
    if (old_selection != new_selection && old_selection != PAM_DESKTOP_UNSET && new_selection != PAM_DESKTOP_UNSET) {
        property_change *c = &changes[count++];
        c->property = UIA_SelectionItemIsSelectedPropertyId;
        variant_bool(&c->before, old_selection);
        variant_bool(&c->after, new_selection);
    }
    if (before->expanded != now.expanded && before->expanded != PAM_DESKTOP_UNSET &&
        now.expanded != PAM_DESKTOP_UNSET) {
        property_change *c = &changes[count++];
        c->property = UIA_ExpandCollapseExpandCollapseStatePropertyId;
        variant_i4(&c->before, before->expanded ? ExpandCollapseState_Expanded : ExpandCollapseState_Collapsed);
        variant_i4(&c->after, now.expanded ? ExpandCollapseState_Expanded : ExpandCollapseState_Collapsed);
    }
    bool range_changed = before->has_range != now.has_range ||
                         (before->has_range && memcmp(before->range, now.range, sizeof now.range));
    if (range_changed && before->has_range && now.has_range) {
        property_change *c = &changes[count++];
        c->property = UIA_RangeValueValuePropertyId;
        c->before.vt = c->after.vt = VT_R8;
        c->before.dblVal = (double)before->range[2];
        c->after.dblVal = (double)now.range[2];
    }
    if (before->disabled != now.disabled) {
        property_change *c = &changes[count++];
        c->property = UIA_IsEnabledPropertyId;
        variant_bool(&c->before, !before->disabled);
        variant_bool(&c->after, !now.disabled);
    }
    if (!count)
        return;
    node_provider *provider = simple_provider(app, id);
    if (!provider)
        return;
    for (size_t i = 0; i < count; i++)
        UiaRaiseAutomationPropertyChangedEvent(&provider->simple, changes[i].property, changes[i].before,
                                               changes[i].after);
    node_release(provider);
}

/* Whether a screen reader is running. */
bool accessibility_screen_reader_active(void)
{
    BOOL active = FALSE;
    return SystemParametersInfoW(SPI_GETSCREENREADER, 0, &active, 0) && active;
}

/* `Backend::announce`: hands `message` to assistive technology through the
   main window. Answers whether a screen reader is there to speak it. */
bool accessibility_announce(w32_app *app, pam_desktop_str message, bool assertive)
{
    HWND hwnd = NULL;
    if (app_borrow(app)) {
        w32_window *entry = scene_window(&app->scene, PAM_DESKTOP_MAIN_WINDOW);
        hwnd = entry ? entry->hwnd : NULL;
        app_release(app);
    }
    if (!hwnd)
        return false;
    root_provider *root = root_of(app, hwnd, PAM_DESKTOP_MAIN_WINDOW);
    if (!root)
        return false;
    enum NotificationProcessing processing = assertive ? NotificationProcessing_ImportantAll : NotificationProcessing_All;
    WCHAR *text = wide_n(message.ptr, message.len);
    BSTR display = SysAllocString(text), activity = bstr("pam-announcement");
    free(text);
    HRESULT raised = UiaRaiseNotificationEvent(&root->simple, NotificationKind_Other, processing, display, activity);
    SysFreeString(display);
    SysFreeString(activity);
    root_release(root);
    return SUCCEEDED(raised) && accessibility_screen_reader_active();
}

/* A native text control was created: it takes the name of its view. */
void accessibility_control_created(w32_app *app, node_id id, HWND control)
{
    char *name = NULL;
    if (app_borrow(app)) {
        w32_view *view = scene_view(&app->scene, id);
        if (view)
            name = name_of(view);
        app_release(app);
    }
    if (name && name[0])
        annotate_control(control, name);
    free(name);
}

/* A view was destroyed: providers still held by clients answer "not available". */
void accessibility_view_destroyed(w32_app *app, node_id id) {}
