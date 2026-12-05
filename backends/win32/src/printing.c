/* printing.rs: system print dialog followed by bounded GDI spooling off the
 * UI thread. */
#include "w32.h"

#include <commdlg.h>

static volatile LONG active;

/* The document, owned by the spooling thread. */
typedef struct print_job {
    HDC dc;
    size_t from, to;
    pam_desktop_print_document document;
    pam_desktop_print_done done;
    void *context;
} print_job;

static pam_desktop_str str_copy(pam_desktop_str text)
{
    char *bytes = malloc(text.len + 1);
    if (text.len)
        memcpy(bytes, text.ptr, text.len);
    bytes[text.len] = 0;
    return (pam_desktop_str){bytes, text.len};
}

static void document_copy(pam_desktop_print_document *out, const pam_desktop_print_document *in)
{
    *out = *in;
    out->title = str_copy(in->title);
    pam_desktop_print_page *pages = calloc(in->page_count ? in->page_count : 1, sizeof *pages);
    for (size_t p = 0; p < in->page_count; p++) {
        pam_desktop_print_block *blocks =
            calloc(in->pages[p].block_count ? in->pages[p].block_count : 1, sizeof *blocks);
        for (size_t b = 0; b < in->pages[p].block_count; b++) {
            blocks[b] = in->pages[p].blocks[b];
            blocks[b].text = str_copy(in->pages[p].blocks[b].text);
        }
        pages[p].blocks = blocks;
        pages[p].block_count = in->pages[p].block_count;
    }
    out->pages = pages;
}

static void document_free(pam_desktop_print_document *document)
{
    for (size_t p = 0; p < document->page_count; p++) {
        for (size_t b = 0; b < document->pages[p].block_count; b++)
            free((char *)document->pages[p].blocks[b].text.ptr);
        free((void *)document->pages[p].blocks);
    }
    free((void *)document->pages);
    free((char *)document->title.ptr);
}

static void fail(pam_desktop_print_done done, void *context, const char *message)
{
    done(context, PAM_DESKTOP_PRINT_FAILED, str_from(message));
}

static int16_t sat_i16(double v)
{
    if (v != v)
        return 0;
    if (v >= 32767.0)
        return 32767;
    if (v <= -32768.0)
        return -32768;
    return (int16_t)v;
}

/* 1: a printer was chosen (*dc, *from, *to set); 0: cancelled; -1: failed
   (`error` holds the message). */
static int choose_printer(HWND parent, const pam_desktop_print_document *document, HDC *dc, size_t *from,
                          size_t *to, char *error, size_t error_size)
{
    PRINTDLGW dialog;
    memset(&dialog, 0, sizeof dialog);
    dialog.lStructSize = sizeof dialog;
    dialog.hwndOwner = parent;
    dialog.Flags = PD_RETURNDEFAULT;
    /* Fetch the driver's complete DEVMODE, including private fields, before
       requesting the document's paper size. The user can still choose a printer. */
    PrintDlgW(&dialog);
    if (dialog.hDevMode) {
        DEVMODEW *mode = GlobalLock(dialog.hDevMode);
        if (mode) {
            mode->dmFields |= DM_PAPERSIZE | DM_PAPERWIDTH | DM_PAPERLENGTH;
            mode->dmPaperSize = DMPAPER_USER;
            mode->dmPaperWidth = sat_i16(round(document->width * 254.0 / 72.0));
            mode->dmPaperLength = sat_i16(round(document->height * 254.0 / 72.0));
            GlobalUnlock(dialog.hDevMode);
        }
    }
    dialog.Flags = PD_RETURNDC | PD_NOSELECTION | PD_USEDEVMODECOPIESANDCOLLATE;
    dialog.nMinPage = 1;
    dialog.nMaxPage = (WORD)document->page_count;
    dialog.nFromPage = 1;
    dialog.nToPage = dialog.nMaxPage;
    dialog.nCopies = 1;
    bool accepted = PrintDlgW(&dialog) != 0;
    DWORD code = accepted ? 0 : CommDlgExtendedError();
    if (dialog.hDevMode)
        GlobalFree(dialog.hDevMode);
    if (dialog.hDevNames)
        GlobalFree(dialog.hDevNames);
    if (!accepted) {
        if (dialog.hDC)
            DeleteDC(dialog.hDC);
        if (!code)
            return 0;
        /* A machine without any printer (Windows has already told the user):
           say so instead of a bare CommDlgExtendedError code. */
        if (code == PDERR_NODEFAULTPRN || code == PDERR_NODEVICES)
            snprintf(error, error_size, "No printer is installed (%lu)", (unsigned long)code);
        else
            snprintf(error, error_size, "Native printer dialog failed (%lu)", (unsigned long)code);
        return -1;
    }
    if (!dialog.hDC) {
        snprintf(error, error_size, "The printer returned no device context");
        return -1;
    }
    size_t first = 0, last = document->page_count;
    if (dialog.Flags & PD_PAGENUMS) {
        first = dialog.nFromPage ? (size_t)dialog.nFromPage - 1 : 0;
        last = dialog.nToPage;
    }
    *dc = dialog.hDC;
    *from = first < document->page_count ? first : document->page_count;
    *to = last < document->page_count ? last : document->page_count;
    return 1;
}

/* NULL on success, else the error. */
static const char *spool(HDC dc, const pam_desktop_print_document *document, size_t from, size_t to)
{
    WCHAR *title = wide_n(document->title.ptr, document->title.len);
    DOCINFOW info;
    memset(&info, 0, sizeof info);
    info.cbSize = sizeof info;
    info.lpszDocName = title;
    int started = StartDocW(dc, &info);
    free(title);
    if (started <= 0)
        return "The printer could not start the document";
    double sx = GetDeviceCaps(dc, LOGPIXELSX) / 72.0;
    double sy = GetDeviceCaps(dc, LOGPIXELSY) / 72.0;
    int ox = GetDeviceCaps(dc, PHYSICALOFFSETX);
    int oy = GetDeviceCaps(dc, PHYSICALOFFSETY);
    bool failed = false;
    for (size_t p = from; p < to && !failed; p++) {
        const pam_desktop_print_page *page = &document->pages[p];
        if (StartPage(dc) <= 0) {
            failed = true;
            break;
        }
        SetBkMode(dc, TRANSPARENT);
        for (size_t b = 0; b < page->block_count; b++) {
            const pam_desktop_print_block *block = &page->blocks[b];
            HFONT font = CreateFontW(-sat_i32_d(round(block->size * sy)), 0, 0, 0, block->bold ? 700 : 400, 0, 0, 0,
                                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                                     FIXED_PITCH, L"Consolas");
            if (!font) {
                failed = true;
                break;
            }
            HGDIOBJ previous = SelectObject(dc, font);
            RECT r = {sat_i32_d(round(block->x * sx)) - ox, sat_i32_d(round(block->y * sy)) - oy,
                      sat_i32_d(round((block->x + block->width) * sx)) - ox,
                      sat_i32_d(round((block->y + block->height) * sy)) - oy};
            WCHAR *text = wide_n(block->text.ptr, block->text.len);
            UINT alignment = block->align == 2 ? DT_CENTER : block->align == 3 ? DT_RIGHT : DT_LEFT;
            int drawn = DrawTextW(dc, text, (int)wcslen(text), &r, alignment | DT_WORDBREAK | DT_NOPREFIX);
            free(text);
            SelectObject(dc, previous);
            DeleteObject(font);
            if (!drawn && block->text.len) {
                failed = true;
                break;
            }
        }
        if (failed || EndPage(dc) <= 0)
            failed = true;
    }
    if (failed) {
        AbortDoc(dc);
        return "The printer could not render a page";
    }
    if (EndDoc(dc) <= 0) {
        AbortDoc(dc);
        return "The printer did not accept the completed job";
    }
    return NULL;
}

/* A printer DC may be used on another thread when exclusively owned. Driver
   calls can block: no app UI or scene borrow is held here. */
static DWORD WINAPI spool_thread(void *parameter)
{
    print_job *job = parameter;
    const char *error = spool(job->dc, &job->document, job->from, job->to);
    DeleteDC(job->dc);
    InterlockedExchange(&active, 0);
    if (error)
        fail(job->done, job->context, error);
    else
        job->done(job->context, PAM_DESKTOP_PRINT_ACCEPTED, (pam_desktop_str){NULL, 0});
    document_free(&job->document);
    free(job);
    return 0;
}

void printing_print(HWND parent, const pam_desktop_print_document *document, pam_desktop_print_done done,
                    void *context)
{
    if (InterlockedExchange(&active, 1)) {
        fail(done, context, "A print job is already active");
        return;
    }
    HDC dc = NULL;
    size_t from = 0, to = 0;
    char error[128];
    int chosen = choose_printer(parent, document, &dc, &from, &to, error, sizeof error);
    if (chosen <= 0) {
        InterlockedExchange(&active, 0);
        if (chosen == 0)
            done(context, PAM_DESKTOP_PRINT_CANCELLED, (pam_desktop_str){NULL, 0});
        else
            fail(done, context, error);
        return;
    }
    print_job *job = calloc(1, sizeof *job);
    job->dc = dc;
    job->from = from;
    job->to = to;
    job->done = done;
    job->context = context;
    document_copy(&job->document, document);
    HANDLE thread = CreateThread(NULL, 0, spool_thread, job, 0, NULL);
    if (thread) {
        CloseHandle(thread);
        return;
    }
    /* Rust's thread::spawn panics here; the job is spooled on this thread. */
    spool_thread(job);
}
