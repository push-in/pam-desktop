/* Tests of the modules ported after aaa, fonts and glyphs. */
#define PGTK_MORE_TESTS(X)                                         \
    X(backend_pictures_shrink_and_drawings_take_the_shown_size)    \
    X(backend_without_a_gpu_gtk_skips_software_gl_and_vulkan)      \
    X(webview_messages_need_the_bridge_token)
#define PGTK_MORE_GTK_TESTS(X) X(text_tracked_labels_fit_their_measured_width)
