/* printing.rs */
#ifndef PAB_PRINTING_H
#define PAB_PRINTING_H
#import "appkit.h"

NS_ASSUME_NONNULL_BEGIN
/* Runs the print panel for `document`, then calls `done` once. */
void printing_print(const pam_desktop_print_document *document, pam_desktop_print_done done, void *_Nullable context);
NS_ASSUME_NONNULL_END
#endif
