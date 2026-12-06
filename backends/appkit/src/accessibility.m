/* accessibility.rs: roles, names, values and actions of a node's view for
 * VoiceOver, and announcements of live regions. */
#import "accessibility.h"

@implementation PABApplied
- (instancetype)init
{
    if ((self = [super init]))
        announced = @"";
    return self;
}
@end

/* The AppKit role (and subrole) of a role. */
static NSAccessibilityRole native_role(pam_desktop_role role, NSAccessibilitySubrole _Nullable *_Nonnull subrole)
{
    *subrole = nil;
    switch (role) {
    case PAM_DESKTOP_ROLE_GENERIC:
    case PAM_DESKTOP_ROLE_ALERT:
    case PAM_DESKTOP_ROLE_SUMMARY:
    case PAM_DESKTOP_ROLE_LIST_ITEM: return NSAccessibilityGroupRole;
    case PAM_DESKTOP_ROLE_BUTTON: return NSAccessibilityButtonRole;
    case PAM_DESKTOP_ROLE_TEXT_INPUT: return NSAccessibilityTextFieldRole;
    case PAM_DESKTOP_ROLE_IMAGE: return NSAccessibilityImageRole;
    case PAM_DESKTOP_ROLE_SWITCH: *subrole = NSAccessibilitySwitchSubrole; return NSAccessibilityCheckBoxRole;
    case PAM_DESKTOP_ROLE_SLIDER: return NSAccessibilitySliderRole;
    case PAM_DESKTOP_ROLE_CHECKBOX: return NSAccessibilityCheckBoxRole;
    case PAM_DESKTOP_ROLE_COMBO_BOX: return NSAccessibilityComboBoxRole;
    case PAM_DESKTOP_ROLE_HEADING:
    case PAM_DESKTOP_ROLE_TEXT:
    case PAM_DESKTOP_ROLE_TIMER: return NSAccessibilityStaticTextRole;
    case PAM_DESKTOP_ROLE_LINK: return NSAccessibilityLinkRole;
    case PAM_DESKTOP_ROLE_MENU: return NSAccessibilityMenuRole;
    case PAM_DESKTOP_ROLE_MENU_BAR: return NSAccessibilityMenuBarRole;
    case PAM_DESKTOP_ROLE_MENU_ITEM: return NSAccessibilityMenuItemRole;
    case PAM_DESKTOP_ROLE_PROGRESS_BAR: return NSAccessibilityProgressIndicatorRole;
    case PAM_DESKTOP_ROLE_RADIO: return NSAccessibilityRadioButtonRole;
    case PAM_DESKTOP_ROLE_RADIO_GROUP: return NSAccessibilityRadioGroupRole;
    case PAM_DESKTOP_ROLE_SCROLL_BAR: return NSAccessibilityScrollBarRole;
    case PAM_DESKTOP_ROLE_SEARCH: *subrole = NSAccessibilitySearchFieldSubrole; return NSAccessibilityTextFieldRole;
    case PAM_DESKTOP_ROLE_SPIN_BUTTON: return NSAccessibilityIncrementorRole;
    case PAM_DESKTOP_ROLE_TAB: *subrole = NSAccessibilityTabButtonSubrole; return NSAccessibilityRadioButtonRole;
    case PAM_DESKTOP_ROLE_TAB_LIST: return NSAccessibilityTabGroupRole;
    case PAM_DESKTOP_ROLE_TOGGLE_BUTTON: *subrole = NSAccessibilityToggleSubrole; return NSAccessibilityCheckBoxRole;
    case PAM_DESKTOP_ROLE_TOOLBAR: return NSAccessibilityToolbarRole;
    case PAM_DESKTOP_ROLE_GRID: return NSAccessibilityGridRole;
    case PAM_DESKTOP_ROLE_LIST: return NSAccessibilityListRole;
    case PAM_DESKTOP_ROLE_DIALOG: *subrole = NSAccessibilityDialogSubrole; return NSAccessibilityGroupRole;
    }
    return NSAccessibilityGroupRole;
}

/* Roles whose default action is a press. */
static bool is_pressable(pam_desktop_role role)
{
    switch (role) {
    case PAM_DESKTOP_ROLE_BUTTON:
    case PAM_DESKTOP_ROLE_LINK:
    case PAM_DESKTOP_ROLE_SWITCH:
    case PAM_DESKTOP_ROLE_CHECKBOX:
    case PAM_DESKTOP_ROLE_RADIO:
    case PAM_DESKTOP_ROLE_TAB:
    case PAM_DESKTOP_ROLE_MENU_ITEM:
    case PAM_DESKTOP_ROLE_TOGGLE_BUTTON:
    case PAM_DESKTOP_ROLE_COMBO_BOX: return true;
    default: return false;
    }
}

void announce_in(NSWindow *window, NSString *text, bool assertive)
{
    NSAccessibilityPriorityLevel priority = assertive ? NSAccessibilityPriorityHigh : NSAccessibilityPriorityMedium;
    NSAccessibilityPostNotificationWithUserInfo(
        window, NSAccessibilityAnnouncementRequestedNotification,
        @{NSAccessibilityAnnouncementKey : text, NSAccessibilityPriorityKey : @((NSInteger)priority)});
}

bool screen_reader_active(void) { return NSWorkspace.sharedWorkspace.isVoiceOverEnabled; }

static NSString *_Nullable optional(pam_desktop_str value) { return value.len ? ns_string(value) : nil; }

void accessibility_apply(PABPamView *view, NSView *control, pam_desktop_node_id node_id,
                         const pam_desktop_accessibility *accessibility, NSString *text, PABApplied *applied)
{
    pam_desktop_accessibility plain = {.role = PAM_DESKTOP_ROLE_GENERIC, .label = {"", 0}, .hint = {"", 0},
                                       .identifier = {"", 0}, .value_text = {"", 0}, .checked = PAM_DESKTOP_UNSET,
                                       .selected = PAM_DESKTOP_UNSET, .expanded = PAM_DESKTOP_UNSET};
    const pam_desktop_accessibility *described = accessibility ? accessibility : &plain;
    NSString *name = described->label.len == 0 ? (text ?: @"") : ns_string(described->label);
    NSView *target = control ?: view;

    target.accessibilityHelp = optional(described->hint);
    target.accessibilityIdentifier = optional(described->identifier);
    target.accessibilityEnabled = !described->disabled;
    if (control) {
        target.accessibilityLabel = name.length ? name : nil;
        view.accessibilityElement = NO;
        [view setPressable:false];
    } else {
        pam_desktop_role role = accessibility ? accessibility->role
                                : text        ? PAM_DESKTOP_ROLE_TEXT
                                              : PAM_DESKTOP_ROLE_GENERIC;
        NSAccessibilitySubrole subrole;
        NSAccessibilityRole native = native_role(role, &subrole);
        bool exposed = !described->hidden && !described->hide_descendants &&
                       (role != PAM_DESKTOP_ROLE_GENERIC || name.length > 0 || described->action_count > 0 ||
                        described->live != PAM_DESKTOP_LIVE_OFF);
        view.accessibilityElement = exposed;
        view.accessibilityRole = native;
        view.accessibilitySubrole = subrole;
        [view setPressable:exposed && is_pressable(role) && !described->disabled];

        bool static_text =
            role == PAM_DESKTOP_ROLE_TEXT || role == PAM_DESKTOP_ROLE_HEADING || role == PAM_DESKTOP_ROLE_TIMER;
        view.accessibilityLabel = static_text || name.length == 0 ? nil : name;
        id value = nil;
        if (static_text)
            value = name.length ? name : nil;
        else if (described->checked != PAM_DESKTOP_UNSET)
            value = @((NSInteger)described->checked);
        else if (described->has_range)
            value = @(described->range[2]);
        else
            value = optional(described->value_text);
        view.accessibilityValue = value;
        view.accessibilityMinValue = described->has_range ? @(described->range[0]) : nil;
        view.accessibilityMaxValue = described->has_range ? @(described->range[1]) : nil;
        view.accessibilityValueDescription = described->has_range || described->checked != PAM_DESKTOP_UNSET
                                                 ? optional(described->value_text)
                                                 : nil;
        view.accessibilitySelected = described->selected == 1;
        view.accessibilityExpanded = described->expanded == 1;

        if (described->hide_descendants != applied->children_hidden) {
            applied->children_hidden = described->hide_descendants;
            view.accessibilityHidden = described->hide_descendants;
            view.accessibilityChildren = described->hide_descendants ? @[] : nil;
        }

        if (described->action_count == 0) {
            view.accessibilityCustomActions = nil;
        } else {
            NSMutableArray<NSAccessibilityCustomAction *> *actions = [NSMutableArray new];
            for (size_t i = 0; i < described->action_count; i++) {
                NSString *action_name = ns_string(described->actions[i].name);
                [actions addObject:[[NSAccessibilityCustomAction alloc]
                                       initWithName:ns_string(described->actions[i].label)
                                            handler:^BOOL {
                                              pam_desktop_backend_event event = {
                                                  .kind = PAM_DESKTOP_EVENT_ACCESSIBILITY_ACTION};
                                              event.u.accessibility_action.id = node_id;
                                              event.u.accessibility_action.name = pab_str(action_name);
                                              events_push(&event);
                                              return YES;
                                            }]];
            }
            view.accessibilityCustomActions = actions;
        }
    }

    if (described->live != PAM_DESKTOP_LIVE_OFF && name.length > 0 && ![name isEqualToString:applied->announced]) {
        NSWindow *window = view.window;
        if (window)
            announce_in(window, name, described->live == PAM_DESKTOP_LIVE_ASSERTIVE);
    }
    applied->announced = name;
}
