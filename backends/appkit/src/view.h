/* view.rs: the views behind a scene node. */
#ifndef PAB_VIEW_H
#define PAB_VIEW_H
#import "appkit.h"
#import "text.h"

NS_ASSUME_NONNULL_BEGIN

/* What a PamView paints. Owned deep copies (values.c). */
typedef struct pab_view_state {
    pam_desktop_decoration decoration;
    bool has_text;
    pam_desktop_text_content text;
    bool has_image;
    pam_desktop_image_content image;
    /* Painted above the image and below the text and the children. */
    pam_desktop_draw_command *drawing;
    size_t drawing_count;
    /* Range of the text painted as selected (UTF-16 offsets). */
    bool has_selection;
    uint32_t selection[2];
    /* The engine's exact geometry before the frame was snapped. */
    bool has_text_geometry;
    pam_desktop_text_geometry text_geometry;
} pab_view_state;

/* Called with true when keyboard focus enters a view's subtree and with
   false when it leaves. */
typedef void (^pab_focus_listener)(bool focused);

/* The view of every node (Rust `PamView`). */
@interface PABPamView : NSView
- (instancetype)initWithId:(pam_desktop_node_id)nodeId;
@property(readonly) pam_desktop_node_id nodeId;
/* Read only: the state the view paints. */
@property(readonly) const pab_view_state *state;
@property(readonly, nullable) PABParagraph *paragraph;
@property(readonly, nullable) CGImageRef image;
- (void)setPointerEventsSelf:(bool)targetSelf children:(bool)targetChildren;
- (void)setDecoration:(const pam_desktop_decoration *)decoration;
- (void)setText:(const pam_desktop_text_content *_Nullable)content;
- (void)setTextGeometry:(pam_desktop_text_geometry)geometry;
/* `image` is retained; NULL content clears it. */
- (void)setImage:(const pam_desktop_image_content *_Nullable)content image:(nullable CGImageRef)image;
- (void)setDrawing:(const pam_desktop_draw_command *_Nullable)commands count:(size_t)count;
- (void)setTextSelection:(const uint32_t *_Nullable)range;
- (void)sizeChanged;
- (void)place:(pam_desktop_rect)frame linear:(pam_desktop_affine)linear;
- (void)retire;
- (void)setKeyCapture:(pam_desktop_str)keys;
- (bool)capturesKey:(NSString *)key;
- (void)setFocusable:(bool)focusable;
- (bool)focusable;
- (void)setCursor:(pam_desktop_cursor)cursor;
- (void)setPressable:(bool)pressable;
- (void)setFocusListener:(nullable pab_focus_listener)listener;
- (void)notifyFocus:(bool)focused;
- (void)setContextMenuHidden:(bool)hidden;
- (bool)contextMenuHidden;
- (pam_desktop_color)authoredBackground;
/* The UTF-16 offset of the character boundary nearest to `point`; false
   without text. */
- (bool)textIndexAt:(pam_desktop_point)point index:(uint32_t *)index;
@end

/* A flipped view that paints nothing (Rust `PlainView`). */
@interface PABPlainView : NSView
- (void)place:(pam_desktop_rect)frame linear:(pam_desktop_affine)linear;
- (void)retire;
@end

/* Everything native a node owns besides its specialised hosts. */
@interface PABNodeView : NSObject
- (instancetype)initWithId:(pam_desktop_node_id)nodeId;
@property(readonly) PABPamView *view;
- (pam_desktop_rect)frame;
/* The views this node contributes to its parent, back to front. */
- (void)stack:(NSMutableArray<NSView *> *)into;
- (NSView *)contentView;
- (NSView *)contentParent;
- (void)setDecoration:(const pam_desktop_decoration *)decoration;
- (void)setFrame:(pam_desktop_rect)frame;
- (void)setLayer:(const pam_desktop_layer_state *)layer;
- (void)detach;
@end

bool gpu_filters_available(void);
/* Whether the first box behind `view` with a mostly opaque background is
   dark; false when none (`*known` false). */
bool backdrop_is_dark(NSView *view, bool *known);
PABPamView *_Nullable node_view_of(NSView *_Nullable view);
void arrange(NSView *parent, NSArray<NSView *> *wanted);
NSView *_Nullable responder_view(NSResponder *_Nullable responder);
/* A view's window backing scale, at least 1. */
float view_scale(NSView *view);

NS_ASSUME_NONNULL_END
#endif
