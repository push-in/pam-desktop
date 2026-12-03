#include "sqlite_module.h"

#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "../vendor/sqlite/sqlite3.h"
#include "json.h"

#define MAX_QUERY_ROWS 1000
#define MAX_QUERY_COLUMNS 256
#define MAX_BATCH 10000
#define MAX_SQL_BYTES 1048576
#define MAX_RESULT_BYTES (1048576 - 64)

#define SCALAR_ARGUMENTS "SQLite arguments must be scalar"
#define ARGUMENT_SETS "SQLite executeMany requires between 1 and 10000 argument sets"
#define FALLBACK "SQLite operation failed"

static bool valid_database_name(const char *name, size_t length) {
    if (length < 1 || length > 128) return false;
    for (size_t index = 0; index < length; index++) {
        uint8_t c = (uint8_t)name[index];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                  c == '.' || c == '-';
        if (!ok) return false;
    }
    return !(length == 1 && name[0] == '.') && !(length == 2 && name[0] == '.' && name[1] == '.');
}

/* ---- rusqlite's errors, as `message` words them ------------------------------ */

static char *lossy(const char *text) {
    pam_buf buffer = {0};
    pam_buf_utf8_lossy(&buffer, (const uint8_t *)text, strlen(text));
    return pam_buf_take_string(&buffer);
}

/* error_msg: the connection's message when it is about `code`. */
static char *error_text(sqlite3 *db, int code) {
    if (!db || sqlite3_errcode(db) != code) return lossy(sqlite3_errstr(code));
    return lossy(sqlite3_errmsg(db));
}

/* `message(&error)` of an `Error::SqliteFailure(_, Some(text))`. */
static char *failure(sqlite3 *db, int code) {
    char *text = error_text(db, code);
    if (!*text) {
        free(text);
        return pam_strdup(FALLBACK);
    }
    return text;
}

static bool unknown_code(int code) {
    switch (code & 0xff) {
    case SQLITE_INTERNAL: case SQLITE_PERM: case SQLITE_ABORT: case SQLITE_BUSY: case SQLITE_LOCKED:
    case SQLITE_NOMEM: case SQLITE_READONLY: case SQLITE_INTERRUPT: case SQLITE_IOERR: case SQLITE_CORRUPT:
    case SQLITE_NOTFOUND: case SQLITE_FULL: case SQLITE_CANTOPEN: case SQLITE_PROTOCOL: case SQLITE_SCHEMA:
    case SQLITE_TOOBIG: case SQLITE_CONSTRAINT: case SQLITE_MISMATCH: case SQLITE_MISUSE: case SQLITE_NOLFS:
    case SQLITE_AUTH: case SQLITE_RANGE: case SQLITE_NOTADB:
        return false;
    default:
        return true;
    }
}

/* ---- statements (rusqlite's prepare / step / bind) --------------------------- */

/* InnerConnection::prepare: one statement and the offset of the rest. */
static char *prepare_one(sqlite3 *db, const char *sql, size_t length, sqlite3_stmt **statement, size_t *tail) {
    *statement = NULL;
    *tail = 0;
    if (length > INT_MAX) return pam_format("Error code %d: %s", SQLITE_TOOBIG, sqlite3_errstr(SQLITE_TOOBIG));
    const char *rest = NULL;
    int rc = sqlite3_prepare_v3(db, sql, (int)length, 0, statement, &rest);
    if (rc != SQLITE_OK) {
        char *text = error_text(db, rc);
        if (unknown_code(rc)) {
            int offset = sqlite3_error_offset(db);
            if (offset >= 0) {
                pam_buf buffer = {0};
                pam_buf_append_str(&buffer, text);
                pam_buf_append_str(&buffer, " in ");
                pam_buf_append(&buffer, sql, length);
                pam_buf_printf(&buffer, " at offset %d", offset);
                free(text);
                return pam_buf_take_string(&buffer);
            }
        }
        if (!*text) {
            free(text);
            return pam_strdup(FALLBACK);
        }
        return text;
    }
    if (rest) {
        long used = (long)(rest - sql);
        *tail = used <= 0 || (size_t)used >= length ? 0 : (size_t)used;
    }
    return NULL;
}

/* Connection::prepare: refuses a second statement after the first. */
static char *prepare(sqlite3 *db, const char *sql, size_t length, sqlite3_stmt **statement) {
    size_t tail;
    char *error = prepare_one(db, sql, length, statement, &tail);
    if (error || tail == 0) return error;
    sqlite3_stmt *next = NULL;
    error = prepare(db, sql + tail, length - tail, &next);
    if (!error && next) error = pam_strdup("Multiple statements provided");
    sqlite3_finalize(next);
    if (error) {
        sqlite3_finalize(*statement);
        *statement = NULL;
    }
    return error;
}

/* Statement::step: 1 a row, 0 done, -1 an error in *error. */
static int step(sqlite3 *db, sqlite3_stmt *statement, char **error) {
    int rc = sqlite3_step(statement);
    if (rc == SQLITE_ROW) return 1;
    if (rc == SQLITE_DONE) return 0;
    *error = failure(db, rc);
    return -1;
}

/* Rows over a statement: `next` steps, resetting at the end or on error. */
typedef struct rows {
    sqlite3 *db;
    sqlite3_stmt *statement;
    bool active;
} rows;

static int rows_next(rows *r, char **error) {
    if (!r->active) return 0;
    int result = step(r->db, r->statement, error);
    if (result == 1) return 1;
    r->active = false;
    int rc = sqlite3_reset(r->statement);
    if (result == 0 && rc != SQLITE_OK) {
        *error = failure(r->db, rc);
        return -1;
    }
    return result;
}

static void rows_drop(rows *r) {
    if (r->active) sqlite3_reset(r->statement);
    r->active = false;
}

/* ---- parameters ----------------------------------------------------------------- */

typedef enum value_kind { V_NULL, V_INTEGER, V_REAL, V_TEXT } value_kind;

typedef struct value {
    value_kind kind;
    int64_t integer;
    double real;
    const char *text; /* borrowed from the parsed document */
    size_t length;
} value;

typedef struct value_list {
    value *items;
    size_t count;
} value_list;

static char *scalar(const pj_value *json, value *out) {
    memset(out, 0, sizeof *out);
    switch (json->kind) {
    case PJ_NULL: out->kind = V_NULL; return NULL;
    case PJ_BOOL: out->kind = V_INTEGER; out->integer = json->boolean; return NULL;
    case PJ_UINT:
        if (json->u <= INT64_MAX) {
            out->kind = V_INTEGER;
            out->integer = (int64_t)json->u;
        } else {
            out->kind = V_REAL;
            out->real = (double)json->u;
        }
        return NULL;
    case PJ_INT: out->kind = V_INTEGER; out->integer = json->i; return NULL;
    case PJ_FLOAT: out->kind = V_REAL; out->real = json->f; return NULL;
    case PJ_STRING:
        out->kind = V_TEXT;
        out->text = json->string.text;
        out->length = json->string.length;
        return NULL;
    default: return pam_strdup(SCALAR_ARGUMENTS);
    }
}

static char *arguments(const pj_value *json, value_list *out) {
    out->items = NULL;
    out->count = 0;
    if (!json || json->kind != PJ_ARRAY) return pam_strdup(SCALAR_ARGUMENTS);
    out->items = pam_xcalloc(json->array.count ? json->array.count : 1, sizeof *out->items);
    for (size_t index = 0; index < json->array.count; index++) {
        char *error = scalar(json->array.items[index], &out->items[index]);
        if (error) {
            free(out->items);
            out->items = NULL;
            return error;
        }
    }
    out->count = json->array.count;
    return NULL;
}

typedef struct step_spec {
    const char *sql;
    size_t sql_length;
    value_list *sets;
    size_t set_count;
} step_spec;

static void free_sets(value_list *sets, size_t count) {
    for (size_t index = 0; index < count; index++) free(sets[index].items);
    free(sets);
}

static char *argument_sets(const pj_value *json, value_list **sets, size_t *count) {
    *sets = NULL;
    *count = 0;
    if (!json || json->kind != PJ_ARRAY || json->array.count < 1 || json->array.count > MAX_BATCH)
        return pam_strdup(ARGUMENT_SETS);
    value_list *lists = pam_xcalloc(json->array.count, sizeof *lists);
    for (size_t index = 0; index < json->array.count; index++) {
        char *error = arguments(json->array.items[index], &lists[index]);
        if (error) {
            free_sets(lists, index);
            return error;
        }
    }
    *sets = lists;
    *count = json->array.count;
    return NULL;
}

static void free_steps(step_spec *steps, size_t count) {
    for (size_t index = 0; index < count; index++) free_sets(steps[index].sets, steps[index].set_count);
    free(steps);
}

static char *steps_of(const pj_value *json, step_spec **out, size_t *count) {
    *out = NULL;
    *count = 0;
    if (!json || json->kind != PJ_ARRAY || json->array.count < 1 || json->array.count > MAX_BATCH)
        return pam_strdup("SQLite transaction requires between 1 and 10000 statements");
    step_spec *steps = pam_xcalloc(json->array.count, sizeof *steps);
    for (size_t index = 0; index < json->array.count; index++) {
        const pj_value *statement = json->array.items[index];
        const pj_value *sql = pj_get(statement, "sql");
        char *error = NULL;
        if (!sql || sql->kind != PJ_STRING || sql->string.length == 0 || sql->string.length > MAX_SQL_BYTES) {
            error = pam_strdup("Invalid SQLite transaction SQL statement");
        } else {
            steps[index].sql = sql->string.text;
            steps[index].sql_length = sql->string.length;
            const pj_value *sets = pj_get(statement, "argumentSets");
            if (sets) {
                error = argument_sets(sets, &steps[index].sets, &steps[index].set_count);
            } else {
                steps[index].sets = pam_xcalloc(1, sizeof *steps[index].sets);
                steps[index].set_count = 1;
                const pj_value *list = pj_get(statement, "arguments");
                if (list) error = arguments(list, &steps[index].sets[0]);
            }
        }
        if (error) {
            free_steps(steps, index + 1);
            return error;
        }
    }
    *out = steps;
    *count = json->array.count;
    return NULL;
}

/* ---- execution ------------------------------------------------------------------- */

static char *bind(sqlite3 *db, sqlite3_stmt *statement, const value_list *list) {
    sqlite3_clear_bindings(statement);
    for (size_t index = 0; index < list->count; index++) {
        const value *item = &list->items[index];
        int column = (int)(index + 1), rc;
        switch (item->kind) {
        case V_NULL: rc = sqlite3_bind_null(statement, column); break;
        case V_INTEGER: rc = sqlite3_bind_int64(statement, column, item->integer); break;
        case V_REAL: rc = sqlite3_bind_double(statement, column, item->real); break;
        default:
            if (item->length > INT_MAX)
                return pam_format("Error code %d: %s", SQLITE_TOOBIG, sqlite3_errstr(SQLITE_TOOBIG));
            rc = item->length ? sqlite3_bind_text64(statement, column, item->text, item->length, SQLITE_TRANSIENT,
                                                    SQLITE_UTF8)
                              : sqlite3_bind_text64(statement, column, "", 0, SQLITE_STATIC, SQLITE_UTF8);
            break;
        }
        if (rc != SQLITE_OK) return failure(db, rc);
    }
    return NULL;
}

/* Runs `sql` once per set of parameters, discarding its rows. */
static char *run(sqlite3 *db, const char *sql, size_t length, const value_list *sets, size_t count) {
    sqlite3_stmt *statement;
    char *error = prepare(db, sql, length, &statement);
    if (error) return error;
    for (size_t index = 0; index < count && !error; index++) {
        error = bind(db, statement, &sets[index]);
        if (error) break;
        rows r = {db, statement, true};
        int more;
        while ((more = rows_next(&r, &error)) == 1) {
        }
        rows_drop(&r);
    }
    sqlite3_finalize(statement);
    return error;
}

static char *execute_batch(sqlite3 *db, const char *sql) {
    size_t length = strlen(sql);
    while (length) {
        sqlite3_stmt *statement;
        size_t tail;
        char *error = prepare_one(db, sql, length, &statement, &tail);
        if (error) return error;
        if (statement && step(db, statement, &error) < 0) {
            sqlite3_finalize(statement);
            return error;
        }
        sqlite3_finalize(statement);
        if (tail == 0 || tail >= length) break;
        sql += tail;
        length -= tail;
    }
    return NULL;
}

/* A Transaction dropped without commit, or whose COMMIT failed. */
static void finish_transaction(sqlite3 *db) {
    if (!sqlite3_get_autocommit(db)) {
        char *error = execute_batch(db, "ROLLBACK");
        free(error);
    }
}

static char *commit(sqlite3 *db) {
    char *error = execute_batch(db, "COMMIT");
    finish_transaction(db);
    return error;
}

static char *run_atomically(sqlite3 *db, const step_spec *steps, size_t count) {
    char *error = execute_batch(db, "BEGIN IMMEDIATE");
    if (error) return error;
    for (size_t index = 0; index < count; index++) {
        error = run(db, steps[index].sql, steps[index].sql_length, steps[index].sets, steps[index].set_count);
        if (error) {
            finish_transaction(db);
            return error;
        }
    }
    return commit(db);
}

static char *run_conditionally(sqlite3 *db, const char *sql, size_t length, const pj_value *parameters,
                               bool *allowed) {
    const pj_value *guard_arguments = pj_get(parameters, "guardArguments");
    if (!guard_arguments) return pam_strdup("Missing guard arguments");
    value_list arguments_list;
    char *error = arguments(guard_arguments, &arguments_list);
    if (error) return error;
    const pj_value *statements = pj_get(parameters, "statements");
    step_spec *steps = NULL;
    size_t step_count = 0;
    if (!statements) error = pam_strdup("Missing transaction statements");
    else error = steps_of(statements, &steps, &step_count);
    if (!error) error = execute_batch(db, "BEGIN IMMEDIATE");
    if (error) {
        free(arguments_list.items);
        free_steps(steps, step_count);
        return error;
    }
    sqlite3_stmt *guard = NULL;
    error = prepare(db, sql, length, &guard);
    if (!error && (!sqlite3_stmt_readonly(guard) || sqlite3_column_count(guard) != 1))
        error = pam_strdup("SQLite guard must be readonly with one boolean column");
    if (!error) error = bind(db, guard, &arguments_list);
    if (!error) {
        rows r = {db, guard, true};
        int found = rows_next(&r, &error);
        if (found == 0) {
            error = pam_strdup("SQLite guard must return exactly one row");
        } else if (found == 1) {
            if (sqlite3_column_type(guard, 0) == SQLITE_INTEGER && sqlite3_column_int64(guard, 0) == 0) {
                *allowed = false;
            } else if (sqlite3_column_type(guard, 0) == SQLITE_INTEGER && sqlite3_column_int64(guard, 0) == 1) {
                *allowed = true;
            } else {
                error = pam_strdup("SQLite guard must return integer zero or one");
            }
            if (!error) {
                int more = rows_next(&r, &error);
                if (more == 1) error = pam_strdup("SQLite guard must return exactly one row");
            }
        }
        rows_drop(&r);
    }
    sqlite3_finalize(guard);
    if (!error && *allowed) {
        for (size_t index = 0; index < step_count && !error; index++) {
            error = run(db, steps[index].sql, steps[index].sql_length, steps[index].sets, steps[index].set_count);
        }
    }
    if (!error) error = commit(db);
    else finish_transaction(db);
    free(arguments_list.items);
    free_steps(steps, step_count);
    return error;
}

static char *too_large(size_t bytes) {
    return pam_format("Native module value is too large: SQLite query result is %zu bytes (limit %d); page it "
                      "with LIMIT/OFFSET or select fewer columns",
                      bytes, MAX_RESULT_BYTES);
}

static size_t saturating_add(size_t left, size_t right) { return left > SIZE_MAX - right ? SIZE_MAX : left + right; }

static char *push_value(pam_buf *json, sqlite3_stmt *statement, int column) {
    int type = sqlite3_column_type(statement, column);
    size_t needed = 0;
    if (type == SQLITE_TEXT) {
        needed = (size_t)sqlite3_column_bytes(statement, column);
    } else if (type == SQLITE_BLOB) {
        size_t bytes = (size_t)sqlite3_column_bytes(statement, column);
        size_t groups = bytes / 3 + (bytes % 3 != 0);
        needed = groups > SIZE_MAX / 4 ? SIZE_MAX : groups * 4;
    }
    if (saturating_add(json->length, needed) > MAX_RESULT_BYTES) return too_large(saturating_add(json->length, needed));
    switch (type) {
    case SQLITE_INTEGER: pj_write_i64(json, sqlite3_column_int64(statement, column)); break;
    case SQLITE_FLOAT: {
        double number = sqlite3_column_double(statement, column);
        if (number != number || number - number != 0) pam_buf_append_str(json, "null");
        else pj_write_f64(json, number);
        break;
    }
    case SQLITE_TEXT: {
        const unsigned char *text = sqlite3_column_text(statement, column);
        int length = sqlite3_column_bytes(statement, column);
        pam_buf decoded = {0};
        pam_buf_utf8_lossy(&decoded, text, (size_t)length);
        pj_write_string(json, (const char *)decoded.data, decoded.length);
        pam_buf_free(&decoded);
        break;
    }
    case SQLITE_BLOB: {
        const void *bytes = sqlite3_column_blob(statement, column);
        int length = sqlite3_column_bytes(statement, column);
        char *encoded = pam_base64_encode(bytes, (size_t)length);
        pam_buf_push(json, '"');
        pam_buf_append_str(json, encoded);
        pam_buf_push(json, '"');
        free(encoded);
        break;
    }
    default: pam_buf_append_str(json, "null"); break;
    }
    return NULL;
}

typedef struct column_key {
    char *json; /* the encoded name */
    int index;
    char *name;
} column_key;

static char *query(sqlite3 *db, const char *sql, size_t length, const value_list *list, pam_buf *json) {
    sqlite3_stmt *statement;
    char *error = prepare(db, sql, length, &statement);
    if (error) return error;
    int column_count = sqlite3_column_count(statement);
    column_key *keys = pam_xcalloc(column_count ? (size_t)column_count : 1, sizeof *keys);
    size_t key_count = 0;
    for (int index = 0; index < column_count; index++) {
        const char *name = sqlite3_column_name(statement, index);
        char *decoded = lossy(name ? name : "");
        size_t at = 0;
        while (at < key_count && strcmp(keys[at].name, decoded) != 0) at++;
        if (at < key_count) {
            keys[at].index = index;
            free(decoded);
        } else {
            keys[key_count].name = decoded;
            keys[key_count].index = index;
            key_count++;
        }
    }
    for (size_t at = 0; at < key_count; at++) {
        pam_buf encoded = {0};
        pj_write_string(&encoded, keys[at].name, strlen(keys[at].name));
        keys[at].json = pam_buf_take_string(&encoded);
    }
    error = bind(db, statement, list);
    if (!error) {
        rows r = {db, statement, true};
        pam_buf_push(json, '[');
        size_t count = 0;
        int found;
        while (!error && (found = rows_next(&r, &error)) == 1) {
            if (count >= MAX_QUERY_ROWS) {
                error = pam_strdup("SQLite query exceeded the 1000-row bridge limit; paginate the query");
                break;
            }
            if (column_count > MAX_QUERY_COLUMNS) {
                error = pam_strdup("SQLite query exceeded the 256-column bridge limit");
                break;
            }
            if (count > 0) pam_buf_push(json, ',');
            pam_buf_push(json, '{');
            for (size_t position = 0; position < key_count && !error; position++) {
                if (position > 0) pam_buf_push(json, ',');
                pam_buf_append_str(json, keys[position].json);
                pam_buf_push(json, ':');
                error = push_value(json, statement, keys[position].index);
            }
            if (error) break;
            pam_buf_push(json, '}');
            if (json->length > MAX_RESULT_BYTES) {
                error = too_large(json->length);
                break;
            }
            count++;
        }
        if (!error) {
            pam_buf_push(json, ']');
            if (json->length > MAX_RESULT_BYTES) error = too_large(json->length);
        }
        rows_drop(&r);
    }
    for (size_t at = 0; at < key_count; at++) {
        free(keys[at].json);
        free(keys[at].name);
    }
    free(keys);
    sqlite3_finalize(statement);
    return error;
}

/* ---- databases ------------------------------------------------------------------- */

typedef struct database {
    char *name;
    sqlite3 *db;
    struct database *next;
} database;

typedef struct sqlite_module {
    pam_module base;
    char *directory;
    database *open;
    pam_serial_worker *worker;
    /* The owner and every queued job: the worker thread finishes the jobs
       queued before destroy, so the connections live until the last one
       (Rust's jobs hold the module through an Arc). */
    atomic_int references;
} sqlite_module;

static char *configure(sqlite3 *db) {
    static const char *const pragmas[] = {
        "PRAGMA journal_mode='WAL'",
        "PRAGMA synchronous='NORMAL'",
        "PRAGMA foreign_keys='ON'",
    };
    for (size_t index = 0; index < 3; index++) {
        char *error = execute_batch(db, pragmas[index]);
        if (error) return error;
    }
    int rc = sqlite3_busy_timeout(db, 5000);
    if (rc != SQLITE_OK) return failure(db, rc);
    return execute_batch(db, "PRAGMA temp_store='MEMORY'");
}

static char *connection(sqlite_module *module, const char *name, sqlite3 **out) {
    for (database *entry = module->open; entry; entry = entry->next) {
        if (strcmp(entry->name, name) == 0) {
            *out = entry->db;
            return NULL;
        }
    }
    int code = pam_mkdir_all(module->directory, 0777);
    if (code) return pam_os_error(code);
    char *path = pam_path_join(module->directory, name);
    sqlite3 *db = NULL;
    int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_URI | SQLITE_OPEN_NOMUTEX |
                SQLITE_OPEN_EXRESCODE;
    int rc = sqlite3_open_v2(path, &db, flags, NULL);
    char *error = NULL;
    if (rc != SQLITE_OK) {
        if (!db) {
            char *lossy_path = lossy(path);
            error = lossy_path;
        } else {
            char *text = error_text(db, rc);
            if ((rc & 0xff) == SQLITE_CANTOPEN) {
                char *lossy_path = lossy(path);
                error = pam_format("%s: %s", text, lossy_path);
                free(lossy_path);
                free(text);
            } else if (!*text) {
                free(text);
                error = pam_strdup(FALLBACK);
            } else {
                error = text;
            }
            sqlite3_close(db);
        }
        free(path);
        return error;
    }
    free(path);
    rc = sqlite3_busy_timeout(db, 5000);
    if (rc != SQLITE_OK) {
        error = failure(db, rc);
        sqlite3_close(db);
        return error;
    }
    error = configure(db);
    if (error) {
        sqlite3_close(db);
        return error;
    }
    database *entry = pam_xcalloc(1, sizeof *entry);
    entry->name = pam_strdup(name);
    entry->db = db;
    entry->next = module->open;
    module->open = entry;
    *out = db;
    return NULL;
}

static char *required(const pam_wiremap *request, const char *key, const char **text, size_t *length) {
    *text = pam_wiremap_text(request, key, length);
    if (!*text) return pam_format("Missing text field %s", key);
    return NULL;
}

/* Runs one call: NULL and the payload, or the failure message. */
static char *execute(sqlite_module *module, const char *method, const pam_wiremap *request, pam_buf *payload) {
    bool known = !strcmp(method, "execute") || !strcmp(method, "query") || !strcmp(method, "executeMany") ||
                 !strcmp(method, "transaction") || !strcmp(method, "transactionIf");
    if (!known) return pam_format("Unknown SQLite method %s", method);
    const char *name, *sql, *json;
    size_t name_length, sql_length, json_length;
    char *error = required(request, "database", &name, &name_length);
    if (error) return error;
    if (!valid_database_name(name, name_length)) return pam_strdup("Invalid SQLite database name");
    if ((error = required(request, "sql", &sql, &sql_length))) return error;
    if ((error = required(request, "arguments", &json, &json_length))) return error;
    pj_document document;
    pj_parse((const uint8_t *)json, json_length, &document);
    if (document.code != PJ_OK) {
        pj_document_free(&document);
        return pam_strdup("SQLite arguments must be a JSON array");
    }
    const pj_value *parameters = document.root;
    if (strcmp(method, "transaction") != 0 && (sql_length == 0 || sql_length > MAX_SQL_BYTES)) {
        pj_document_free(&document);
        return pam_strdup("SQLite SQL must contain between 1 and 1048576 bytes");
    }
    sqlite3 *db = NULL;
    if ((error = connection(module, name, &db))) {
        pj_document_free(&document);
        return error;
    }
    if (!strcmp(method, "execute")) {
        value_list list;
        if (!(error = arguments(parameters, &list))) {
            error = run(db, sql, sql_length, &list, 1);
            free(list.items);
        }
    } else if (!strcmp(method, "query")) {
        value_list list;
        if (!(error = arguments(parameters, &list))) {
            pam_buf rows_json = {0};
            error = query(db, sql, sql_length, &list, &rows_json);
            if (!error) {
                pam_wiremap map = {0};
                pam_wiremap_set_text(&map, "rows", (const char *)rows_json.data, rows_json.length);
                pam_wiremap_encode(&map, payload);
                pam_wiremap_free(&map);
            }
            pam_buf_free(&rows_json);
            free(list.items);
        }
    } else if (!strcmp(method, "transactionIf")) {
        bool applied = false;
        if (!(error = run_conditionally(db, sql, sql_length, parameters, &applied))) {
            pam_wiremap map = {0};
            pam_wiremap_set_str(&map, "applied", applied ? "1" : "0");
            pam_wiremap_encode(&map, payload);
            pam_wiremap_free(&map);
        }
    } else if (!strcmp(method, "executeMany")) {
        step_spec step_one = {sql, sql_length, NULL, 0};
        if (!(error = argument_sets(parameters, &step_one.sets, &step_one.set_count))) {
            error = run_atomically(db, &step_one, 1);
            free_sets(step_one.sets, step_one.set_count);
        }
    } else {
        step_spec *steps;
        size_t count;
        if (!(error = steps_of(parameters, &steps, &count))) {
            error = run_atomically(db, steps, count);
            free_steps(steps, count);
        }
    }
    pj_document_free(&document);
    return error;
}

typedef struct job {
    sqlite_module *module;
    char *method;
    pam_wiremap request;
    pam_reply *reply;
} job;

static void run_job(void *data) {
    job *work = data;
    pam_buf payload = {0};
    char *error = execute(work->module, work->method, &work->request, &payload);
    pam_reply *reply = work->reply;
    work->reply = NULL;
    if (error) pam_reply_failure_owned(reply, error);
    else pam_reply_success(reply, payload.data, payload.length);
    pam_buf_free(&payload);
}

static void module_release(sqlite_module *module) {
    if (atomic_fetch_sub(&module->references, 1) != 1) return;
    while (module->open) {
        database *entry = module->open;
        module->open = entry->next;
        sqlite3_close_v2(entry->db);
        free(entry->name);
        free(entry);
    }
    free(module->directory);
    free(module);
}

static void release_job(void *data) {
    job *work = data;
    if (work->reply) pam_reply_drop(work->reply);
    free(work->method);
    pam_wiremap_free(&work->request);
    module_release(work->module);
    free(work);
}

static void sqlite_call(pam_module *self, const char *method, const uint8_t *payload, size_t length,
                        pam_reply *reply) {
    sqlite_module *module = (sqlite_module *)self;
    job *work = pam_xcalloc(1, sizeof *work);
    pam_wiremap_error error = pam_wiremap_request(payload, length, &work->request);
    if (error) {
        free(work);
        return pam_reply_failure(reply, pam_wiremap_error_text(error));
    }
    work->module = module;
    atomic_fetch_add(&module->references, 1);
    work->method = pam_strdup(method);
    work->reply = reply;
    pam_serial_worker_run(module->worker, run_job, work, release_job);
}

static void sqlite_destroy(pam_module *self) {
    sqlite_module *module = (sqlite_module *)self;
    pam_serial_worker_free(module->worker);
    module->worker = NULL;
    module_release(module);
}

pam_module *pam_sqlite_new(const char *data_directory) {
    sqlite_module *module = pam_xcalloc(1, sizeof *module);
    module->base.call = sqlite_call;
    module->base.destroy = sqlite_destroy;
    module->directory = pam_path_join(data_directory, PAM_DATABASES_DIRECTORY);
    module->worker = pam_serial_worker_new("pam-sqlite");
    atomic_init(&module->references, 1);
    return &module->base;
}
