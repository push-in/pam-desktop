#include "json.h"
#include "json_struct.h"
#include "test.h"

static char *parse_error(const char *text) {
    pj_document document;
    pj_parse((const uint8_t *)text, strlen(text), &document);
    char *message = document.code ? pj_error_message(&document) : pam_strdup("ok");
    pj_document_free(&document);
    return message;
}

static char *roundtrip(const char *text) {
    pj_document document;
    pj_parse((const uint8_t *)text, strlen(text), &document);
    pam_buf output = {0};
    if (document.code == PJ_OK) pj_write(&output, document.root, true);
    pj_document_free(&document);
    return pam_buf_take_string(&output);
}

static char *f64(double value) {
    pam_buf output = {0};
    pj_write_f64(&output, value);
    return pam_buf_take_string(&output);
}

#define EXPECT_ERROR(text, expected)           \
    do {                                       \
        char *message_ = parse_error(text);    \
        CHECK_STR(message_, expected);         \
        free(message_);                        \
    } while (0)

#define EXPECT_ROUNDTRIP(text, expected)       \
    do {                                       \
        char *out_ = roundtrip(text);          \
        CHECK_STR(out_, expected);             \
        free(out_);                            \
    } while (0)

#define EXPECT_F64(value, expected)            \
    do {                                       \
        char *out_ = f64(value);               \
        CHECK_STR(out_, expected);             \
        free(out_);                            \
    } while (0)

static void syntax_errors(void) {
    EXPECT_ERROR("", "EOF while parsing a value at line 1 column 0");
    EXPECT_ERROR("{", "EOF while parsing an object at line 1 column 1");
    EXPECT_ERROR("[1,", "EOF while parsing a value at line 1 column 3");
    EXPECT_ERROR("[1 2]", "expected `,` or `]` at line 1 column 4");
    EXPECT_ERROR("{\"a\" 1}", "expected `:` at line 1 column 6");
    EXPECT_ERROR("{\"a\":1,}", "trailing comma at line 1 column 8");
    EXPECT_ERROR("[1,]", "trailing comma at line 1 column 4");
    EXPECT_ERROR("nul", "EOF while parsing a value at line 1 column 3");
    EXPECT_ERROR("nulx", "expected ident at line 1 column 4");
    EXPECT_ERROR("01", "invalid number at line 1 column 2");
    EXPECT_ERROR("1.", "EOF while parsing a value at line 1 column 2");
    EXPECT_ERROR("1.x", "invalid number at line 1 column 3");
    EXPECT_ERROR("1e999", "number out of range at line 1 column 5");
    EXPECT_ERROR("{1:2}", "key must be a string at line 1 column 2");
    EXPECT_ERROR("\"\\x\"", "invalid escape at line 1 column 3");
    EXPECT_ERROR("\"\\udc00\"", "lone leading surrogate in hex escape at line 1 column 7");
    EXPECT_ERROR("\"a\nb\"", "control character (\\u0000-\\u001F) found while parsing a string at line 2 column 0");
    EXPECT_ERROR("1 2", "trailing characters at line 1 column 3");
    EXPECT_ERROR("\n\n  x", "expected value at line 3 column 3");
}

static void values(void) {
    EXPECT_ROUNDTRIP("{\"b\":1,\"a\":[true,null,-2,1.5,\"x\\ny\"],\"b\":2}", "{\"a\":[true,null,-2,1.5,\"x\\ny\"],\"b\":2}");
    EXPECT_ROUNDTRIP("-0", "-0.0");
    EXPECT_ROUNDTRIP("18446744073709551615", "18446744073709551615");
    EXPECT_ROUNDTRIP("18446744073709551616", "1.8446744073709552e+19");
    EXPECT_ROUNDTRIP("\"\\ud83d\\ude00\\u0001\"", "\"\xf0\x9f\x98\x80\\u0001\"");
    EXPECT_ROUNDTRIP("1e2", "100.0");
}

static void floats(void) {
    EXPECT_F64(0.0, "0.0");
    EXPECT_F64(1.0, "1.0");
    EXPECT_F64(0.1, "0.1");
    EXPECT_F64(1e15, "1000000000000000.0");
    EXPECT_F64(1e16, "1e+16");
    EXPECT_F64(1.5e-5, "0.000015");
    EXPECT_F64(1e-6, "1e-6");
    EXPECT_F64(123.456, "123.456");
    EXPECT_F64(-2.5e300, "-2.5e+300");
    EXPECT_F64(5e-324, "5e-324");
}

static const pjs_field artifact_fields[] = {
    {.name = "platform", .type = PJS_U8},
    {.name = "url", .type = PJS_STRING},
};
static const pjs_struct artifact = {"Artifact", artifact_fields, 2, true};
static const pjs_field release_fields[] = {
    {.name = "schemaVersion", .type = PJS_U16},
    {.name = "version", .type = PJS_STRING},
    {.name = "notesUrl", .type = PJS_STRING, .optional = true},
    {.name = "artifacts", .type = PJS_VEC_STRUCT, .nested = &artifact},
};
static const pjs_struct release = {"Release", release_fields, 4, true};

static char *check(const char *text) {
    pj_document document;
    pj_parse((const uint8_t *)text, strlen(text), &document);
    char *message = pjs_check(&document, &release);
    pj_document_free(&document);
    return message ? message : pam_strdup("ok");
}

#define EXPECT_STRUCT(text, expected)  \
    do {                               \
        char *out_ = check(text);      \
        CHECK_STR(out_, expected);     \
        free(out_);                    \
    } while (0)

static void structs(void) {
    EXPECT_STRUCT("{\"schemaVersion\":1,\"version\":\"1\",\"artifacts\":[]}", "ok");
    EXPECT_STRUCT("{\"schemaVersion\":1,\"version\":\"1\"}", "missing field `artifacts` at line 1 column 33");
    EXPECT_STRUCT("{\"schemaVersion\":1,\"x\":1}",
                  "unknown field `x`, expected one of `schemaVersion`, `version`, `notesUrl`, `artifacts` at line 1 column 22");
    EXPECT_STRUCT("{\"schemaVersion\":\"1\"}", "invalid type: string \"1\", expected u16 at line 1 column 20");
    EXPECT_STRUCT("{\"schemaVersion\":70000}", "invalid value: integer `70000`, expected u16 at line 1 column 22");
    EXPECT_STRUCT("{\"schemaVersion\":1,\"schemaVersion\":1}", "duplicate field `schemaVersion` at line 1 column 34");
    EXPECT_STRUCT("{\"schemaVersion\":1,\"version\":\"1\",\"artifacts\":[{\"platform\":1}]}",
                  "missing field `url` at line 1 column 60");
    EXPECT_STRUCT("[]", "invalid length 0, expected struct Release with 4 elements at line 1 column 2");
    EXPECT_STRUCT("{\"schemaVersion\":1", "EOF while parsing an object at line 1 column 18");
    EXPECT_STRUCT("3", "invalid type: integer `3`, expected struct Release at line 1 column 1");
}

int main(void) {
    RUN(syntax_errors);
    RUN(values);
    RUN(floats);
    RUN(structs);
    TEST_END();
}
