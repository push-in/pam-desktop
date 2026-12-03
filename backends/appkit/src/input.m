/* input.rs: text entry with NSTextField (one line) and NSTextView in a
 * scroll view (several lines). A control that is not being edited shows its
 * value as the node's own text, painted like any text node. */
#import "input.h"
#import "text.h"
#import "values.h"
#import "window.h"

/* What a field changed on the window's shared field editor, to put back
   when it loses focus. */
@interface PABEditorStyle : NSObject {
  @public
    NSColor *caret;
    NSDictionary<NSAttributedStringKey, id> *selection;
    bool spelling;
}
@end

@implementation PABEditorStyle
@end

static pam_desktop_size size_zero(void) { return (pam_desktop_size){0.0f, 0.0f}; }

/* The colour of the hint: the authored one, else the text colour at 45%,
   like the GTK backend; false leaves it to the system. */
static bool placeholder_color(const pam_desktop_input_config *config, pam_desktop_color *out)
{
    if (config->has_placeholder_color) {
        *out = config->placeholder_color;
        return true;
    }
    if (config->has_color) {
        *out = pam_desktop_color_with_alpha(config->color, 0.45f);
        return true;
    }
    return false;
}

/* Whether the editor is its window's first responder. */
static bool is_focused(NSTextView *view) { return view.window && view.window.firstResponder == view; }

static bool is_plain(const pam_desktop_input_config *config)
{
    return config->purpose == PAM_DESKTOP_INPUT_PURPOSE_TEXT || config->purpose == PAM_DESKTOP_INPUT_PURPOSE_SEARCH;
}

/* State shared by the host, the delegate and the focus listener. */
@interface PABInputShared : NSObject {
  @public
    pam_desktop_node_id node_id;
    pam_desktop_input_config config;
    /* Set while the host itself changes the text or the selection. */
    bool updating;
    /* The single-line field, to recognise its field editor. */
    __weak NSTextField *line;
    __weak PABPamView *container;
    /* Size of the editor's text last reported. */
    pam_desktop_size content_size;
    PABEditorStyle *editor_style;
    /* The field was swapped (password shown or hidden) while focused: the
       next focus keeps the caret instead of `selectOnFocus`, like GTK. */
    bool keep_selection;
}
@end

@implementation PABInputShared
- (instancetype)init
{
    if ((self = [super init])) {
        config.font = (pam_desktop_font_spec){.family = {"", 0}, .size = 14.0f, .weight = 400, .features = {"", 0}};
        config.placeholder = (pam_desktop_str){"", 0};
        config.vertical = PAM_DESKTOP_VERTICAL_ALIGN_CENTER;
        config.editable = true;
        config.enabled = true;
        config.capitalization = PAM_DESKTOP_CAPITALIZATION_SENTENCES;
        config.spellcheck = true;
        pam_desktop_input_config copy;
        input_config_copy(&copy, &config);
        config = copy;
    }
    return self;
}

- (void)dealloc { input_config_clear(&config); }

/* Input events are handled on the next turn of the run loop: the core may
   answer by replacing the text (masks), which AppKit does not expect in the
   middle of the edit that is being reported. */
- (void)emit:(pam_desktop_input_event)input
{
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_INPUT};
    event.u.input.id = node_id;
    event.u.input.event = input;
    events_push_later(&event);
}

- (void)emitKind:(pam_desktop_input_event_kind)kind text:(nullable NSString *)text
{
    pam_desktop_input_event input = {.kind = kind};
    input.text = pab_str(text ?: @"");
    [self emit:input];
}

/* The text of the key press being handled, when it types something. */
- (nullable NSString *)typedText
{
    NSEvent *event = NSApp.currentEvent;
    if (!event || event.type != NSEventTypeKeyDown)
        return nil;
    if (event.modifierFlags & (NSEventModifierFlagCommand | NSEventModifierFlagControl))
        return nil;
    NSString *text = event.characters;
    if (!text || text.length == 0)
        return nil;
    __block bool types = true;
    [text enumerateSubstringsInRange:NSMakeRange(0, text.length)
                             options:NSStringEnumerationByComposedCharacterSequences
                          usingBlock:^(NSString *piece, NSRange range, NSRange enclosing, BOOL *stop) {
                            for (NSUInteger i = 0; i < piece.length; i++) {
                                unichar unit = [piece characterAtIndex:i];
                                /* char::is_control: Cc; F700–F8FF: AppKit's function keys. */
                                if (unit < 0x20 || (unit >= 0x7F && unit <= 0x9F) || (unit >= 0xF700 && unit <= 0xF8FF)) {
                                    types = false;
                                    *stop = YES;
                                }
                            }
                          }];
    return types ? text : nil;
}

/* The attributes text has in the control (font, color, spacing, alignment). */
- (NSMutableDictionary<NSAttributedStringKey, id> *)textAttributes:(const pam_desktop_color *_Nullable)color
{
    NSMutableDictionary<NSAttributedStringKey, id> *attributes = [NSMutableDictionary new];
    NSMutableParagraphStyle *style = [NSMutableParagraphStyle new];
    style.alignment = text_alignment(config.align);
    NSColor *fill = color ? ns_color(*color) : config.has_color ? ns_color(config.color) : NSColor.labelColor;
    attributes[NSFontAttributeName] = text_font(&config.font);
    attributes[NSForegroundColorAttributeName] = fill;
    attributes[NSParagraphStyleAttributeName] = style;
    if (config.letter_spacing != 0.0f)
        attributes[NSKernAttributeName] = @((double)config.letter_spacing);
    return attributes;
}

static void selection_of(NSText *text, uint32_t *start, uint32_t *end)
{
    NSRange range = text.selectedRange;
    *start = (uint32_t)range.location;
    *end = (uint32_t)(range.location + range.length);
}

/* The user edited the single-line field. */
- (void)lineChanged:(NSTextField *)field
{
    if (updating)
        return;
    NSText *editor = field.currentEditor;
    NSString *value = field.stringValue;
    bool composing = [editor isKindOfClass:NSTextView.class] && ((NSTextView *)editor).hasMarkedText;
    if (config.has_max_length && !composing) {
        /* The longest prefix of whole chars (code points) within the
           limit, in UTF-16 units. */
        NSUInteger kept_length = 0, limit = config.max_length, total = value.length;
        while (kept_length < total) {
            unichar unit = [value characterAtIndex:kept_length];
            NSUInteger width = unit >= 0xD800 && unit <= 0xDBFF && kept_length + 1 < total ? 2 : 1;
            if (kept_length + width > limit)
                break;
            kept_length += width;
        }
        if (kept_length != value.length) {
            NSString *kept = [value substringToIndex:kept_length];
            NSUInteger caret = MIN(editor ? editor.selectedRange.location : 0, kept.length);
            updating = true;
            field.stringValue = kept;
            editor.selectedRange = NSMakeRange(caret, 0);
            updating = false;
            value = kept;
        }
    }
    NSString *key = [self typedText];
    if (key)
        [self emitKind:PAM_DESKTOP_INPUT_KEY_PRESSED text:key];
    uint32_t length = (uint32_t)value.length, start = length, end = length;
    if (editor)
        selection_of(editor, &start, &end);
    pam_desktop_input_event input = {.kind = PAM_DESKTOP_INPUT_EDITED, .start = start, .end = end};
    input.text = pab_str(value);
    [self emit:input];
}

- (void)selectionChanged:(NSText *)text
{
    if (updating)
        return;
    pam_desktop_input_event input = {.kind = PAM_DESKTOP_INPUT_SELECTION_CHANGED, .text = {"", 0}};
    selection_of(text, &input.start, &input.end);
    [self emit:input];
}

/* The user edited the multi-line editor. */
- (void)areaChanged:(NSTextView *)view
{
    [self refreshArea:view focused:true];
    [self reportContentSize:view];
    if (updating)
        return;
    pam_desktop_input_event input = {.kind = PAM_DESKTOP_INPUT_EDITED};
    input.text = pab_str(view.string);
    selection_of(view, &input.start, &input.end);
    [self emit:input];
}

/* Size of the laid out text, for editors that grow with their content. */
- (void)reportContentSize:(NSTextView *)view
{
    NSLayoutManager *manager = view.layoutManager;
    NSTextContainer *text_container = view.textContainer;
    if (!manager || !text_container)
        return;
    [manager ensureLayoutForTextContainer:text_container];
    CGSize used = [manager usedRectForTextContainer:text_container].size;
    pam_desktop_size size = {(float)ceil(used.width), (float)ceil(used.height)};
    if (size.width != content_size.width || size.height != content_size.height) {
        content_size = size;
        pam_desktop_input_event input = {.kind = PAM_DESKTOP_INPUT_CONTENT_SIZE_CHANGED, .text = {"", 0}, .size = size};
        [self emit:input];
    }
}

/* A one-run block of the control's text. */
- (pam_desktop_text_run)run:(pam_desktop_str)text color:(const pam_desktop_color *_Nullable)color
{
    pam_desktop_text_run run = {.text = text, .font = config.font, .letter_spacing = config.letter_spacing};
    run.has_color = color != NULL;
    if (color)
        run.color = *color;
    return run;
}

/* NSTextView has no placeholder: the box paints it while the editor is
   empty. An editor that is not focused and whose text fits shows it the
   same way, painted like any text node; the text view stays, transparent,
   for focus and accessibility. */
- (void)refreshArea:(NSTextView *)view focused:(bool)focused
{
    PABPamView *box = container;
    if (!box)
        return;
    NSScrollView *scroll = view.enclosingScrollView;
    void (^show_view)(bool) = ^(bool shown) {
      scroll.alphaValue = shown ? 1.0 : 0.0;
    };
    NSString *value = view.string;
    pam_desktop_color hint = {128, 128, 128, 200}, chosen;
    pam_desktop_str text;
    const pam_desktop_color *color;
    if (value.length == 0) {
        if (placeholder_color(&config, &chosen))
            hint = chosen;
        text = config.placeholder;
        color = &hint;
    } else {
        text = pab_str(value);
        color = config.has_color ? &config.color : NULL;
    }
    if (text.len == 0 || (focused && value.length > 0)) {
        show_view(true);
        [box setText:NULL];
        return;
    }
    pam_desktop_text_run run = [self run:text color:color];
    pam_desktop_text_block block = {.runs = &run, .run_count = 1, .align = config.align,
                                    .line_height = config.has_line_height ? config.line_height : 0.0f,
                                    .antialiased = config.antialiased};
    if (value.length > 0) {
        if (!scroll)
            return;
        CGSize room = scroll.contentSize;
        float height = [[[PABParagraph alloc] initWithBlock:&block] measure:(float)room.width].height;
        if ((double)height > room.height + 0.5) {
            show_view(true);
            [box setText:NULL];
            return;
        }
        show_view(false);
    } else {
        show_view(true);
    }
    pam_desktop_text_content content = {.block = block, .insets = config.insets,
                                        .vertical = PAM_DESKTOP_VERTICAL_ALIGN_TOP, .is_inline = false};
    [box setText:&content];
}

- (void)pushKeyEvent:(NSEvent *)event window:(nullable NSWindow *)window
{
    pam_desktop_backend_event key = {.kind = PAM_DESKTOP_EVENT_KEY};
    key.u.key.window = [window isKindOfClass:PABWindow.class] ? [(PABWindow *)window windowId] : PAM_DESKTOP_MAIN_WINDOW;
    key.u.key.pressed = true;
    key.u.key.key = pab_str(key_name(event));
    key.u.key.modifiers = events_modifiers(event.modifierFlags);
    key.u.key.repeat = event.isARepeat;
    events_push_later(&key);
}

/* An editing command of the key bindings. Returns whether it was handled
   here instead of by the text view. */
- (bool)command:(NSTextView *)view selector:(SEL)selector multiline:(bool)multiline
{
    NSEvent *current = NSApp.currentEvent;
    bool shift = current && (current.modifierFlags & NSEventModifierFlagShift);
    if (selector == @selector(insertNewline:) || (!multiline && selector == @selector(insertNewlineIgnoringFieldEditor:))) {
        [self emitKind:PAM_DESKTOP_INPUT_KEY_PRESSED text:@"Enter"];
        bool submits = !multiline || (config.submit_on_enter && !shift);
        if (submits)
            [self emitKind:PAM_DESKTOP_INPUT_SUBMITTED text:nil];
        return submits;
    }
    if (selector == @selector(deleteBackward:)) {
        [self emitKind:PAM_DESKTOP_INPUT_KEY_PRESSED text:@"Backspace"];
        return false;
    }
    if (multiline && (selector == @selector(insertTab:) || selector == @selector(insertBacktab:))) {
        NSWindow *window = view.window;
        if (window) {
            if (selector == @selector(insertTab:))
                [window selectKeyViewFollowingView:view];
            else
                [window selectKeyViewPrecedingView:view];
        }
        return true;
    }
    if (selector == @selector(cancelOperation:) || selector == NSSelectorFromString(@"noop:")) {
        if (!current || current.type != NSEventTypeKeyDown)
            return false;
        [self pushKeyEvent:current window:view.window];
        return true;
    }
    return false;
}

/* Whether an edit of the editor fits in the maximum length. */
- (bool)allowsChange:(NSTextView *)view range:(NSRange)range replacement:(nullable NSString *)replacement
{
    if (!replacement)
        return true;
    NSUInteger inserted = replacement.length;
    NSUInteger total = view.string.length + inserted;
    bool fits = !config.has_max_length || inserted == 0 ||
                (total > range.length ? total - range.length : 0) <= (NSUInteger)config.max_length;
    if (fits && !updating && inserted > 0 && ![replacement isEqualToString:@"\n"]) {
        NSString *key = [self typedText];
        if (key)
            [self emitKind:PAM_DESKTOP_INPUT_KEY_PRESSED text:key];
    }
    return fits;
}

/* Caret, selection color and spelling of an editing text view. */
- (void)styleEditor:(NSTextView *)editor
{
    if (config.caret_hidden)
        editor.insertionPointColor = NSColor.clearColor;
    else if (config.has_caret_color)
        editor.insertionPointColor = ns_color(config.caret_color);
    if (config.has_selection_color)
        editor.selectedTextAttributes = @{NSBackgroundColorAttributeName : ns_color(config.selection_color)};
    editor.continuousSpellCheckingEnabled = config.spellcheck && is_plain(&config) && !config.secure;
    if (config.letter_spacing != 0.0f) {
        editor.typingAttributes = [self textAttributes:NULL];
        NSTextStorage *storage = editor.textStorage;
        if (storage)
            [storage addAttribute:NSKernAttributeName
                            value:@((double)config.letter_spacing)
                            range:NSMakeRange(0, storage.length)];
    }
}

/* Keyboard focus entered or left the single-line field. Returns false when
   the field has focus but its editor is not attached yet. */
- (bool)lineFocusChanged:(bool)focused
{
    NSTextField *field = line;
    if (!field)
        return true;
    if (focused) {
        NSText *current = field.currentEditor;
        if (![current isKindOfClass:NSTextView.class])
            return false;
        NSTextView *editor = (NSTextView *)current;
        PABEditorStyle *style = [PABEditorStyle new];
        style->caret = editor.insertionPointColor;
        style->selection = editor.selectedTextAttributes;
        style->spelling = editor.continuousSpellCheckingEnabled;
        editor_style = style;
        [self styleEditor:editor];
        bool keep = keep_selection;
        keep_selection = false;
        if (config.select_on_focus && !keep) {
            __weak NSTextField *weak_field = field;
            events_defer(^{
              NSTextField *target = weak_field;
              if (target && target.currentEditor)
                  [target selectText:nil];
            });
        }
    } else {
        PABEditorStyle *style = editor_style;
        editor_style = nil;
        NSWindow *window = field.window;
        if (!style || !window)
            return true;
        NSText *editor = [window fieldEditor:NO forObject:nil];
        if (![editor isKindOfClass:NSTextView.class])
            return true;
        NSTextView *view = (NSTextView *)editor;
        view.insertionPointColor = style->caret;
        view.selectedTextAttributes = style->selection;
        view.continuousSpellCheckingEnabled = style->spelling;
        [self restyleLine:field];
    }
    return true;
}

/* A field that is not being edited shows its value (or hint) as the node's
   own text, painted like any other text node. The field itself (focus,
   accessibility, the field editor while typing) stays, transparent. */
- (void)showLine:(NSTextField *)field
{
    PABPamView *box = container;
    if (!box)
        return;
    NSString *value = field.stringValue;
    if (config.secure || field.currentEditor) {
        field.alphaValue = 1.0;
        [box setText:NULL];
        return;
    }
    pam_desktop_color hint = {128, 128, 128, 200}, chosen;
    pam_desktop_str text;
    const pam_desktop_color *color;
    if (value.length == 0) {
        if (placeholder_color(&config, &chosen))
            hint = chosen;
        text = config.placeholder;
        color = &hint;
    } else {
        text = pab_str(value);
        color = config.has_color ? &config.color : NULL;
    }
    field.alphaValue = 0.0;
    if (text.len == 0) {
        [box setText:NULL];
        return;
    }
    pam_desktop_text_run run = [self run:text color:color];
    pam_desktop_text_content content = {
        .block = {.runs = &run, .run_count = 1, .align = config.align, .max_lines = 1,
                  .ellipsize = PAM_DESKTOP_ELLIPSIZE_CLIP,
                  .line_height = config.has_line_height ? config.line_height : 0.0f,
                  .antialiased = config.antialiased},
        .insets = config.insets,
        .vertical = config.vertical,
        .is_inline = false,
    };
    [box setText:&content];
}

/* Letter spacing of a field that is not being edited: its cell only draws
   it from an attributed value. */
- (void)restyleLine:(NSTextField *)field
{
    [self showLine:field];
    if (config.letter_spacing == 0.0f || field.currentEditor)
        return;
    NSAttributedString *value = [[NSAttributedString alloc] initWithString:field.stringValue
                                                                attributes:[self textAttributes:NULL]];
    updating = true;
    field.attributedStringValue = value;
    updating = false;
}
@end

@interface PABInputDelegate : NSObject <NSTextFieldDelegate, NSTextViewDelegate> {
  @public
    PABInputShared *shared;
}
@end

@implementation PABInputDelegate
/* Some text view of the application changed its selection: ours when it is
   the field editor of the single-line field. */
- (void)editorSelectionChanged:(NSNotification *)notification
{
    NSTextField *field = shared->line;
    NSText *editor = field.currentEditor;
    if (editor && notification.object == editor)
        [shared selectionChanged:editor];
}

- (void)controlTextDidChange:(NSNotification *)notification
{
    if ([notification.object isKindOfClass:NSTextField.class])
        [shared lineChanged:notification.object];
}

- (BOOL)control:(NSControl *)control textView:(NSTextView *)view doCommandBySelector:(SEL)selector
{
    return [shared command:view selector:selector multiline:false];
}

- (void)textDidChange:(NSNotification *)notification
{
    if ([notification.object isKindOfClass:NSTextView.class])
        [shared areaChanged:notification.object];
}

- (void)textViewDidChangeSelection:(NSNotification *)notification
{
    if ([notification.object isKindOfClass:NSTextView.class])
        [shared selectionChanged:notification.object];
}

- (BOOL)textView:(NSTextView *)view doCommandBySelector:(SEL)selector
{
    return [shared command:view selector:selector multiline:true];
}

- (BOOL)textView:(NSTextView *)view
    shouldChangeTextInRange:(NSRange)range
          replacementString:(NSString *)replacement
{
    return [shared allowsChange:view range:range replacement:replacement];
}
@end

static NSTextField *make_line(bool secure)
{
    NSTextField *field = secure ? [[NSSecureTextField alloc] initWithFrame:NSZeroRect]
                                : [[NSTextField alloc] initWithFrame:NSZeroRect];
    field.bezeled = NO;
    field.bordered = NO;
    field.drawsBackground = NO;
    field.focusRingType = NSFocusRingTypeNone;
    field.usesSingleLineMode = YES;
    field.lineBreakMode = NSLineBreakByClipping;
    NSCell *cell = field.cell;
    if (cell) {
        cell.scrollable = YES;
        cell.wraps = NO;
    }
    return field;
}

@implementation PABInputHost {
    /* One of the two controls. */
    NSTextField *line;
    NSScrollView *area_scroll;
    NSTextView *area;
    PABInputDelegate *delegate;
    PABInputShared *shared;
    bool secure;
    pam_desktop_size size;
}

- (instancetype)initWithId:(pam_desktop_node_id)nodeId
                 multiline:(bool)multiline
                 container:(PABPamView *)container
                    parent:(NSView *)parent
{
    if (!(self = [super init]))
        return nil;
    shared = [PABInputShared new];
    shared->node_id = nodeId;
    shared->container = container;
    delegate = [PABInputDelegate new];
    delegate->shared = shared;
    size = size_zero();
    if (multiline) {
        NSScrollView *scroll = [NSTextView scrollableTextView];
        NSTextView *view = [scroll.documentView isKindOfClass:NSTextView.class] ? scroll.documentView : nil;
        if (!view) {
            view = [[NSTextView alloc] initWithFrame:NSZeroRect];
            scroll.documentView = view;
        }
        scroll.drawsBackground = NO;
        scroll.borderType = NSNoBorder;
        scroll.hasVerticalScroller = YES;
        scroll.autohidesScrollers = YES;
        scroll.scrollerStyle = NSScrollerStyleOverlay;
        scroll.automaticallyAdjustsContentInsets = NO;
        scroll.focusRingType = NSFocusRingTypeNone;
        view.focusRingType = NSFocusRingTypeNone;
        view.drawsBackground = NO;
        view.richText = NO;
        view.importsGraphics = NO;
        view.allowsUndo = YES;
        view.usesFontPanel = NO;
        view.usesRuler = NO;
        view.textContainerInset = NSMakeSize(0.0, 0.0);
        view.textContainer.lineFragmentPadding = 0.0;
        view.delegate = delegate;
        [parent addSubview:scroll];
        area_scroll = scroll;
        area = view;
    } else {
        line = make_line(false);
        [parent addSubview:line];
    }
    [self attach:container];
    return self;
}

/* Connects the current control to the delegate and to focus changes. */
- (void)attach:(PABPamView *)container
{
    PABInputShared *state = shared;
    if (line) {
        shared->line = line;
        line.delegate = delegate;
        NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
        [center removeObserver:delegate name:NSTextViewDidChangeSelectionNotification object:nil];
        [center addObserver:delegate
                   selector:@selector(editorSelectionChanged:)
                       name:NSTextViewDidChangeSelectionNotification
                     object:nil];
        [container setFocusListener:^(bool focused) {
          if (![state lineFocusChanged:focused])
              events_defer(^{
                [state lineFocusChanged:true];
              });
        }];
    } else {
        __weak NSTextView *weak_view = area;
        [container setFocusListener:^(bool focused) {
          NSTextView *view = weak_view;
          if (view)
              [state refreshArea:view focused:focused];
          if (!focused || !state->config.select_on_focus)
              return;
          events_defer(^{
            [weak_view selectAll:nil];
          });
        }];
    }
}

- (NSView *)view { return line ?: (NSView *)area_scroll; }
- (NSView *)focusTarget { return line ?: (NSView *)area; }

- (void)focus
{
    NSView *target = [self focusTarget];
    NSWindow *window = target.window;
    if (!window || ![window makeFirstResponder:target])
        return;
    bool collapse = !shared->config.select_on_focus;
    NSText *editor = line.currentEditor;
    if (line && collapse && editor) {
        shared->updating = true;
        editor.selectedRange = NSMakeRange(editor.string.length, 0);
        shared->updating = false;
    }
}

/* Places the control inside the box, within padding and borders. */
- (void)layout:(pam_desktop_size)next
{
    size = next;
    pam_desktop_insets insets = shared->config.insets;
    pam_desktop_vertical_align vertical = shared->config.vertical;
    float width = fmaxf(next.width - insets_horizontal(insets), 0.0f);
    float available = fmaxf(next.height - insets_vertical(insets), 0.0f);
    if (line) {
        float line_height = text_line_height(text_font(&shared->config.font));
        NSCell *cell = line.cell;
        float natural = ceilf(fmaxf(cell ? (float)cell.cellSize.height : 0.0f, line_height));
        float height = fminf(natural, available);
        float top = insets.top;
        switch (vertical) {
        case PAM_DESKTOP_VERTICAL_ALIGN_TOP: break;
        case PAM_DESKTOP_VERTICAL_ALIGN_CENTER: top += floorf((available - height) / 2.0f); break;
        case PAM_DESKTOP_VERTICAL_ALIGN_BOTTOM: top += available - height; break;
        }
        line.frame = cg_rect((pam_desktop_rect){insets.left, top, width, height});
    } else {
        area_scroll.frame = cg_rect((pam_desktop_rect){insets.left, insets.top, width, available});
        [shared reportContentSize:area];
    }
}

- (void)configure:(const pam_desktop_input_config *)config container:(PABPamView *)container parent:(NSView *)parent
{
    input_config_clear(&shared->config);
    input_config_copy(&shared->config, config);
    [container setContextMenuHidden:config->context_menu_hidden];

    if (line && config->secure != secure) {
        NSTextField *field = line;
        NSString *value = field.stringValue;
        NSText *editor = field.currentEditor;
        bool had_selection = editor != nil;
        NSRange range = editor ? editor.selectedRange : NSMakeRange(0, 0);
        NSTextField *replacement = make_line(config->secure);
        replacement.stringValue = value;
        [parent addSubview:replacement];
        [field removeFromSuperview];
        line = replacement;
        secure = config->secure;
        [self attach:container];
        if (had_selection) {
            shared->keep_selection = true;
            [self focus];
            bool (^restore)(NSTextField *) = ^bool(NSTextField *target) {
              NSText *current = target.currentEditor;
              if (!current)
                  return false;
              NSUInteger length = current.string.length;
              NSUInteger start = MIN(range.location, length);
              NSUInteger end = MIN(range.location + range.length, length);
              current.selectedRange = NSMakeRange(start, end - start);
              return true;
            };
            if (restore(replacement)) {
                __weak NSTextField *weak_field = replacement;
                events_defer(^{
                  NSTextField *target = weak_field;
                  if (target)
                      restore(target);
                });
            } else {
                shared->keep_selection = false;
            }
        }
    }

    NSFont *font = text_font(&config->font);
    NSColor *color = config->has_color ? ns_color(config->color) : NSColor.labelColor;
    bool plain = is_plain(config);
    if (line) {
        NSTextField *field = line;
        field.font = font;
        field.textColor = color;
        field.alignment = text_alignment(config->align);
        field.editable = config->editable;
        field.selectable = YES;
        field.enabled = config->enabled;
        if (@available(macOS 10.15, *))
            field.automaticTextCompletionEnabled = plain && !config->secure;
        if (config->placeholder.len == 0) {
            field.placeholderAttributedString = nil;
        } else {
            pam_desktop_color hint;
            bool has_hint = placeholder_color(config, &hint);
            if (!has_hint)
                hint = (pam_desktop_color){128, 128, 128, 200};
            NSMutableDictionary<NSAttributedStringKey, id> *attributes = [shared textAttributes:&hint];
            if (!has_hint)
                attributes[NSForegroundColorAttributeName] = NSColor.placeholderTextColor;
            field.placeholderAttributedString =
                [[NSAttributedString alloc] initWithString:ns_string(config->placeholder) attributes:attributes];
        }
        if ([field.currentEditor isKindOfClass:NSTextView.class])
            [shared styleEditor:(NSTextView *)field.currentEditor];
        [shared restyleLine:field];
    } else {
        NSTextView *view = area;
        view.font = font;
        view.textColor = color;
        view.alignment = text_alignment(config->align);
        view.editable = config->editable && config->enabled;
        view.selectable = config->enabled;
        view.automaticSpellingCorrectionEnabled = config->spellcheck && plain;
        view.automaticTextReplacementEnabled = plain;
        view.automaticQuoteSubstitutionEnabled = plain;
        view.automaticDashSubstitutionEnabled = plain;
        view.insertionPointColor = color;
        view.typingAttributes = [shared textAttributes:NULL];
        if (!config->has_selection_color)
            view.selectedTextAttributes = @{NSBackgroundColorAttributeName : NSColor.selectedTextBackgroundColor};
        [shared styleEditor:view];
        [shared refreshArea:view focused:is_focused(view)];
    }
    [self layout:size];
}

- (void)setText:(pam_desktop_str)value selection:(const uint32_t *)selection
{
    shared->updating = true;
    NSString *text = ns_string(value);
    NSUInteger length = text.length;
    NSRange range = NSMakeRange(length, 0);
    if (selection) {
        NSUInteger start = MIN((NSUInteger)selection[0], length);
        NSUInteger end = MIN((NSUInteger)selection[1], length);
        range = NSMakeRange(start, end > start ? end - start : 0);
    }
    if (line) {
        NSTextField *field = line;
        if (![field.stringValue isEqualToString:text])
            field.stringValue = text;
        NSText *editor = field.currentEditor;
        if (editor) {
            editor.selectedRange = range;
            if ([editor isKindOfClass:NSTextView.class])
                [shared styleEditor:(NSTextView *)editor];
        } else {
            [shared restyleLine:field];
        }
    } else {
        NSTextView *view = area;
        if (![view.string isEqualToString:text]) {
            view.string = text;
            view.typingAttributes = [shared textAttributes:NULL];
        }
        view.selectedRange = range;
        [shared refreshArea:view focused:is_focused(view)];
        [shared reportContentSize:view];
    }
    shared->updating = false;
}

- (void)setSelectionStart:(uint32_t)start end:(uint32_t)end
{
    NSText *editor = line ? line.currentEditor : area;
    if (!editor)
        return;
    NSUInteger length = editor.string.length;
    NSUInteger from = MIN((NSUInteger)start, length), to = MIN((NSUInteger)end, length);
    shared->updating = true;
    editor.selectedRange = NSMakeRange(from, to > from ? to - from : 0);
    shared->updating = false;
}

/* Detaches the control from the node's view and from its observers. */
- (void)destroy
{
    [NSNotificationCenter.defaultCenter removeObserver:delegate];
    if (line)
        line.delegate = nil;
    else
        area.delegate = nil;
    [shared->container setFocusListener:nil];
    [[self view] removeFromSuperview];
}
@end
