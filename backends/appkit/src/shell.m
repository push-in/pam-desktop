/* shell.rs: what an application asks of the system besides its windows. */
#import "shell.h"
#import "window.h"

#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <UserNotifications/UserNotifications.h>

NSCursor *native_cursor(pam_desktop_cursor cursor)
{
    switch (cursor) {
    case PAM_DESKTOP_CURSOR_DEFAULT: return nil;
    case PAM_DESKTOP_CURSOR_POINTER: return NSCursor.pointingHandCursor;
    case PAM_DESKTOP_CURSOR_TEXT: return NSCursor.IBeamCursor;
    case PAM_DESKTOP_CURSOR_GRAB: return NSCursor.openHandCursor;
    case PAM_DESKTOP_CURSOR_GRABBING: return NSCursor.closedHandCursor;
    case PAM_DESKTOP_CURSOR_NOT_ALLOWED: return NSCursor.operationNotAllowedCursor;
    case PAM_DESKTOP_CURSOR_CROSSHAIR: return NSCursor.crosshairCursor;
    case PAM_DESKTOP_CURSOR_WAIT: return nil;
    case PAM_DESKTOP_CURSOR_MOVE: return NSCursor.openHandCursor;
    case PAM_DESKTOP_CURSOR_RESIZE_HORIZONTAL: return NSCursor.resizeLeftRightCursor;
    case PAM_DESKTOP_CURSOR_RESIZE_VERTICAL: return NSCursor.resizeUpDownCursor;
    }
    return nil;
}

bool is_dark(NSAppearance *appearance)
{
    NSAppearanceName name =
        [appearance bestMatchFromAppearancesWithNames:@[ NSAppearanceNameAqua, NSAppearanceNameDarkAqua ]];
    return [name isEqualToString:NSAppearanceNameDarkAqua];
}

void set_appearance(int8_t dark)
{
    NSAppearance *appearance =
        dark == PAM_DESKTOP_UNSET ? nil
                                  : [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
    NSApp.appearance = appearance;
}

/* `str::eq_ignore_ascii_case`. */
static bool eq_ignore_ascii_case(NSString *a, NSString *b)
{
    const char *x = a.UTF8String ?: "", *y = b.UTF8String ?: "";
    size_t n = strlen(x);
    if (n != strlen(y))
        return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char p = (unsigned char)x[i], q = (unsigned char)y[i];
        if (p >= 'A' && p <= 'Z')
            p += 32;
        if (q >= 'A' && q <= 'Z')
            q += 32;
        if (p != q)
            return false;
    }
    return true;
}

bool system_is_dark(bool forced)
{
    if (forced) {
        NSString *style = [NSUserDefaults.standardUserDefaults stringForKey:@"AppleInterfaceStyle"];
        return style && eq_ignore_ascii_case(style, @"dark");
    }
    return is_dark(NSApp.effectiveAppearance);
}

bool reduced_motion(void) { return NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion; }

id watch_display_options(void)
{
    return [NSWorkspace.sharedWorkspace.notificationCenter
        addObserverForName:NSWorkspaceAccessibilityDisplayOptionsDidChangeNotification
                    object:nil
                     queue:NSOperationQueue.mainQueue
                usingBlock:^(NSNotification *notification) {
                  pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_METRICS_CHANGED};
                  events_push(&event);
                }];
}

void unwatch_display_options(id registration)
{
    [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:registration];
}

/* Opens the share picker of the system over `view`, at the pointer when it
   is inside the view and in the middle of the view otherwise. */
bool shell_share(NSView *view, const pam_desktop_share_request *request)
{
    NSMutableArray *items = [NSMutableArray new];
    if (request->text.len)
        [items addObject:ns_string(request->text)];
    for (size_t i = 0; i < request->files.count; i++)
        [items addObject:[NSURL fileURLWithPath:ns_string(request->files.items[i])]];
    if (items.count == 0)
        return false;
    NSSharingServicePicker *picker = [[NSSharingServicePicker alloc] initWithItems:items];
    NSRect bounds = view.bounds;
    NSWindow *window = view.window;
    NSPoint anchor = NSMakePoint(bounds.origin.x + bounds.size.width / 2.0, bounds.origin.y + bounds.size.height / 2.0);
    if (window) {
        NSPoint pointer = [view convertPoint:window.mouseLocationOutsideOfEventStream fromView:nil];
        if (pointer.x >= bounds.origin.x && pointer.y >= bounds.origin.y &&
            pointer.x <= bounds.origin.x + bounds.size.width && pointer.y <= bounds.origin.y + bounds.size.height)
            anchor = pointer;
    }
    [picker showRelativeToRect:NSMakeRect(anchor.x, anchor.y, 1.0, 1.0) ofView:view preferredEdge:NSRectEdgeMinY];
    return true;
}

NSString *application_name(void) { return NSProcessInfo.processInfo.processName; }

static NSEventModifierFlags modifier_mask(pam_desktop_modifiers modifiers)
{
    NSEventModifierFlags mask = 0;
    if (modifiers.meta)
        mask |= NSEventModifierFlagCommand;
    if (modifiers.control)
        mask |= NSEventModifierFlagControl;
    if (modifiers.alt)
        mask |= NSEventModifierFlagOption;
    if (modifiers.shift)
        mask |= NSEventModifierFlagShift;
    return mask;
}

static NSString *function_key(unichar code) { return [NSString stringWithCharacters:&code length:1]; }

NSString *key_equivalent(NSString *key)
{
    static NSDictionary<NSString *, NSNumber *> *named;
    if (!named)
        named = @{
            @"Enter" : @'\r', @"Tab" : @'\t', @"Escape" : @0x1b, @"Backspace" : @0x08, @"Delete" : @0x7f,
            @"ArrowUp" : @0xF700, @"ArrowDown" : @0xF701, @"ArrowLeft" : @0xF702, @"ArrowRight" : @0xF703,
            @"Insert" : @0xF727, @"Home" : @0xF729, @"End" : @0xF72B, @"PageUp" : @0xF72C, @"PageDown" : @0xF72D,
        };
    NSNumber *code = named[key];
    if (code)
        return function_key((unichar)code.unsignedIntValue);
    if ([key hasPrefix:@"F"] && key.length > 1) {
        /* `u32::from_str`: an optional '+' then ASCII digits. */
        NSString *digits = [key substringFromIndex:1];
        NSUInteger start = [digits hasPrefix:@"+"] ? 1 : 0;
        bool numeric = digits.length > start;
        uint64_t number = 0;
        for (NSUInteger i = start; i < digits.length && numeric; i++) {
            unichar c = [digits characterAtIndex:i];
            numeric = c >= '0' && c <= '9';
            number = number * 10 + (uint64_t)(c - '0');
            if (number > UINT32_MAX)
                numeric = false;
        }
        if (numeric && number >= 1 && number <= 24)
            return function_key((unichar)(0xF704 + number - 1));
    }
    return key.lowercaseString;
}

/* The shortcut the platform gives a role when the application gives none. */
static bool role_accelerator(int8_t role, pam_desktop_modifiers *modifiers, NSString *_Nullable *_Nonnull key)
{
    pam_desktop_modifiers command = {.meta = true};
    *modifiers = command;
    switch (role) {
    case PAM_DESKTOP_MENU_ROLE_QUIT: *key = @"q"; return true;
    case PAM_DESKTOP_MENU_ROLE_PREFERENCES: *key = @","; return true;
    case PAM_DESKTOP_MENU_ROLE_UNDO: *key = @"z"; return true;
    case PAM_DESKTOP_MENU_ROLE_REDO: modifiers->shift = true; *key = @"z"; return true;
    case PAM_DESKTOP_MENU_ROLE_CUT: *key = @"x"; return true;
    case PAM_DESKTOP_MENU_ROLE_COPY: *key = @"c"; return true;
    case PAM_DESKTOP_MENU_ROLE_PASTE: *key = @"v"; return true;
    case PAM_DESKTOP_MENU_ROLE_SELECT_ALL: *key = @"a"; return true;
    case PAM_DESKTOP_MENU_ROLE_MINIMIZE: *key = @"m"; return true;
    case PAM_DESKTOP_MENU_ROLE_CLOSE_WINDOW: *key = @"w"; return true;
    case PAM_DESKTOP_MENU_ROLE_HIDE: *key = @"h"; return true;
    case PAM_DESKTOP_MENU_ROLE_HIDE_OTHERS: modifiers->alt = true; *key = @"h"; return true;
    case PAM_DESKTOP_MENU_ROLE_TOGGLE_FULL_SCREEN: modifiers->control = true; *key = @"f"; return true;
    default: *key = nil; return false;
    }
}

/* The standard action of a role, sent down the responder chain. */
static SEL _Nullable role_selector(int8_t role)
{
    switch (role) {
    case PAM_DESKTOP_MENU_ROLE_QUIT: return @selector(terminate:);
    case PAM_DESKTOP_MENU_ROLE_ABOUT: return @selector(orderFrontStandardAboutPanel:);
    case PAM_DESKTOP_MENU_ROLE_PREFERENCES: return NULL;
    case PAM_DESKTOP_MENU_ROLE_UNDO: return NSSelectorFromString(@"undo:");
    case PAM_DESKTOP_MENU_ROLE_REDO: return NSSelectorFromString(@"redo:");
    case PAM_DESKTOP_MENU_ROLE_CUT: return @selector(cut:);
    case PAM_DESKTOP_MENU_ROLE_COPY: return @selector(copy:);
    case PAM_DESKTOP_MENU_ROLE_PASTE: return @selector(paste:);
    case PAM_DESKTOP_MENU_ROLE_SELECT_ALL: return @selector(selectAll:);
    case PAM_DESKTOP_MENU_ROLE_MINIMIZE: return @selector(performMiniaturize:);
    case PAM_DESKTOP_MENU_ROLE_ZOOM: return @selector(performZoom:);
    case PAM_DESKTOP_MENU_ROLE_TOGGLE_FULL_SCREEN: return @selector(toggleFullScreen:);
    case PAM_DESKTOP_MENU_ROLE_CLOSE_WINDOW: return @selector(performClose:);
    case PAM_DESKTOP_MENU_ROLE_HIDE: return @selector(hide:);
    case PAM_DESKTOP_MENU_ROLE_HIDE_OTHERS: return @selector(hideOtherApplications:);
    case PAM_DESKTOP_MENU_ROLE_SHOW_ALL: return @selector(unhideAllApplications:);
    }
    return NULL;
}

typedef enum menu_kind {
    /* Chosen items are reported as MenuAction. */
    MENU_BAR,
    /* Like the bar; opening the menu also reports TrayActivated. */
    MENU_TRAY,
    /* The chosen item is kept for the caller of popup_menu. */
    MENU_POPUP,
} menu_kind;

/* The target of the items of one menu. */
@interface PABMenuTarget : NSObject <NSMenuDelegate, NSMenuItemValidation> {
  @public
    menu_kind kind;
    /* Indexed by the tag of the menu items: id, enabled, checkable. */
    NSMutableArray<NSString *> *ids;
    NSMutableArray<NSNumber *> *enabled;
    NSMutableArray<NSNumber *> *checkable;
    NSString *chosen;
}
@end

static void push_menu_event(pam_desktop_backend_event_kind kind, NSString *_Nullable id, bool later)
{
    pam_desktop_backend_event event = {.kind = kind};
    if (id)
        event.u.menu_action.id = pab_str(id);
    if (later)
        events_push_later(&event);
    else
        events_push(&event);
}

@implementation PABMenuTarget
- (instancetype)initWithKind:(menu_kind)value
{
    if ((self = [super init])) {
        kind = value;
        ids = [NSMutableArray new];
        enabled = [NSMutableArray new];
        checkable = [NSMutableArray new];
    }
    return self;
}

- (void)menuAction:(NSMenuItem *)sender
{
    NSInteger tag = sender.tag;
    if (tag < 0 || (NSUInteger)tag >= ids.count)
        return;
    if (checkable[tag].boolValue)
        sender.state = sender.state == 0 ? 1 : 0;
    NSString *id = ids[tag];
    if (kind == MENU_POPUP)
        chosen = id;
    else
        push_menu_event(PAM_DESKTOP_EVENT_MENU_ACTION, id, false);
}

/* The status item itself was clicked (it has no menu). */
- (void)statusItemClicked:(id)sender { push_menu_event(PAM_DESKTOP_EVENT_TRAY_ACTIVATED, nil, false); }

- (BOOL)validateMenuItem:(NSMenuItem *)item
{
    NSInteger tag = item.tag;
    if (tag < 0 || (NSUInteger)tag >= ids.count)
        return YES;
    return enabled[tag].boolValue;
}

- (void)menuWillOpen:(NSMenu *)menu
{
    if (kind == MENU_TRAY)
        push_menu_event(PAM_DESKTOP_EVENT_TRAY_ACTIVATED, nil, true);
}

/* Registers an item that reports `id` and returns its tag. */
- (NSInteger)registerItem:(NSString *)id enabled:(bool)is_enabled checkable:(bool)is_checkable
{
    [ids addObject:id];
    [enabled addObject:@(is_enabled)];
    [checkable addObject:@(is_checkable)];
    return (NSInteger)ids.count - 1;
}

- (nullable NSString *)takeChosen
{
    NSString *value = chosen;
    chosen = nil;
    return value;
}
@end

static NSMenuItem *menu_item(NSString *label, SEL _Nullable action, bool has_accelerator,
                             pam_desktop_modifiers modifiers, NSString *_Nullable key)
{
    NSString *equivalent = has_accelerator ? key_equivalent(key ?: @"") : @"";
    NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:label action:action keyEquivalent:equivalent];
    if (has_accelerator)
        item.keyEquivalentModifierMask = modifier_mask(modifiers);
    return item;
}

static NSMenu *build_menu(NSString *title, const pam_desktop_menu_node *nodes, size_t count, PABMenuTarget *target);

static bool is_blank(pam_desktop_str label)
{
    for (size_t i = 0; i < label.len; i++) {
        char c = label.ptr[i];
        if (!(c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'))
            return false;
    }
    return true;
}

static NSString *menu_role(int8_t role, NSString *app)
{
    char *label = pam_desktop_i18n_menu_label("", role, app.UTF8String);
    NSString *text = label ? @(label) : @"";
    free(label);
    return text ?: @"";
}

/* Adds one node to a native menu. Items without a platform role report
   through `target`. */
static void add_node(NSMenu *menu, const pam_desktop_menu_node *node, PABMenuTarget *target)
{
    switch (node->kind) {
    case PAM_DESKTOP_MENU_SEPARATOR: [menu addItem:NSMenuItem.separatorItem]; return;
    case PAM_DESKTOP_MENU_SUBMENU: {
        NSString *label = ns_string(node->label);
        NSMenuItem *item = menu_item(label, NULL, false, (pam_desktop_modifiers){0}, nil);
        item.submenu = build_menu(label, node->children, node->child_count, target);
        item.enabled = node->enabled;
        [menu addItem:item];
        return;
    }
    case PAM_DESKTOP_MENU_ITEM: break;
    }
    int8_t role = node->role;
    bool has_role = role != PAM_DESKTOP_UNSET;
    pam_desktop_modifiers modifiers = node->accelerator.modifiers;
    NSString *key = node->has_accelerator ? ns_string(node->accelerator.key) : nil;
    bool has_accelerator = node->has_accelerator;
    if (!has_accelerator && has_role)
        has_accelerator = role_accelerator(role, &modifiers, &key);
    NSString *label = has_role && is_blank(node->label) ? menu_role(role, application_name()) : ns_string(node->label);
    SEL selector = has_role ? role_selector(role) : NULL;
    NSMenuItem *item;
    if (selector) {
        item = menu_item(label, node->enabled ? selector : NULL, has_accelerator, modifiers, key);
    } else {
        NSString *reported = role == PAM_DESKTOP_MENU_ROLE_PREFERENCES ? @"role:preferences" : ns_string(node->id);
        item = menu_item(label, @selector(menuAction:), has_accelerator, modifiers, key);
        item.tag = [target registerItem:reported enabled:node->enabled checkable:node->checked != PAM_DESKTOP_UNSET];
        item.target = target;
    }
    if (node->checked != PAM_DESKTOP_UNSET)
        item.state = node->checked ? 1 : 0;
    [menu addItem:item];
}

static NSMenu *build_menu(NSString *title, const pam_desktop_menu_node *nodes, size_t count, PABMenuTarget *target)
{
    NSMenu *menu = [[NSMenu alloc] initWithTitle:title];
    for (size_t i = 0; i < count; i++)
        add_node(menu, &nodes[i], target);
    return menu;
}

static pam_desktop_menu_node role_item(const char *label, int8_t role)
{
    return (pam_desktop_menu_node){.kind = PAM_DESKTOP_MENU_ITEM, .id = {"", 0}, .label = {label, strlen(label)},
                                   .enabled = true, .checked = PAM_DESKTOP_UNSET, .role = role};
}

static pam_desktop_menu_node separator(void)
{
    return (pam_desktop_menu_node){.kind = PAM_DESKTOP_MENU_SEPARATOR, .id = {"", 0}, .label = {"", 0},
                                   .checked = PAM_DESKTOP_UNSET, .role = PAM_DESKTOP_UNSET};
}

static pam_desktop_menu_node submenu(const char *label, const pam_desktop_menu_node *children, size_t count)
{
    return (pam_desktop_menu_node){.kind = PAM_DESKTOP_MENU_SUBMENU, .id = {"", 0}, .label = {label, strlen(label)},
                                   .enabled = true, .checked = PAM_DESKTOP_UNSET, .role = PAM_DESKTOP_UNSET,
                                   .children = children, .child_count = count};
}

static bool is_application_menu(const pam_desktop_menu_node *node)
{
    if (node->kind != PAM_DESKTOP_MENU_SUBMENU)
        return false;
    for (size_t i = 0; i < node->child_count; i++) {
        const pam_desktop_menu_node *child = &node->children[i];
        if (child->kind != PAM_DESKTOP_MENU_ITEM)
            continue;
        switch (child->role) {
        case PAM_DESKTOP_MENU_ROLE_ABOUT:
        case PAM_DESKTOP_MENU_ROLE_QUIT:
        case PAM_DESKTOP_MENU_ROLE_PREFERENCES:
        case PAM_DESKTOP_MENU_ROLE_HIDE:
        case PAM_DESKTOP_MENU_ROLE_HIDE_OTHERS:
        case PAM_DESKTOP_MENU_ROLE_SHOW_ALL: return true;
        default: break;
        }
    }
    return false;
}

/* Delivers notification activations to the main thread. */
@interface PABNotificationDelegate : NSObject <UNUserNotificationCenterDelegate>
@end

@implementation PABNotificationDelegate
/* Notifications also show while the application is in front. */
- (void)userNotificationCenter:(UNUserNotificationCenter *)center
       willPresentNotification:(UNNotification *)notification
         withCompletionHandler:(void (^)(UNNotificationPresentationOptions))completion
{
    completion(UNNotificationPresentationOptionBanner | UNNotificationPresentationOptionList |
               UNNotificationPresentationOptionSound);
}

/* The user activated a notification. */
- (void)userNotificationCenter:(UNUserNotificationCenter *)center
    didReceiveNotificationResponse:(UNNotificationResponse *)response
             withCompletionHandler:(void (^)(void))completion
{
    NSString *id = response.notification.request.identifier ?: @"";
    NSString *pressed = response.actionIdentifier;
    NSString *action = [pressed isEqualToString:UNNotificationDefaultActionIdentifier] ? nil : pressed;
    main_thread_run(^{
      pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_NOTIFICATION_ACTIVATED};
      event.u.notification_activated.id = pab_str(id);
      pam_desktop_str chosen = pab_str(action);
      event.u.notification_activated.action = action ? &chosen : NULL;
      events_push(&event);
    });
    completion();
}
@end

@implementation PABShell {
    /* Target of the menu bar's items. */
    PABMenuTarget *menu_target;
    NSStatusItem *tray_item;
    /* Kept alive: menu items and the button reference it weakly. */
    PABMenuTarget *tray_target;
    PABNotificationDelegate *notifications;
    /* Every set of buttons used so far, as categories. */
    NSMutableArray<UNNotificationCategory *> *categories;
    /* The monitor of key presses in other applications. */
    id global_monitor;
    NSMutableArray<NSArray *> *global_shortcuts;
}

- (instancetype)init
{
    if ((self = [super init])) {
        categories = [NSMutableArray new];
        global_shortcuts = [NSMutableArray new];
    }
    return self;
}

- (void)setMenuBar:(pam_desktop_menu)menu
{
    NSString *name = application_name();
    const char *app = name.UTF8String ?: "";
    pam_desktop_menu_node edit[7], window[5], defaults[2], application[7];
    edit[0] = role_item(pam_desktop_i18n_text(PAM_DESKTOP_TEXT_UNDO), PAM_DESKTOP_MENU_ROLE_UNDO);
    edit[1] = role_item(pam_desktop_i18n_text(PAM_DESKTOP_TEXT_REDO), PAM_DESKTOP_MENU_ROLE_REDO);
    edit[2] = separator();
    edit[3] = role_item(pam_desktop_i18n_text(PAM_DESKTOP_TEXT_CUT), PAM_DESKTOP_MENU_ROLE_CUT);
    edit[4] = role_item(pam_desktop_i18n_text(PAM_DESKTOP_TEXT_COPY), PAM_DESKTOP_MENU_ROLE_COPY);
    edit[5] = role_item(pam_desktop_i18n_text(PAM_DESKTOP_TEXT_PASTE), PAM_DESKTOP_MENU_ROLE_PASTE);
    edit[6] = role_item(pam_desktop_i18n_text(PAM_DESKTOP_TEXT_SELECT_ALL), PAM_DESKTOP_MENU_ROLE_SELECT_ALL);
    window[0] = role_item(pam_desktop_i18n_text(PAM_DESKTOP_TEXT_MINIMIZE), PAM_DESKTOP_MENU_ROLE_MINIMIZE);
    window[1] = role_item(pam_desktop_i18n_text(PAM_DESKTOP_TEXT_ZOOM), PAM_DESKTOP_MENU_ROLE_ZOOM);
    window[2] = role_item(pam_desktop_i18n_text(PAM_DESKTOP_TEXT_ENTER_FULL_SCREEN),
                          PAM_DESKTOP_MENU_ROLE_TOGGLE_FULL_SCREEN);
    window[3] = separator();
    window[4] = role_item(pam_desktop_i18n_text(PAM_DESKTOP_TEXT_CLOSE), PAM_DESKTOP_MENU_ROLE_CLOSE_WINDOW);
    defaults[0] = submenu(pam_desktop_i18n_text(PAM_DESKTOP_TEXT_EDIT), edit, 7);
    defaults[1] = submenu(pam_desktop_i18n_text(PAM_DESKTOP_TEXT_WINDOW), window, 5);
    /* The menu named after the application, which every Mac program has. */
    char *about = pam_desktop_i18n_menu_label("", PAM_DESKTOP_MENU_ROLE_ABOUT, app);
    char *hide = pam_desktop_i18n_menu_label("", PAM_DESKTOP_MENU_ROLE_HIDE, app);
    char *quit = pam_desktop_i18n_menu_label("", PAM_DESKTOP_MENU_ROLE_QUIT, app);
    application[0] = role_item(about ? about : "", PAM_DESKTOP_MENU_ROLE_ABOUT);
    application[1] = separator();
    application[2] = role_item(hide ? hide : "", PAM_DESKTOP_MENU_ROLE_HIDE);
    application[3] = role_item(pam_desktop_i18n_text(PAM_DESKTOP_TEXT_HIDE_OTHERS), PAM_DESKTOP_MENU_ROLE_HIDE_OTHERS);
    application[4] = role_item(pam_desktop_i18n_text(PAM_DESKTOP_TEXT_SHOW_ALL), PAM_DESKTOP_MENU_ROLE_SHOW_ALL);
    application[5] = separator();
    application[6] = role_item(quit ? quit : "", PAM_DESKTOP_MENU_ROLE_QUIT);
    pam_desktop_menu_node application_menu = submenu(app, application, 7);

    const pam_desktop_menu_node *nodes = menu.count ? menu.nodes : defaults;
    size_t count = menu.count ? menu.count : 2;
    PABMenuTarget *target = [[PABMenuTarget alloc] initWithKind:MENU_BAR];
    NSMenu *bar = [[NSMenu alloc] initWithTitle:name];
    if (!(count > 0 && is_application_menu(&nodes[0])))
        add_node(bar, &application_menu, target);
    for (size_t i = 0; i < count; i++)
        add_node(bar, &nodes[i], target);
    NSApp.mainMenu = bar;
    menu_target = target;
    free(about);
    free(hide);
    free(quit);
}

/* Opens a context menu at `position` of `view`. The menu tracks the pointer
   in its own run loop, so it opens once the runtime is idle. */
- (void)popupMenu:(NSView *)view
         position:(pam_desktop_point)position
             menu:(pam_desktop_menu)menu
             done:(pam_desktop_menu_done)done
          context:(void *)context
{
    PABMenuTarget *target = [[PABMenuTarget alloc] initWithKind:MENU_POPUP];
    NSMenu *native = build_menu(@"", menu.nodes, menu.count, target);
    events_defer(^{
      [native popUpMenuPositioningItem:nil atLocation:cg_point(position) inView:view];
      events_defer(^{
        NSString *chosen = [target takeChosen];
        if (chosen) {
            pam_desktop_str id = pab_str(chosen);
            done(context, &id);
        } else {
            done(context, NULL);
        }
      });
    });
}

- (void)setTray:(const pam_desktop_tray_config *)config
{
    if (!config) {
        if (tray_item) {
            [NSStatusBar.systemStatusBar removeStatusItem:tray_item];
            tray_item = nil;
            tray_target = nil;
        }
        return;
    }
    NSStatusItem *item = tray_item ?: [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
    PABMenuTarget *target = [[PABMenuTarget alloc] initWithKind:MENU_TRAY];
    NSStatusBarButton *button = item.button;
    if (button) {
        NSImage *image = config->has_icon ? [[NSImage alloc] initWithContentsOfFile:ns_string(config->icon)]
                                          : [NSApp.applicationIconImage copy];
        image.size = NSMakeSize(18.0, 18.0);
        button.image = image;
        button.toolTip = config->tooltip.len ? ns_string(config->tooltip) : nil;
        button.target = target;
        button.action = @selector(statusItemClicked:);
    }
    if (config->menu.count == 0) {
        item.menu = nil;
    } else {
        NSMenu *menu = build_menu(@"", config->menu.nodes, config->menu.count, target);
        menu.delegate = target;
        item.menu = menu;
    }
    tray_item = item;
    tray_target = target;
}

- (void)pickFiles:(NSWindow *)parent
           config:(const pam_desktop_file_dialog_config *)config
             done:(pam_desktop_files_done)done
          context:(void *)context
{
    NSSavePanel *panel;
    NSOpenPanel *open = nil;
    if (config->kind == PAM_DESKTOP_FILE_DIALOG_SAVE) {
        panel = [NSSavePanel savePanel];
    } else {
        open = [NSOpenPanel openPanel];
        bool folders = config->kind == PAM_DESKTOP_FILE_DIALOG_SELECT_FOLDER;
        open.canChooseFiles = !folders;
        open.canChooseDirectories = folders;
        open.allowsMultipleSelection = config->kind == PAM_DESKTOP_FILE_DIALOG_OPEN_MULTIPLE;
        panel = open;
    }
    panel.canCreateDirectories = YES;
    if (config->title.len) {
        panel.title = ns_string(config->title);
        panel.message = ns_string(config->title);
    }
    if (config->default_name.len)
        panel.nameFieldStringValue = ns_string(config->default_name);
    if (config->has_directory)
        panel.directoryURL = [NSURL fileURLWithPath:ns_string(config->directory)];
    NSMutableArray<NSString *> *extensions = [NSMutableArray new];
    for (size_t i = 0; i < config->filter_count; i++)
        for (size_t e = 0; e < config->filters[i].extensions.count; e++)
            [extensions addObject:ns_string(config->filters[i].extensions.items[e])];
    if (extensions.count && ![extensions containsObject:@"*"] && config->kind != PAM_DESKTOP_FILE_DIALOG_SELECT_FOLDER) {
        NSMutableArray<UTType *> *types = [NSMutableArray new];
        for (NSString *extension in extensions) {
            NSString *bare = extension;
            while ([bare hasPrefix:@"."])
                bare = [bare substringFromIndex:1];
            UTType *type = [UTType typeWithFilenameExtension:bare];
            if (type)
                [types addObject:type];
        }
        if (types.count)
            panel.allowedContentTypes = types;
    }
    __block bool called = false;
    void (^handler)(NSModalResponse) = ^(NSModalResponse response) {
      if (called)
          return;
      called = true;
      NSArray<NSURL *> *urls = @[];
      if (response == NSModalResponseOK)
          urls = open ? open.URLs : (panel.URL ? @[ panel.URL ] : @[]);
      NSMutableArray<NSString *> *paths = [NSMutableArray new];
      for (NSURL *url in urls)
          if (url.path)
              [paths addObject:url.path];
      pam_desktop_str *items = calloc(paths.count + 1, sizeof *items);
      for (NSUInteger i = 0; i < paths.count; i++)
          items[i] = pab_str(paths[i]);
      done(context, items, paths.count);
      free(items);
    };
    if (parent)
        [panel beginSheetModalForWindow:parent completionHandler:handler];
    else
        [panel beginWithCompletionHandler:handler];
}

- (void)showAlert:(NSWindow *)parent
           config:(const pam_desktop_alert_config *)config
             done:(pam_desktop_alert_done)done
          context:(void *)context
{
    NSAlert *alert = [NSAlert new];
    alert.messageText = ns_string(config->title);
    alert.informativeText = ns_string(config->message);
    size_t count = config->button_count > 1 ? config->button_count : 1;
    if (config->button_count == 0)
        [alert addButtonWithTitle:@(pam_desktop_i18n_text(PAM_DESKTOP_TEXT_OK))];
    size_t default_index = 0;
    for (size_t i = 0; i < config->button_count; i++)
        if (config->buttons[i].style != PAM_DESKTOP_ALERT_BUTTON_CANCEL) {
            default_index = i;
            break;
        }
    for (size_t index = 0; index < config->button_count; index++) {
        NSButton *native = [alert addButtonWithTitle:ns_string(config->buttons[index].label)];
        switch (config->buttons[index].style) {
        case PAM_DESKTOP_ALERT_BUTTON_CANCEL: native.keyEquivalent = @"\x1b"; break;
        case PAM_DESKTOP_ALERT_BUTTON_DESTRUCTIVE:
            if ([native respondsToSelector:@selector(setHasDestructiveAction:)]) {
                if (@available(macOS 11.0, *))
                    native.hasDestructiveAction = YES;
            }
            native.keyEquivalent = index == default_index ? @"\r" : @"";
            break;
        case PAM_DESKTOP_ALERT_BUTTON_DEFAULT: native.keyEquivalent = index == default_index ? @"\r" : @""; break;
        }
    }
    void (^answer)(NSModalResponse) = ^(NSModalResponse response) {
      NSInteger index = response - NSAlertFirstButtonReturn;
      bool has = index >= 0 && (size_t)index < count;
      done(context, has, has ? (size_t)index : 0);
    };
    if (parent) {
        __block bool called = false;
        [alert beginSheetModalForWindow:parent
                      completionHandler:^(NSModalResponse response) {
                        if (called)
                            return;
                        called = true;
                        answer(response);
                      }];
    } else {
        events_defer(^{
          answer([alert runModal]);
        });
    }
}

- (void)clipboardSetText:(pam_desktop_str)text
{
    NSPasteboard *pasteboard = NSPasteboard.generalPasteboard;
    [pasteboard clearContents];
    [pasteboard setString:ns_string(text) forType:NSPasteboardTypeString];
}

- (void)clipboardText:(pam_desktop_clipboard_done)done context:(void *)context
{
    NSString *text = [NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString];
    events_defer(^{
      if (text) {
          pam_desktop_str value = pab_str(text);
          done(context, &value);
      } else {
          done(context, NULL);
      }
    });
}

/* The category whose buttons are the notification's (registered the first
   time a set of buttons is used), or nil without buttons. */
- (nullable NSString *)category:(UNUserNotificationCenter *)center config:(const pam_desktop_notification_config *)config
{
    if (config->action_count == 0)
        return nil;
    NSMutableArray<NSString *> *parts = [NSMutableArray new];
    for (size_t i = 0; i < config->action_count; i++)
        [parts addObject:[NSString stringWithFormat:@"%@=%@", ns_string(config->actions[i].id),
                                                    ns_string(config->actions[i].label)]];
    NSString *identifier = [@"pam." stringByAppendingString:[parts componentsJoinedByString:@"|"]];
    bool known = false;
    for (UNNotificationCategory *category in categories)
        known = known || [category.identifier isEqualToString:identifier];
    if (!known) {
        NSMutableArray<UNNotificationAction *> *actions = [NSMutableArray new];
        for (size_t i = 0; i < config->action_count; i++)
            [actions addObject:[UNNotificationAction actionWithIdentifier:ns_string(config->actions[i].id)
                                                                    title:ns_string(config->actions[i].label)
                                                                  options:UNNotificationActionOptionForeground]];
        [categories addObject:[UNNotificationCategory categoryWithIdentifier:identifier
                                                                     actions:actions
                                                           intentIdentifiers:@[]
                                                                     options:0]];
        [center setNotificationCategories:[NSSet setWithArray:categories]];
    }
    return identifier;
}

/* Posts a notification through the notification center, asking the user
   for permission the first time. Without a bundle identifier (a bare
   executable) the system offers no notifications at all. */
- (void)notify:(const pam_desktop_notification_config *)config
{
    if (!NSBundle.mainBundle.bundleIdentifier)
        return;
    UNUserNotificationCenter *center = UNUserNotificationCenter.currentNotificationCenter;
    if (!notifications) {
        notifications = [PABNotificationDelegate new];
        center.delegate = notifications;
    }
    NSString *category = [self category:center config:config];
    NSString *id = ns_string(config->id), *title = ns_string(config->title), *body = ns_string(config->body);
    [center requestAuthorizationWithOptions:UNAuthorizationOptionAlert | UNAuthorizationOptionSound
                          completionHandler:^(BOOL granted, NSError *error) {
                            if (!granted)
                                return;
                            UNMutableNotificationContent *content = [UNMutableNotificationContent new];
                            content.title = title;
                            content.body = body;
                            content.sound = UNNotificationSound.defaultSound;
                            if (category)
                                content.categoryIdentifier = category;
                            NSString *identifier = id.length ? id : NSUUID.UUID.UUIDString;
                            UNNotificationRequest *request = [UNNotificationRequest requestWithIdentifier:identifier
                                                                                                  content:content
                                                                                                  trigger:nil];
                            [UNUserNotificationCenter.currentNotificationCenter addNotificationRequest:request
                                                                                 withCompletionHandler:nil];
                          }];
}

/* Shortcuts of the focused window are matched by the core. Global ones are
   watched while other applications are in front. */
- (void)setShortcuts:(const pam_desktop_shortcut *)shortcuts count:(size_t)count
{
    [global_shortcuts removeAllObjects];
    for (size_t i = 0; i < count; i++) {
        if (!shortcuts[i].global)
            continue;
        pam_desktop_modifiers m = shortcuts[i].accelerator.modifiers;
        [global_shortcuts addObject:@[
            ns_string(shortcuts[i].id), ns_string(shortcuts[i].accelerator.key),
            @((m.shift ? 1 : 0) | (m.control ? 2 : 0) | (m.alt ? 4 : 0) | (m.meta ? 8 : 0))
        ]];
    }
    if (global_shortcuts.count == 0) {
        if (global_monitor) {
            [NSEvent removeMonitor:global_monitor];
            global_monitor = nil;
        }
    } else if (!global_monitor) {
        NSMutableArray<NSArray *> *registered = global_shortcuts;
        global_monitor = [NSEvent
            addGlobalMonitorForEventsMatchingMask:NSEventMaskKeyDown
                                          handler:^(NSEvent *event) {
                                            NSString *key = key_name(event);
                                            pam_desktop_modifiers m = events_modifiers(event.modifierFlags);
                                            int bits = (m.shift ? 1 : 0) | (m.control ? 2 : 0) | (m.alt ? 4 : 0) |
                                                       (m.meta ? 8 : 0);
                                            for (NSArray *shortcut in registered) {
                                                NSString *wanted = shortcut[1];
                                                bool same = [wanted isEqualToString:key] ||
                                                            eq_ignore_ascii_case(wanted, key);
                                                if ([shortcut[2] intValue] == bits && same) {
                                                    push_menu_event(PAM_DESKTOP_EVENT_SHORTCUT, shortcut[0], false);
                                                    return;
                                                }
                                            }
                                          }];
    }
}

/* Releases what outlives the windows: the status item and the monitor. */
- (void)shutdown
{
    [self setTray:NULL];
    [self setShortcuts:NULL count:0];
    if (notifications && NSBundle.mainBundle.bundleIdentifier)
        UNUserNotificationCenter.currentNotificationCenter.delegate = nil;
    notifications = nil;
}
@end

void window_command(NSWindow *window, const pam_desktop_window_command *command)
{
    pam_desktop_window_state state = window_state(window);
    switch (command->kind) {
    case PAM_DESKTOP_WINDOW_SET_TITLE: window.title = ns_string(command->text); break;
    case PAM_DESKTOP_WINDOW_SET_SIZE: [window setContentSize:cg_size(command->size)]; break;
    case PAM_DESKTOP_WINDOW_SET_MIN_SIZE:
        window.contentMinSize = command->has_value ? cg_size(command->size) : NSZeroSize;
        break;
    case PAM_DESKTOP_WINDOW_SET_RESIZABLE: {
        NSWindowStyleMask style = window.styleMask;
        if (command->flag)
            style |= NSWindowStyleMaskResizable;
        else
            style &= ~NSWindowStyleMaskResizable;
        window.styleMask = style;
        break;
    }
    case PAM_DESKTOP_WINDOW_MINIMIZE: [window miniaturize:nil]; break;
    case PAM_DESKTOP_WINDOW_MAXIMIZE:
        if (!state.maximized && !state.full_screen)
            [window zoom:nil];
        break;
    case PAM_DESKTOP_WINDOW_RESTORE:
        if (state.full_screen)
            [window toggleFullScreen:nil];
        else if (state.minimized)
            [window deminiaturize:nil];
        else if (state.maximized)
            [window zoom:nil];
        else
            [window makeKeyAndOrderFront:nil];
        break;
    case PAM_DESKTOP_WINDOW_SET_FULL_SCREEN:
        if (state.full_screen != command->flag)
            [window toggleFullScreen:nil];
        break;
    case PAM_DESKTOP_WINDOW_FOCUS:
        [NSApp activateIgnoringOtherApps:YES];
        [window makeKeyAndOrderFront:nil];
        break;
    case PAM_DESKTOP_WINDOW_CENTER: [window center]; break;
    case PAM_DESKTOP_WINDOW_SET_ALWAYS_ON_TOP: window.level = command->flag ? NSFloatingWindowLevel : NSNormalWindowLevel; break;
    case PAM_DESKTOP_WINDOW_SHOW: [window makeKeyAndOrderFront:nil]; break;
    case PAM_DESKTOP_WINDOW_HIDE: [window orderOut:nil]; break;
    case PAM_DESKTOP_WINDOW_CLOSE: [window close]; break;
    case PAM_DESKTOP_WINDOW_SET_BADGE:
        NSApp.dockTile.badgeLabel =
            command->has_value && command->badge > 0 ? [NSString stringWithFormat:@"%u", command->badge] : nil;
        break;
    case PAM_DESKTOP_WINDOW_SET_PROGRESS:
        NSApp.dockTile.badgeLabel =
            command->has_value
                ? [NSString stringWithFormat:@"%u%%", pab_u32(roundf(pab_clampf(command->progress, 0.0f, 1.0f) * 100.0f))]
                : nil;
        break;
    }
}
