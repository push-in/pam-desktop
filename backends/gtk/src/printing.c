/* Native GTK printer dialog and Cairo/Pango document rendering. Port of
   crates/pam-desktop-gtk/src/printing.rs. */
#include "gtk_backend.h"

#include <string.h>

static bool ACTIVE;

typedef struct {
    int refs;
    pam_desktop_print_done done; /* NULL once called */
    void *context;
    /* An owned copy of the document. */
    pam_desktop_print_page *pages;
    size_t page_count;
} Job;

static void job_unref(gpointer data)
{
    Job *job = data;
    if (--job->refs > 0)
        return;
    for (size_t p = 0; p < job->page_count; p++) {
        pam_desktop_print_block *blocks = (pam_desktop_print_block *)job->pages[p].blocks;
        for (size_t b = 0; b < job->pages[p].block_count; b++)
            pgtk_str_clear(&blocks[b].text);
        g_free(blocks);
    }
    g_free(job->pages);
    g_free(job);
}

static void job_closure_unref(gpointer data, GClosure *closure) { job_unref(data); }

static void finish(Job *job, pam_desktop_print_status status, const char *error)
{
    pam_desktop_print_done done = job->done;
    if (!done)
        return;
    job->done = NULL;
    ACTIVE = false;
    done(job->context, status, pgtk_str_from(error ? error : ""));
}

static void draw_page(GtkPrintOperation *operation, GtkPrintContext *context, int index, gpointer data)
{
    Job *job = data;
    if (index < 0 || (size_t)index >= job->page_count)
        return;
    const pam_desktop_print_page *page = &job->pages[index];
    cairo_t *cairo = gtk_print_context_get_cairo_context(context);
    for (size_t b = 0; b < page->block_count; b++) {
        const pam_desktop_print_block *block = &page->blocks[b];
        PangoLayout *layout = gtk_print_context_create_pango_layout(context);
        PangoFontDescription *font = pango_font_description_from_string("Monospace");
        pango_font_description_set_absolute_size(font, block->size * (double)PANGO_SCALE);
        pango_font_description_set_weight(font, block->bold ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL);
        pango_layout_set_font_description(layout, font);
        pango_font_description_free(font);
        pango_layout_set_text(layout, block->text.ptr, (int)block->text.len);
        pango_layout_set_width(layout, pgtk_f64_to_i32(block->width * (double)PANGO_SCALE));
        pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
        pango_layout_set_alignment(layout, block->align == 2   ? PANGO_ALIGN_CENTER
                                           : block->align == 3 ? PANGO_ALIGN_RIGHT
                                                               : PANGO_ALIGN_LEFT);
        if (cairo_status(cairo) != CAIRO_STATUS_SUCCESS) {
            g_object_unref(layout);
            continue;
        }
        cairo_save(cairo);
        cairo_rectangle(cairo, block->x, block->y, block->width, block->height);
        cairo_clip(cairo);
        cairo_set_source_rgb(cairo, 0.0, 0.0, 0.0);
        cairo_move_to(cairo, block->x, block->y);
        pango_cairo_show_layout(cairo, layout);
        cairo_restore(cairo);
        g_object_unref(layout);
    }
}

static void print_done(GtkPrintOperation *operation, GtkPrintOperationResult result, gpointer data)
{
    Job *job = data;
    if (result == GTK_PRINT_OPERATION_RESULT_IN_PROGRESS)
        return;
    if (result == GTK_PRINT_OPERATION_RESULT_APPLY) {
        finish(job, PAM_DESKTOP_PRINT_ACCEPTED, NULL);
    } else if (result == GTK_PRINT_OPERATION_RESULT_CANCEL) {
        finish(job, PAM_DESKTOP_PRINT_CANCELLED, NULL);
    } else {
        GError *error = NULL;
        gtk_print_operation_get_error(operation, &error);
        finish(job, PAM_DESKTOP_PRINT_FAILED, error ? error->message : "Native printing failed");
        if (error)
            g_error_free(error);
    }
}

void pgtk_print(GtkWindow *parent, const pam_desktop_print_document *document, pam_desktop_print_done done,
                void *context)
{
    if (ACTIVE) {
        done(context, PAM_DESKTOP_PRINT_FAILED, pgtk_str_from("A print dialog is already open"));
        return;
    }
    ACTIVE = true;
    Job *job = g_new0(Job, 1);
    job->refs = 1;
    job->done = done;
    job->context = context;
    job->page_count = document->page_count;
    job->pages = g_new0(pam_desktop_print_page, document->page_count + 1);
    for (size_t p = 0; p < document->page_count; p++) {
        size_t count = document->pages[p].block_count;
        pam_desktop_print_block *blocks = g_new0(pam_desktop_print_block, count + 1);
        for (size_t b = 0; b < count; b++) {
            blocks[b] = document->pages[p].blocks[b];
            blocks[b].text = pgtk_str_dup(document->pages[p].blocks[b].text);
        }
        job->pages[p].blocks = blocks;
        job->pages[p].block_count = count;
    }
    GtkPrintOperation *operation = gtk_print_operation_new();
    gtk_print_operation_set_job_name(operation, document->title.ptr);
    gtk_print_operation_set_n_pages(operation, (int)document->page_count);
    gtk_print_operation_set_unit(operation, GTK_UNIT_POINTS);
    gtk_print_operation_set_use_full_page(operation, TRUE);
    gtk_print_operation_set_allow_async(operation, TRUE);
    GtkPageSetup *setup = gtk_page_setup_new();
    GtkPaperSize *paper =
        gtk_paper_size_new_custom("pam-document", "PAM Document", document->width, document->height, GTK_UNIT_POINTS);
    gtk_page_setup_set_paper_size(setup, paper);
    gtk_paper_size_free(paper);
    gtk_page_setup_set_top_margin(setup, 0.0, GTK_UNIT_POINTS);
    gtk_page_setup_set_bottom_margin(setup, 0.0, GTK_UNIT_POINTS);
    gtk_page_setup_set_left_margin(setup, 0.0, GTK_UNIT_POINTS);
    gtk_page_setup_set_right_margin(setup, 0.0, GTK_UNIT_POINTS);
    gtk_print_operation_set_default_page_setup(operation, setup);
    g_object_unref(setup);
    job->refs += 2;
    g_signal_connect_data(operation, "draw-page", G_CALLBACK(draw_page), job, job_closure_unref, 0);
    g_signal_connect_data(operation, "done", G_CALLBACK(print_done), job, job_closure_unref, 0);
    GError *error = NULL;
    GtkPrintOperationResult result =
        gtk_print_operation_run(operation, GTK_PRINT_OPERATION_ACTION_PRINT_DIALOG, parent, &error);
    if (error) {
        finish(job, PAM_DESKTOP_PRINT_FAILED, error->message);
        g_error_free(error);
    } else if (result == GTK_PRINT_OPERATION_RESULT_APPLY) {
        finish(job, PAM_DESKTOP_PRINT_ACCEPTED, NULL);
    } else if (result == GTK_PRINT_OPERATION_RESULT_CANCEL) {
        finish(job, PAM_DESKTOP_PRINT_CANCELLED, NULL);
    } else if (result != GTK_PRINT_OPERATION_RESULT_IN_PROGRESS) {
        finish(job, PAM_DESKTOP_PRINT_FAILED, "Native printing failed");
    }
    g_object_unref(operation);
    job_unref(job);
}
