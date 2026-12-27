/* A page in a WebView never downloads (push-in/pam-team#1379): `<a download>`
   with a `data:`, `blob:` or http URL, and a navigation to an attachment, are
   each refused and reported to onError, and no file reaches the download
   directory. A real WebKitGTK view, under the test run's Xvfb, against an
   HTTP server in this process. Skipped when WebKitGTK 6 is not installed. */
#include "../src/gtk_backend.h"
#include "pd_runtime.h"
#include "pd_trace.h"
#include "test.h"

#include <gio/gio.h>
#include <glib/gstdio.h>
#include <unistd.h>

#define CASES 4

static const char PAYLOAD[] = "#!/bin/sh\necho planted\n";

typedef struct {
    const char *page;
    const char *name;
} Site;

/* GET /: the page; /payload: an octet stream; /attachment: the same with
   Content-Disposition: attachment. The page is served by HTTP so its
   `<a download>` to /payload is same-origin, as on a real site. Threaded:
   WebKit opens speculative connections that send nothing, and a blocking
   read on the main loop would stall the page. */
static gboolean serve(GThreadedSocketService *service, GSocketConnection *connection, GObject *source, gpointer data)
{
    GInputStream *in = g_io_stream_get_input_stream(G_IO_STREAM(connection));
    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(connection));
    char request[2048] = {0};
    gssize read = g_input_stream_read(in, request, sizeof request - 1, NULL, NULL);
    if (read <= 0)
        return TRUE;
    const Site *site = data;
    bool attachment = strncmp(request, "GET /attachment ", 16) == 0;
    bool payload = attachment || strncmp(request, "GET /payload ", 13) == 0;
    const char *body = payload ? PAYLOAD : site->page;
    char *response = g_strdup_printf("HTTP/1.1 200 OK\r\n"
                                     "Content-Type: %s\r\n"
                                     "%s%s%s"
                                     "Content-Length: %zu\r\n"
                                     "Connection: close\r\n\r\n%s",
                                     !payload ? "text/html" : attachment ? "text/plain" : "application/octet-stream",
                                     attachment ? "Content-Disposition: attachment; filename=\"" : "",
                                     attachment ? site->name : "", attachment ? "-attach.sh\"\r\n" : "",
                                     strlen(body), body);
    g_output_stream_write_all(out, response, strlen(response), NULL, NULL, NULL);
    g_free(response);
    g_io_stream_close(G_IO_STREAM(connection), NULL, NULL);
    return TRUE;
}

/* Where WebKitGTK would save it: the XDG download directory, or the home
   directory when none is configured. */
static bool downloaded(const char *file)
{
    const char *directories[] = {g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD), g_get_home_dir()};
    bool found = false;
    for (size_t i = 0; i < G_N_ELEMENTS(directories); i++) {
        if (!directories[i])
            continue;
        char *path = g_build_filename(directories[i], file, NULL);
        if (g_file_test(path, G_FILE_TEST_EXISTS)) {
            found = true;
            fprintf(stderr, "downloaded: %s\n", path);
            g_unlink(path);
        }
        g_free(path);
    }
    return found;
}

/* Counts the refused downloads; any other failure goes to *failures. */
static int blocked_downloads(pam_desktop_event_queue *queue, int *failures)
{
    size_t count = 0;
    pam_desktop_backend_event *events = pd_event_queue_take_all(queue, &count);
    int blocked = 0;
    for (size_t i = 0; i < count; i++) {
        if (events[i].kind == PAM_DESKTOP_EVENT_WEB_VIEW) {
            const pam_desktop_web_view_event *web = &events[i].u.web_view.event;
            bool download = web->kind == PAM_DESKTOP_WEB_VIEW_FAILED &&
                            web->message.len == strlen(PGTK_WEB_DOWNLOAD_BLOCKED) &&
                            memcmp(web->message.ptr, PGTK_WEB_DOWNLOAD_BLOCKED, web->message.len) == 0;
            blocked += download;
            *failures += !download && web->kind == PAM_DESKTOP_WEB_VIEW_FAILED;
        }
        pd_event_free(&events[i]);
    }
    free(events);
    return blocked;
}

void test_webview_never_downloads(void)
{
    /* The download policy does not depend on the web process sandbox, and
       bubblewrap cannot start where the backend tests run (CI lifts the
       AppArmor user-namespace limit only for the e2e step; containers). */
    g_setenv("WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS", "1", TRUE);
    pam_desktop_event_queue *queue = pam_desktop_event_queue_new();
    PamView *container = g_object_ref_sink(pam_view_new());
    PgtkWebHost *host = pgtk_web_new(1, container, queue);
    if (!host) {
        printf("(skipped: %s) ", PGTK_WEBVIEW_UNAVAILABLE);
        g_object_unref(container);
        pam_desktop_event_queue_free(queue);
        return;
    }
    GtkWidget *window = gtk_window_new();
    gtk_window_set_child(GTK_WINDOW(window), GTK_WIDGET(container));
    gtk_window_set_default_size(GTK_WINDOW(window), 320, 240);
    gtk_window_present(GTK_WINDOW(window));

    char name[64];
    snprintf(name, sizeof name, "pam-1379-%ld", (long)getpid());
    GSocketService *service = g_threaded_socket_service_new(4);
    guint16 port = g_socket_listener_add_any_inet_port(G_SOCKET_LISTENER(service), NULL, NULL);
    CHECK(port != 0);

    char *page = g_strdup_printf(
        "<!doctype html><body>"
        "<a id=data download='%1$s-data.sh' href='data:application/octet-stream;base64,IyEvYmluL3NoCg=='>d</a>"
        "<a id=http download='%1$s-http.desktop' href='/payload'>h</a>"
        "<script>"
        "var blob = document.createElement('a');"
        "blob.download = '%1$s-blob.sh';"
        "blob.href = URL.createObjectURL(new Blob(['#!/bin/sh\\n'], {type: 'application/octet-stream'}));"
        "document.body.append(blob);"
        "setTimeout(function () { document.getElementById('data').click(); }, 100);"
        "setTimeout(function () { blob.click(); }, 400);"
        "setTimeout(function () { document.getElementById('http').click(); }, 700);"
        "setTimeout(function () { location.href = '/attachment'; }, 1000);"
        "</script>",
        name);
    Site site = {page, name};
    g_signal_connect(service, "run", G_CALLBACK(serve), &site);
    g_socket_service_start(service);
    char *url = g_strdup_printf("http://127.0.0.1:%u/", (unsigned)port);
    pam_desktop_web_view_state state = {
        .source_kind = PAM_DESKTOP_WEB_SOURCE_URL,
        .source = {url, strlen(url)},
        .javascript = true,
        .dom_storage = true,
        .user_agent = {"", 0},
        .injected_script = {"", 0},
        .scroll_enabled = true,
    };
    pgtk_web_apply(host, &state);

    int blocked = 0, failures = 0;
    gint64 deadline = g_get_monotonic_time() + 15 * G_USEC_PER_SEC;
    while (blocked < CASES && g_get_monotonic_time() < deadline) {
        g_main_context_iteration(NULL, FALSE);
        blocked += blocked_downloads(queue, &failures);
        g_usleep(1000);
    }
    /* A little longer: a download that slipped through would land now. */
    gint64 settle = g_get_monotonic_time() + G_USEC_PER_SEC;
    while (g_get_monotonic_time() < settle) {
        g_main_context_iteration(NULL, FALSE);
        blocked += blocked_downloads(queue, &failures);
        g_usleep(1000);
    }
    CHECK_MSG(blocked == CASES, "%d of %d downloads reported", blocked, CASES);
    /* Only the refusal: the attachment's interrupted load is not an error. */
    CHECK_MSG(failures == 0, "%d other failures reported", failures);

    static const char *const files[] = {"-data.sh", "-blob.sh", "-http.desktop", "-attach.sh"};
    for (size_t i = 0; i < G_N_ELEMENTS(files); i++) {
        char *file = g_strconcat(name, files[i], NULL);
        CHECK_MSG(!downloaded(file), "%s was downloaded", file);
        g_free(file);
    }

    g_socket_service_stop(service);
    g_socket_listener_close(G_SOCKET_LISTENER(service));
    g_object_unref(service);
    pgtk_web_destroy(host);
    gtk_window_destroy(GTK_WINDOW(window));
    g_object_unref(container);
    g_free(page);
    g_free(url);
    pam_desktop_event_queue_free(queue);
}
