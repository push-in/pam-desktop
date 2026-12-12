/* The bridge token of webview.c: only messages from the top frame's bridge
   reach the application (push-in/pam-team#635). The live check, iframes in a
   real WebKitGTK page, is examples/webview/tests/e2e.json. */
#include "../src/gtk_backend.h"
#include "test.h"

#include <ctype.h>

static bool is_hex_token(const char *token)
{
    if (strlen(token) != PGTK_WEB_TOKEN_LEN)
        return false;
    for (const char *c = token; *c; c++)
        if (!isxdigit((unsigned char)*c) || isupper((unsigned char)*c))
            return false;
    return true;
}

void test_webview_messages_need_the_bridge_token(void)
{
    char first[PGTK_WEB_TOKEN_LEN + 1], second[PGTK_WEB_TOKEN_LEN + 1];
    CHECK(pgtk_web_token(first));
    CHECK(pgtk_web_token(second));
    CHECK_MSG(is_hex_token(first), "%s", first);
    CHECK_MSG(is_hex_token(second), "%s", second);
    /* Each view gets its own. */
    CHECK(strcmp(first, second) != 0);

    /* The bridge's messages lose the token; the rest is dropped. */
    char message[PGTK_WEB_TOKEN_LEN + 32];
    snprintf(message, sizeof message, "%s{\"action\":\"open\"}", first);
    const char *unwrapped = pgtk_web_unwrap(first, message);
    CHECK(unwrapped && strcmp(unwrapped, "{\"action\":\"open\"}") == 0);
    snprintf(message, sizeof message, "%s", first);
    unwrapped = pgtk_web_unwrap(first, message);
    CHECK(unwrapped && unwrapped[0] == '\0');
    CHECK(pgtk_web_unwrap(first, "{\"action\":\"open\"}") == NULL);
    CHECK(pgtk_web_unwrap(first, "") == NULL);
    CHECK(pgtk_web_unwrap(first, NULL) == NULL);
    CHECK(pgtk_web_unwrap(second, message) == NULL);
    /* A prefix of the token is not the token. */
    char shorter[PGTK_WEB_TOKEN_LEN + 8];
    snprintf(shorter, sizeof shorter, "%.31sx", first);
    CHECK(pgtk_web_unwrap(first, shorter) == NULL);
    CHECK(pgtk_web_unwrap("", "anything") == NULL);

    /* The script holds the token once, in the closure, and the bridge the
       page sees calls `send`, which keeps it out of PamNative's source. */
    char *bridge = pgtk_web_bridge(first);
    const char *at = strstr(bridge, first);
    CHECK(at != NULL);
    CHECK(at && strstr(at + 1, first) == NULL);
    CHECK(strstr(bridge, "__PAM_POST__") == NULL);
    CHECK(strstr(bridge, "var post=function(value){send(String(value));}") != NULL);
    CHECK(strstr(bridge, "post=handler.postMessage.bind(handler)") != NULL);
    CHECK(strncmp(bridge, "(function(){", 12) == 0);
    size_t length = strlen(bridge);
    CHECK(length > 5 && strcmp(bridge + length - 5, "})();") == 0);
    g_free(bridge);
}
