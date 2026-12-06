/* shell.rs: menus, tray, dialogs, clipboard, notifications, appearance and
 * window commands. */
#ifndef PAB_SHELL_H
#define PAB_SHELL_H
#import "appkit.h"

NS_ASSUME_NONNULL_BEGIN

NSCursor *_Nullable native_cursor(pam_desktop_cursor cursor);
bool is_dark(NSAppearance *appearance);
/* -1 follows the system, else forces dark (1) or light (0). */
void set_appearance(int8_t dark);
bool system_is_dark(bool forced);
bool reduced_motion(void);
id watch_display_options(void);
void unwatch_display_options(id registration);
bool shell_share(NSView *view, const pam_desktop_share_request *request);
NSString *application_name(void);
/* The key equivalent string of a W3C key name (tests). */
NSString *key_equivalent(NSString *key);

@interface PABShell : NSObject
- (void)setMenuBar:(pam_desktop_menu)menu;
- (void)popupMenu:(NSView *)view
         position:(pam_desktop_point)position
             menu:(pam_desktop_menu)menu
             done:(pam_desktop_menu_done)done
          context:(void *_Nullable)context;
- (void)setTray:(const pam_desktop_tray_config *_Nullable)config;
- (void)pickFiles:(nullable NSWindow *)parent
           config:(const pam_desktop_file_dialog_config *)config
             done:(pam_desktop_files_done)done
          context:(void *_Nullable)context;
- (void)showAlert:(nullable NSWindow *)parent
           config:(const pam_desktop_alert_config *)config
             done:(pam_desktop_alert_done)done
          context:(void *_Nullable)context;
- (void)clipboardSetText:(pam_desktop_str)text;
- (void)clipboardText:(pam_desktop_clipboard_done)done context:(void *_Nullable)context;
- (void)notify:(const pam_desktop_notification_config *)config;
- (void)setShortcuts:(const pam_desktop_shortcut *_Nullable)shortcuts count:(size_t)count;
- (void)shutdown;
@end

void window_command(NSWindow *window, const pam_desktop_window_command *command);

NS_ASSUME_NONNULL_END
#endif
