/* printing.rs: bounded text documents printed through NSPrintOperation, one
 * page after the other in a flipped view. */
#import "printing.h"
#import "text.h"

#include <objc/message.h>

static bool ACTIVE;

/* An owned copy of the document. */
typedef struct print_copy {
    double width, height;
    size_t page_count;
    pam_desktop_print_page *pages;
} print_copy;

@interface PABPrintView : NSView {
  @public
    print_copy document;
}
@end

@implementation PABPrintView
- (void)dealloc
{
    for (size_t i = 0; i < document.page_count; i++) {
        for (size_t b = 0; b < document.pages[i].block_count; b++)
            free((void *)document.pages[i].blocks[b].text.ptr);
        free((void *)document.pages[i].blocks);
    }
    free(document.pages);
}

- (BOOL)isFlipped { return YES; }

- (BOOL)knowsPageRange:(NSRangePointer)range
{
    if (!range)
        return NO;
    *range = NSMakeRange(1, document.page_count);
    return YES;
}

- (NSRect)rectForPage:(NSInteger)page
{
    return NSMakeRect(0.0, (double)((page < 1 ? 1 : page) - 1) * document.height, document.width, document.height);
}

- (void)drawRect:(NSRect)dirty
{
    NSGraphicsContext *graphics = NSGraphicsContext.currentContext;
    if (!graphics)
        return;
    /* The print preview draws through an NSProxy that forwards CGContext
       without declaring it: the message is sent unchecked. */
    CGContextRef context = ((CGContextRef(*)(id, SEL))objc_msgSend)(graphics, @selector(CGContext));
    if (!context)
        return;
    size_t first = pab_usize(fmax(floor(dirty.origin.y / document.height), 0.0));
    size_t last = pab_usize(fmax(ceil((dirty.origin.y + dirty.size.height) / document.height), 0.0));
    if (last > document.page_count)
        last = document.page_count;
    for (size_t index = first; index < last; index++) {
        const pam_desktop_print_page *page = &document.pages[index];
        for (size_t b = 0; b < page->block_count; b++) {
            const pam_desktop_print_block *block = &page->blocks[b];
            pam_desktop_text_run run = {
                .text = block->text,
                .font = {.family = {"Menlo", 5}, .size = (float)block->size, .weight = block->bold ? 700 : 400,
                         .features = {"", 0}},
                .has_color = true,
                .color = {0, 0, 0, 255},
            };
            pam_desktop_text_block text = {
                .runs = &run,
                .run_count = 1,
                .align = block->align == 2   ? PAM_DESKTOP_TEXT_ALIGN_CENTER
                         : block->align == 3 ? PAM_DESKTOP_TEXT_ALIGN_END
                                             : PAM_DESKTOP_TEXT_ALIGN_START,
            };
            PABParagraph *paragraph = [[PABParagraph alloc] initWithBlock:&text];
            double y = block->y + (double)index * document.height;
            CGContextSaveGState(context);
            CGContextClipToRect(context, CGRectMake(block->x, y, block->width, block->height));
            [paragraph drawPrinted:context origin:CGPointMake(block->x, y) wrap:(float)block->width];
            CGContextRestoreGState(context);
        }
    }
}
@end

static void finish(pam_desktop_print_done done, void *context, pam_desktop_print_status status, const char *error)
{
    done(context, status, (pam_desktop_str){error, strlen(error)});
}

void printing_print(const pam_desktop_print_document *document, pam_desktop_print_done done, void *context)
{
    if (!NSThread.isMainThread) {
        finish(done, context, PAM_DESKTOP_PRINT_FAILED, "Printing requires AppKit's main thread");
        return;
    }
    if (ACTIVE) {
        finish(done, context, PAM_DESKTOP_PRINT_FAILED, "A print dialog is already open");
        return;
    }
    ACTIVE = true;
    NSPrintInfo *info = [NSPrintInfo new];
    info.paperSize = NSMakeSize(document->width, document->height);
    info.leftMargin = 0.0;
    info.rightMargin = 0.0;
    info.topMargin = 0.0;
    info.bottomMargin = 0.0;
    info.horizontallyCentered = NO;
    info.verticallyCentered = NO;
    NSString *title = ns_string(document->title);
    NSRect frame = NSMakeRect(0, 0, document->width, document->height * (double)document->page_count);
    PABPrintView *view = [[PABPrintView alloc] initWithFrame:frame];
    print_copy *copy = &view->document;
    copy->width = document->width;
    copy->height = document->height;
    copy->page_count = document->page_count;
    copy->pages = calloc(document->page_count + 1, sizeof *copy->pages);
    for (size_t i = 0; i < document->page_count; i++) {
        size_t count = document->pages[i].block_count;
        pam_desktop_print_block *blocks = calloc(count + 1, sizeof *blocks);
        for (size_t b = 0; b < count; b++) {
            blocks[b] = document->pages[i].blocks[b];
            char *text = malloc(blocks[b].text.len + 1);
            if (blocks[b].text.len)
                memcpy(text, blocks[b].text.ptr, blocks[b].text.len);
            text[blocks[b].text.len] = 0;
            blocks[b].text.ptr = text;
        }
        copy->pages[i] = (pam_desktop_print_page){blocks, count};
    }
    NSPrintOperation *operation = [NSPrintOperation printOperationWithView:view printInfo:info];
    operation.jobTitle = title;
    operation.showsPrintPanel = YES;
    operation.showsProgressPanel = YES;
    BOOL accepted = [operation runOperation];
    ACTIVE = false;
    finish(done, context, accepted ? PAM_DESKTOP_PRINT_ACCEPTED : PAM_DESKTOP_PRINT_CANCELLED, "");
}
