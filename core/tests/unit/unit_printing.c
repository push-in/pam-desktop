/* printing.rs tests. */
#include "pd_printing.h"
#include "test.h"

static bool decodes(const char *json) {
    pam_desktop_print_document document;
    char *error = NULL;
    bool ok = pd_print_document_decode(pd_str_c(json), &document, &error);
    if (ok) {
        pd_print_document_free(&document);
    }
    free(error);
    return ok;
}

static char *replace(const char *text, const char *from, const char *to) {
    const char *at = strstr(text, from);
    size_t a = (size_t)(at - text), f = strlen(from), t = strlen(to), n = strlen(text);
    char *out = malloc(n - f + t + 1);
    memcpy(out, text, a);
    memcpy(out + a, to, t);
    memcpy(out + a + t, at + f, n - a - f + 1);
    return out;
}

static void print_documents_reject_invalid_coordinates_unknown_fields_and_unbounded_work(void) {
    const char *valid = "{\"title\":\"Receipt\",\"width\":226.77,\"height\":400,\"pages\":[[{\"text\":\"Caf\xC3\xA9 R$ 19,90\","
                        "\"x\":12,\"y\":12,\"width\":200,\"height\":20,\"size\":10,\"bold\":false,\"align\":1}]]}";
    CHECK(decodes(valid));
    const char *edits[][2] = {{"\"align\":1", "\"align\":0"},
                              {"\"width\":200", "\"width\":1000"},
                              {"\"x\":12", "\"x\":-1"},
                              {"\"bold\":false", "\"bold\":false,\"script\":true"}};
    for (size_t i = 0; i < 4; i++) {
        char *edited = replace(valid, edits[i][0], edits[i][1]);
        CHECK(!decodes(edited));
        free(edited);
    }
    CHECK(!decodes("{\"title\":\"Receipt\",\"width\":226,\"height\":400,\"pages\":[]}"));
    pam_desktop_print_document document;
    char *error = NULL;
    CHECK(!pd_print_document_decode(pd_str_c("{\"title\":\"\",\"width\":226,\"height\":400,\"pages\":[[]]}"), &document,
                                    &error));
    CHECK_STR(error, "Print title must contain 1\xE2\x80\x93" "256 bytes");
    free(error);
}

#define T(name) {#name, name}
const pd_test pd_printing_tests[] = {
    T(print_documents_reject_invalid_coordinates_unknown_fields_and_unbounded_work),
};
const size_t pd_printing_test_count = sizeof pd_printing_tests / sizeof pd_printing_tests[0];
