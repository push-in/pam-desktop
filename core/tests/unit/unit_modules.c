/* C ports of the stage 5h tests: i18n.rs, modules/support.rs,
 * modules/channel.rs, modules/storage.rs, modules/system.rs,
 * modules/probe.rs (same names, same assertions), plus module behaviour
 * checks through replies (timers, linking, device, storage). */
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include "pd_core_modules.h"
#include "pd_i18n.h"
#include "pd_module_support.h"
#include "pd_net_modules.h"
#include "pd_thread.h"
#include "test.h"

/* ---- replies read back (Rust `Reply::channel()`) ------------------------------------- */

typedef struct answer {
    bool ready;
    uint8_t status;
    uint8_t *payload;
    size_t len;
} answer;

static pd_inbox *INBOX;

static pd_reply new_reply(uint64_t request) { return pd_reply_new(INBOX, 1, request); }

/* Waits up to `ms` for the answer of `request`. */
static pd_inbound *held;

static answer wait_answer(uint64_t request, uint64_t ms) {
    answer out = {0};
    uint64_t start = pd_monotonic_ms();
    for (;;) {
        pd_inbound *items = pd_inbox_take(INBOX);
        if (items) {
            pd_inbound **tail = &held;
            while (*tail) {
                tail = &(*tail)->next;
            }
            *tail = items;
        }
        for (pd_inbound **at = &held; *at; at = &(*at)->next) {
            if ((*at)->request == request) {
                pd_inbound *item = *at;
                *at = item->next;
                out.ready = true;
                out.status = item->status;
                out.payload = item->payload;
                out.len = item->payload_len;
                item->payload = NULL;
                item->next = NULL;
                pd_inbound_free(item);
                return out;
            }
        }
        if (pd_monotonic_ms() - start >= ms) {
            return out;
        }
        pd_sleep_ms(2);
    }
}

static void answer_free(answer *a) { free(a->payload); }

static bool answer_is(answer a, uint8_t status, const char *text) {
    return a.ready && a.status == status && a.len == strlen(text) && memcmp(a.payload, text, a.len) == 0;
}

static void call(pd_host_module *module, const char *method, const pd_wiremap *request, uint64_t id) {
    size_t len = 0;
    uint8_t *payload = request ? pd_wiremap_encode(request, &len) : NULL;
    module->call(module, pd_str_c(method), payload, len, new_reply(id));
    free(payload);
}

static bool answer_integer(answer a, const char *key, int64_t *value) {
    pd_wiremap map;
    if (!a.ready || a.status != PD_MODULE_SUCCESS || pd_wiremap_decode(a.payload, a.len, &map) != PD_WIREMAP_OK) {
        return false;
    }
    bool ok = pd_wiremap_integer(&map, key, value);
    pd_wiremap_free(&map);
    return ok;
}

static char *answer_text(answer a, const char *key) {
    pd_wiremap map;
    if (!a.ready || pd_wiremap_decode(a.payload, a.len, &map) != PD_WIREMAP_OK) {
        return NULL;
    }
    pd_str text;
    char *out = pd_wiremap_text(&map, key, &text) ? pd_xstrndup(text.ptr, text.len) : NULL;
    pd_wiremap_free(&map);
    return out;
}

/* ---- i18n.rs --------------------------------------------------------------------- */

static void languages_follow_the_primary_subtag(void) {
    CHECK(pd_i18n_language_of(pd_str_c("pt-BR")) == PD_LANGUAGE_PORTUGUESE);
    CHECK(pd_i18n_language_of(pd_str_c("pt_PT.UTF-8")) == PD_LANGUAGE_PORTUGUESE);
    CHECK(pd_i18n_language_of(pd_str_c("es-419")) == PD_LANGUAGE_SPANISH);
    CHECK(pd_i18n_language_of(pd_str_c("fr-CA")) == PD_LANGUAGE_ENGLISH);
    CHECK(pd_i18n_language_of(pd_str_c("")) == PD_LANGUAGE_ENGLISH);
    CHECK_STR(pd_i18n_translate(PD_LANGUAGE_ENGLISH, PAM_DESKTOP_TEXT_COPY), "Copy");
    CHECK_STR(pd_i18n_translate(PD_LANGUAGE_PORTUGUESE, PAM_DESKTOP_TEXT_OPEN_WITH), "Abrir com\xE2\x80\xA6");
    CHECK_STR(pd_i18n_translate(PD_LANGUAGE_SPANISH, PAM_DESKTOP_TEXT_TRY_AGAIN), "Intentar de nuevo");
    pd_i18n_set_locale(pd_str_c("es-MX"));
    CHECK_STR(pd_i18n_text(PAM_DESKTOP_TEXT_SHOW_IN_FOLDER), "Mostrar en la carpeta");
    pd_i18n_set_locale(pd_str_c("en-US"));
    CHECK_STR(pd_i18n_text(PAM_DESKTOP_TEXT_SHOW_IN_FOLDER), "Show in folder");
    /* The standard menus, in the same test: the language is global. */
    CHECK_STR(pd_i18n_translate(PD_LANGUAGE_PORTUGUESE, PAM_DESKTOP_TEXT_SELECT_ALL), "Selecionar tudo");
    CHECK_STR(pd_i18n_translate(PD_LANGUAGE_SPANISH, PAM_DESKTOP_TEXT_SERVICES), "Servicios");
    pd_i18n_set_locale(pd_str_c("pt-BR"));
    pd_str caixa = pd_str_c("Caixa"), caja = pd_str_c("Caja");
    char *text = pd_i18n_menu_role(PAM_DESKTOP_MENU_ROLE_QUIT, &caixa);
    CHECK_STR(text, "Encerrar Caixa");
    free(text);
    text = pd_i18n_menu_role(PAM_DESKTOP_MENU_ROLE_QUIT, NULL);
    CHECK_STR(text, "Sair");
    free(text);
    text = pd_i18n_menu_label(pd_str_c(""), PAM_DESKTOP_MENU_ROLE_PASTE, NULL);
    CHECK_STR(text, "Colar");
    free(text);
    text = pd_i18n_menu_label(pd_str_c("Mine"), PAM_DESKTOP_MENU_ROLE_PASTE, NULL);
    CHECK_STR(text, "Mine");
    free(text);
    pd_i18n_set_locale(pd_str_c("es"));
    text = pd_i18n_menu_role(PAM_DESKTOP_MENU_ROLE_ABOUT, &caja);
    CHECK_STR(text, "Acerca de Caja");
    free(text);
    pd_i18n_set_locale(pd_str_c("en"));
    text = pd_i18n_menu_role(PAM_DESKTOP_MENU_ROLE_TOGGLE_FULL_SCREEN, NULL);
    CHECK_STR(text, "Enter Full Screen");
    free(text);
    /* The GTK backend's entry points answer the same. */
    text = pam_desktop_i18n_menu_label(" ", PAM_DESKTOP_MENU_ROLE_HIDE, "Pam");
    CHECK_STR(text, "Hide Pam");
    free(text);
    text = pam_desktop_i18n_menu_label("", PAM_DESKTOP_UNSET, "Pam");
    CHECK_STR(text, "");
    free(text);
    CHECK_STR(pam_desktop_i18n_text(PAM_DESKTOP_TEXT_OK), "OK");
}

/* ---- support.rs ----------------------------------------------------------------- */

static void hex_and_digest_are_lower_case(void) {
    pd_string text = {0};
    const uint8_t bytes[] = {0x00, 0xab, 0xff};
    pd_hex(&text, bytes, 3);
    CHECK_STR(text.ptr, "00abff");
    pd_string_free(&text);
    char digest[65];
    pd_sha256_hex((const uint8_t *)"abc", 3, digest);
    CHECK_STR(digest, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    /* Two blocks and the empty input. */
    pd_sha256_hex((const uint8_t *)"", 0, digest);
    CHECK_STR(digest, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    const char *long_input = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    pd_sha256_hex((const uint8_t *)long_input, strlen(long_input), digest);
    CHECK_STR(digest, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

static void uuids_are_version_four_and_distinct(void) {
    char first[37], second[37];
    pd_uuid(first);
    pd_uuid(second);
    CHECK(strcmp(first, second) != 0);
    CHECK(strlen(first) == 36);
    CHECK(first[14] == '4');
    CHECK(first[19] == '8' || first[19] == '9' || first[19] == 'a' || first[19] == 'b');
    for (size_t i = 0; i < 36; i++) {
        char c = first[i];
        CHECK(c == '-' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
    }
}

typedef struct pool_probe {
    atomic_int running, peak, done;
} pool_probe;

static void bounded_job(void *data, bool cancelled) {
    pool_probe *probe = data;
    if (cancelled) {
        return;
    }
    int now = atomic_fetch_add(&probe->running, 1) + 1;
    int peak = atomic_load(&probe->peak);
    while (now > peak && !atomic_compare_exchange_weak(&probe->peak, &peak, now)) {
    }
    pd_sleep_ms(15);
    atomic_fetch_sub(&probe->running, 1);
    atomic_fetch_add(&probe->done, 1);
}

static bool wait_until(atomic_int *value, int target, uint64_t ms) {
    uint64_t start = pd_monotonic_ms();
    while (atomic_load(value) < target) {
        if (pd_monotonic_ms() - start > ms) {
            return false;
        }
        pd_sleep_ms(1);
    }
    return true;
}

static void the_pool_runs_every_job_with_bounded_concurrency(void) {
    pd_worker_pool *pool = pd_worker_pool_new("pam-test-pool", 2);
    pool_probe probe = {0};
    for (int i = 0; i < 8; i++) {
        pd_worker_pool_run(pool, bounded_job, &probe);
    }
    CHECK(wait_until(&probe.done, 8, 5000));
    CHECK(atomic_load(&probe.peak) <= 2);
    CHECK(atomic_load(&probe.peak) >= 1);
    pd_worker_pool_free(pool);
}

typedef struct ordered {
    pd_mutex lock;
    int values[16];
    const char *labels[16];
    int count;
    atomic_int gate;
    atomic_int started;
    atomic_int cancelled;
} ordered;

typedef struct ordered_job {
    ordered *record;
    int value;
    const char *label;
    bool fail;
} ordered_job;

static void record_job(void *data, bool cancelled) {
    ordered_job *job = data;
    if (cancelled) {
        atomic_fetch_add(&job->record->cancelled, 1);
    } else if (!job->fail) {
        pd_mutex_lock(&job->record->lock);
        job->record->labels[job->record->count] = job->label;
        job->record->values[job->record->count++] = job->value;
        pd_mutex_unlock(&job->record->lock);
    }
    free(job);
}

static void gate_job(void *data, bool cancelled) {
    ordered *record = data;
    if (cancelled) {
        return;
    }
    atomic_store(&record->started, 1);
    uint64_t start = pd_monotonic_ms();
    while (!atomic_load(&record->gate) && pd_monotonic_ms() - start < 5000) {
        pd_sleep_ms(1);
    }
}

static ordered_job *job_of(ordered *record, int value, const char *label, bool fail) {
    ordered_job *job = pd_xcalloc(1, sizeof *job);
    job->record = record;
    job->value = value;
    job->label = label;
    job->fail = fail;
    return job;
}

static int recorded(ordered *record) {
    pd_mutex_lock(&record->lock);
    int count = record->count;
    pd_mutex_unlock(&record->lock);
    return count;
}

static bool wait_recorded(ordered *record, int count) {
    uint64_t start = pd_monotonic_ms();
    while (recorded(record) < count) {
        if (pd_monotonic_ms() - start > 5000) {
            return false;
        }
        pd_sleep_ms(1);
    }
    return true;
}

/* Rust: a_panicking_job_does_not_stop_the_pool (C has no panics: a job that
 * fails and returns early must not stop the jobs behind it). */
static void a_panicking_job_does_not_stop_the_pool(void) {
    pd_worker_pool *pool = pd_worker_pool_new("pam-test-panic", 1);
    ordered record = {0};
    pd_mutex_init(&record.lock);
    pd_worker_pool_run(pool, record_job, job_of(&record, -1, "failed", true));
    for (int value = 0; value < 3; value++) {
        pd_worker_pool_run(pool, record_job, job_of(&record, value, "", false));
    }
    CHECK(wait_recorded(&record, 3));
    CHECK(record.values[0] == 0 && record.values[1] == 1 && record.values[2] == 2);
    pd_worker_pool_free(pool);
    pd_mutex_destroy(&record.lock);
}

static void jobs_queued_on_a_dropped_pool_never_run(void) {
    pd_worker_pool *pool = pd_worker_pool_new("pam-test-drop", 1);
    ordered record = {0};
    pd_mutex_init(&record.lock);
    pd_worker_pool_run(pool, gate_job, &record);
    pd_worker_pool_run(pool, record_job, job_of(&record, 1, "", false));
    /* The first job holds the only thread; the second is still queued. */
    atomic_int *started = &record.started;
    CHECK(wait_until(started, 1, 5000));
    pd_worker_pool_free(pool);
    atomic_store(&record.gate, 1);
    pd_sleep_ms(30);
    CHECK(recorded(&record) == 0);
    CHECK(atomic_load(&record.cancelled) == 1);
    pd_sleep_ms(20); /* the gate job's thread leaves */
    pd_mutex_destroy(&record.lock);
}

static void higher_priorities_run_first(void) {
    pd_worker_pool *pool = pd_worker_pool_new("pam-test-priority", 1);
    ordered record = {0};
    pd_mutex_init(&record.lock);
    /* The first job holds the only thread while the others queue up. */
    pd_worker_pool_run(pool, gate_job, &record);
    CHECK(wait_until(&record.started, 1, 5000));
    static const struct {
        uint8_t priority;
        const char *label;
    } jobs[] = {{1, "low"}, {5, "high"}, {1, "low-2"}, {3, "middle"}};
    for (int i = 0; i < 4; i++) {
        pd_worker_pool_run_with_priority(pool, jobs[i].priority, record_job, job_of(&record, i, jobs[i].label, false));
    }
    atomic_store(&record.gate, 1);
    CHECK(wait_recorded(&record, 4));
    CHECK_STR(record.labels[0], "high");
    CHECK_STR(record.labels[1], "middle");
    CHECK_STR(record.labels[2], "low");
    CHECK_STR(record.labels[3], "low-2");
    pd_worker_pool_free(pool);
    pd_mutex_destroy(&record.lock);
}

static void idle_pool_threads_exit(void) {
    pd_worker_pool *pool = pd_worker_pool_new("pam-test-idle", 2);
    pd_worker_pool_set_idle_ms(pool, 20);
    pool_probe probe = {0};
    pd_worker_pool_run(pool, bounded_job, &probe);
    CHECK(wait_until(&probe.done, 1, 5000));
    uint64_t start = pd_monotonic_ms();
    while (pd_worker_pool_threads(pool) > 0 && pd_monotonic_ms() - start < 5000) {
        pd_sleep_ms(2);
    }
    CHECK(pd_worker_pool_threads(pool) == 0);
    /* A job after the threads left starts one again. */
    pd_worker_pool_run(pool, bounded_job, &probe);
    CHECK(wait_until(&probe.done, 2, 5000));
    pd_worker_pool_free(pool);
}

typedef struct memory_source {
    const uint8_t *bytes;
    size_t len, at;
} memory_source;

static long memory_read(void *context, void *buffer, size_t capacity, char **error) {
    memory_source *source = context;
    size_t n = source->len - source->at < capacity ? source->len - source->at : capacity;
    memcpy(buffer, source->bytes + source->at, n);
    source->at += n;
    return (long)n;
}

static bool memory_write(void *context, const void *bytes, size_t len, char **error) {
    pd_string_push(context, bytes, len);
    return true;
}

static void bounded_copies_stop_at_the_limit_and_on_cancel(void) {
    atomic_bool cancel = false;
    pd_string output = {0};
    uint64_t copied = 0;
    char *error = NULL;
    memory_source hello = {(const uint8_t *)"hello", 5, 0};
    CHECK(pd_copy_bounded(memory_read, &hello, memory_write, &output, 5, &cancel, NULL, NULL, &copied, &error) ==
          PD_COPY_OK);
    CHECK(copied == 5 && output.len == 5 && memcmp(output.ptr, "hello", 5) == 0);
    pd_string_free(&output);

    memory_source longer = {(const uint8_t *)"hello!", 6, 0};
    CHECK(pd_copy_bounded(memory_read, &longer, memory_write, &output, 5, &cancel, NULL, NULL, &copied, &error) ==
          PD_COPY_TOO_LARGE);
    CHECK(output.len == 0);

    atomic_store(&cancel, true);
    memory_source again = {(const uint8_t *)"hello", 5, 0};
    CHECK(pd_copy_bounded(memory_read, &again, memory_write, &output, 5, &cancel, NULL, NULL, &copied, &error) ==
          PD_COPY_CANCELLED);
    pd_string_free(&output);
}

static void required_text_names_the_missing_key(void) {
    pd_wiremap request = {0};
    pd_wiremap_insert_text(&request, "path", pd_str_c("a.txt"));
    pd_wiremap_insert_integer(&request, "size", 3);
    pd_str text;
    char *error = NULL;
    CHECK(pd_required_text(&request, "path", &text, &error) && pd_str_eq_c(text, "a.txt"));
    CHECK(!pd_required_text(&request, "size", &text, &error));
    CHECK_STR(error, "Missing text field size");
    free(error);
    CHECK(!pd_required_text(&request, "data", &text, &error));
    CHECK_STR(error, "Missing text field data");
    free(error);
    pd_wiremap_free(&request);
}

/* ---- channel.rs ------------------------------------------------------------------ */

typedef struct read_result {
    bool ready;
    bool ok;
    int value;
    const char *error;
} read_result;

static void int_answer(void *context, const uint8_t *value, size_t len, const char *error) {
    read_result *result = context;
    result->ready = true;
    result->ok = error == NULL;
    result->error = error;
    if (!error && len == sizeof(int)) {
        memcpy(&result->value, value, sizeof(int));
    }
}

static void offer(pd_watch_channel *channel, int value) { pd_watch_offer(channel, (const uint8_t *)&value, sizeof value); }
static void finish(pd_watch_channel *channel, int value) {
    pd_watch_finish(channel, (const uint8_t *)&value, sizeof value);
}

static void read_into(pd_watch_channel *channel, read_result *result) {
    memset(result, 0, sizeof *result);
    pd_watch_reader reader = {int_answer, NULL, result};
    pd_watch_next(channel, reader);
}

/* `now`: a read answered at once (`ready` false when it parked). */
static read_result now(pd_watch_channel *channel) {
    static read_result parked[64];
    static size_t used;
    read_result *slot = &parked[used++ % 64];
    read_into(channel, slot);
    return *slot;
}

static bool is_value(read_result r, int value) { return r.ready && r.ok && r.value == value; }
static bool is_error(read_result r, const char *error) { return r.ready && !r.ok && strcmp(r.error, error) == 0; }

static void queued_values_are_read_in_order(void) {
    pd_watch_channel *channel = pd_watch_new();
    offer(channel, 1);
    offer(channel, 2);
    CHECK(is_value(now(channel), 1));
    CHECK(is_value(now(channel), 2));
    pd_watch_release(channel);
}

static void the_oldest_value_is_dropped_when_the_queue_is_full(void) {
    pd_watch_channel *channel = pd_watch_new();
    for (int value = 1; value <= 6; value++) {
        offer(channel, value);
    }
    for (int value = 3; value <= 6; value++) {
        CHECK(is_value(now(channel), value));
    }
    /* Nothing is left: the next read parks. */
    CHECK(!now(channel).ready);
    pd_watch_release(channel);
}

static void a_parked_reader_receives_the_next_value(void) {
    pd_watch_channel *channel = pd_watch_new();
    read_result parked;
    read_into(channel, &parked);
    CHECK(!parked.ready);
    offer(channel, 7);
    CHECK(is_value(parked, 7));
    /* The value went to the reader, not to the queue. */
    read_result next;
    read_into(channel, &next);
    CHECK(!next.ready);
    pd_watch_release(channel);
}

static void a_second_concurrent_read_fails(void) {
    pd_watch_channel *channel = pd_watch_new();
    read_result parked;
    read_into(channel, &parked);
    CHECK(is_error(now(channel), PD_WATCH_PENDING_READ));
    offer(channel, 1);
    CHECK(is_value(parked, 1));
    pd_watch_release(channel);
}

static void closing_fails_the_parked_reader_and_later_reads(void) {
    pd_watch_channel *channel = pd_watch_new();
    read_result parked;
    read_into(channel, &parked);
    pd_watch_close(channel);
    CHECK(is_error(parked, PD_WATCH_STOPPED));
    CHECK(is_error(now(channel), PD_WATCH_CLOSED));
    CHECK(pd_watch_is_closed(channel));
    /* Closing twice and offering afterwards are harmless. */
    pd_watch_close(channel);
    offer(channel, 1);
    CHECK(is_error(now(channel), PD_WATCH_CLOSED));
    pd_watch_release(channel);
}

static void closing_discards_queued_values(void) {
    pd_watch_channel *channel = pd_watch_new();
    offer(channel, 1);
    pd_watch_close(channel);
    CHECK(is_error(now(channel), PD_WATCH_CLOSED));
    pd_watch_release(channel);
}

static void the_terminal_value_survives_a_full_queue_and_closes_the_channel(void) {
    pd_watch_channel *channel = pd_watch_new();
    for (int value = 1; value <= 4; value++) {
        offer(channel, value);
    }
    finish(channel, 99);
    /* Offers after the terminal value cannot push it out. */
    for (int value = 100; value < 110; value++) {
        offer(channel, value);
    }
    CHECK(is_value(now(channel), 2));
    CHECK(is_value(now(channel), 3));
    CHECK(is_value(now(channel), 4));
    CHECK(is_value(now(channel), 99));
    CHECK(is_error(now(channel), PD_WATCH_CLOSED));
    pd_watch_release(channel);
}

static void a_terminal_value_delivered_to_a_parked_reader_closes_the_channel(void) {
    pd_watch_channel *channel = pd_watch_new();
    read_result parked;
    read_into(channel, &parked);
    finish(channel, 5);
    CHECK(is_value(parked, 5));
    CHECK(is_error(now(channel), PD_WATCH_CLOSED));
    pd_watch_release(channel);
}

typedef struct producer {
    pd_watch_channel *channel;
    atomic_int asked;
    atomic_int finished;
} producer;

static void produce(void *argument) {
    producer *p = argument;
    for (int value = 0; value <= 200; value++) {
        /* One value per read: wait until the reader asked for the next. */
        uint64_t start = pd_monotonic_ms();
        while (atomic_load(&p->asked) <= value && pd_monotonic_ms() - start < 5000) {
            pd_sleep_ms(0);
        }
        if (value == 200) {
            finish(p->channel, -1);
        } else {
            offer(p->channel, value);
        }
    }
    atomic_store(&p->finished, 1);
}

typedef struct mailbox {
    pd_mutex lock;
    read_result result;
} mailbox;

static void mailbox_answer(void *context, const uint8_t *value, size_t len, const char *error) {
    mailbox *box = context;
    pd_mutex_lock(&box->lock);
    int_answer(&box->result, value, len, error);
    pd_mutex_unlock(&box->lock);
}

static void producers_and_readers_on_different_threads_lose_nothing_in_order(void) {
    producer p = {pd_watch_retain(pd_watch_new()), 0, 0};
    pd_watch_release(p.channel); /* the retain above keeps one reference */
    CHECK(pd_thread_spawn("pam-test-produce", produce, &p));
    int seen[200];
    int count = 0;
    bool in_order = true;
    mailbox box;
    pd_mutex_init(&box.lock);
    for (;;) {
        memset(&box.result, 0, sizeof box.result);
        pd_watch_reader reader = {mailbox_answer, NULL, &box};
        pd_watch_next(p.channel, reader);
        atomic_fetch_add(&p.asked, 1);
        uint64_t start = pd_monotonic_ms();
        read_result result;
        for (;;) {
            pd_mutex_lock(&box.lock);
            result = box.result;
            pd_mutex_unlock(&box.lock);
            if (result.ready || pd_monotonic_ms() - start > 5000) {
                break;
            }
            pd_sleep_ms(0);
        }
        CHECK(result.ready && result.ok);
        if (!result.ready || !result.ok || result.value == -1) {
            break;
        }
        if (count < 200) {
            in_order = in_order && result.value == count;
            seen[count++] = result.value;
        }
    }
    CHECK(count == 200 && in_order);
    (void)seen;
    CHECK(wait_until(&p.finished, 1, 5000));
    CHECK(is_error(now(p.channel), PD_WATCH_CLOSED));
    pd_watch_release(p.channel);
    pd_mutex_destroy(&box.lock);
}

static void events_answer_module_replies(void) {
    pd_watch_channel *channel = pd_watch_new();
    pd_wiremap state = {0};
    pd_wiremap_insert_integer(&state, "state", 1);
    size_t len = 0;
    uint8_t *bytes = pd_wiremap_encode(&state, &len);
    pd_watch_offer(channel, bytes, len);
    free(bytes);
    pd_wiremap_free(&state);
    pd_watch_next_reply(channel, new_reply(101));
    answer first = wait_answer(101, 0);
    int64_t value = 0;
    CHECK(first.status == PD_MODULE_SUCCESS && answer_integer(first, "state", &value) && value == 1);
    answer_free(&first);

    pd_watch_next_reply(channel, new_reply(102));
    pd_watch_next_reply(channel, new_reply(103));
    answer second = wait_answer(103, 0);
    CHECK(answer_is(second, PD_MODULE_FAILURE, PD_WATCH_PENDING_READ));
    answer_free(&second);
    pd_watch_close(channel);
    answer parked = wait_answer(102, 0);
    CHECK(answer_is(parked, PD_MODULE_FAILURE, PD_WATCH_STOPPED));
    answer_free(&parked);
    /* A read parked when the channel goes away is dropped, not answered. */
    pd_watch_channel *other = pd_watch_new();
    pd_watch_next_reply(other, new_reply(104));
    pd_watch_release(other);
    answer dropped = wait_answer(104, 0);
    CHECK(!dropped.ready);
    pd_watch_release(channel);
}

/* ---- storage.rs ------------------------------------------------------------------ */

static void keys_follow_the_sdk_format(void) {
    CHECK(pd_storage_valid_key(pd_str_c("session.user-1_token")));
    CHECK(!pd_storage_valid_key(pd_str_c("")));
    CHECK(!pd_storage_valid_key(pd_str_c("a/b")));
    char key[130];
    memset(key, 'k', 129);
    key[129] = 0;
    CHECK(!pd_storage_valid_key(pd_str_c(key)));
}

static char *temporary_directory(const char *name) {
    char path[256];
    snprintf(path, sizeof path, "%s/%s-%ld", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", name, (long)getpid());
    return pd_xstrndup(path, strlen(path));
}

static void remove_tree(const char *path) {
    char command[512];
    snprintf(command, sizeof command, "rm -rf '%s'", path);
    if (system(command) != 0) {
        fprintf(stderr, "  could not remove %s\n", path);
    }
}

static void atomic_writes_replace_the_file(void) {
    char *directory = temporary_directory("pam-storage-test");
    char *path = pd_path_join(directory, "nested/storage.json");
    CHECK(pd_write_atomically(path, (const uint8_t *)"{\"a\":\"1\"}", 9));
    CHECK(pd_write_atomically(path, (const uint8_t *)"{\"a\":\"2\"}", 9));
    uint8_t *bytes = NULL;
    size_t len = 0;
    CHECK(pd_read_file(path, &bytes, &len) && len == 9 && memcmp(bytes, "{\"a\":\"2\"}", 9) == 0);
    free(bytes);
    /* Through the module: values load from the file and commit back. */
    char *data = pd_path_join(directory, "nested");
    pd_host_module *storage = pd_storage_module_new(data);
    pd_wiremap request = {0};
    pd_wiremap_insert_text(&request, "key", pd_str_c("a"));
    call(storage, "get", &request, 201);
    answer got = wait_answer(201, 5000);
    char *value = answer_text(got, "value");
    CHECK_STR(value, "2");
    free(value);
    answer_free(&got);
    pd_wiremap_insert_text(&request, "key", pd_str_c("b"));
    pd_wiremap_insert_text(&request, "value", pd_str_c("x\"\n\xC3\xA9"));
    call(storage, "set", &request, 202);
    answer set = wait_answer(202, 5000);
    CHECK(answer_is(set, PD_MODULE_SUCCESS, ""));
    answer_free(&set);
    CHECK(pd_read_file(path, &bytes, &len));
    const char *expected = "{\"a\":\"2\",\"b\":\"x\\\"\\n\xC3\xA9\"}";
    CHECK(len == strlen(expected) && memcmp(bytes, expected, len) == 0);
    free(bytes);
    storage->free(storage);
    /* A fresh module reads both back. */
    storage = pd_storage_module_new(data);
    call(storage, "get", &request, 203);
    got = wait_answer(203, 5000);
    value = answer_text(got, "value");
    CHECK_STR(value, "x\"\n\xC3\xA9");
    free(value);
    answer_free(&got);
    storage->free(storage);
    pd_wiremap_free(&request);
    remove_tree(directory);
    free(data);
    free(path);
    free(directory);
}

#if !defined(_WIN32)
static unsigned mode_of(const char *path) {
    struct stat info;
    return stat(path, &info) == 0 ? (unsigned)(info.st_mode & 07777) : 0xffffu;
}

/* Board #193: with umask 022, what the app stores is the user's alone:
 * storage.json 0600, the data directory and pam-files (and what Files
 * creates in it) 0700, a pam-files an older release left 0755 tightened,
 * and the parent the app did not create keeps its 0755. */
static void app_data_is_private_to_the_user(void) {
    mode_t previous = umask(022);
    char *directory = temporary_directory("pam-private-data");
    remove_tree(directory);
    CHECK(mkdir(directory, 0755) == 0);
    char *data = pd_path_join(directory, "data");
    pd_host_module *storage = pd_storage_module_new(data);
    pd_wiremap request = {0};
    pd_wiremap_insert_text(&request, "key", pd_str_c("token"));
    pd_wiremap_insert_text(&request, "value", pd_str_c("v"));
    call(storage, "set", &request, 211);
    answer set = wait_answer(211, 5000);
    CHECK(answer_is(set, PD_MODULE_SUCCESS, ""));
    answer_free(&set);
    storage->free(storage);
    pd_wiremap_free(&request);
    char *json = pd_path_join(data, "storage.json");
    CHECK(mode_of(json) == 0600);
    CHECK(mode_of(data) == 0700);
    CHECK(mode_of(directory) == 0755);

    char *files_root = pd_path_join(data, PD_SANDBOX_DIRECTORY);
    CHECK(mkdir(files_root, 0755) == 0);
    pd_http no_network = {0};
    pd_host_module *files = pd_files_module_new(data, directory, no_network);
    pd_wiremap write = {0};
    pd_wiremap_insert_text(&write, "path", pd_str_c("notes/today.txt"));
    pd_wiremap_insert_text(&write, "data", pd_str_c("aGk="));
    call(files, "write", &write, 212);
    answer wrote = wait_answer(212, 5000);
    CHECK(answer_is(wrote, PD_MODULE_SUCCESS, ""));
    answer_free(&wrote);
    files->free(files);
    pd_wiremap_free(&write);
    char *notes = pd_path_join(files_root, "notes");
    CHECK(mode_of(files_root) == 0700);
    CHECK(mode_of(notes) == 0700);

    remove_tree(directory);
    free(notes);
    free(files_root);
    free(json);
    free(data);
    free(directory);
    umask(previous);
}

/* The temporary of an atomic write is never followed: a link planted where
 * it goes fails the write and leaves both the link's target and the file
 * alone. A regular file left there by a crashed process is replaced. */
static void atomic_writes_never_follow_a_link_at_the_temporary(void) {
    char *directory = temporary_directory("pam-atomic-link");
    remove_tree(directory);
    CHECK(mkdir(directory, 0700) == 0);
    char *path = pd_path_join(directory, "storage.json");
    char *victim = pd_path_join(directory, "victim");
    char leaf[64];
    snprintf(leaf, sizeof leaf, "storage.tmp-%ld", (long)getpid());
    char *temporary = pd_path_join(directory, leaf);
    CHECK(pd_write_atomically(path, (const uint8_t *)"old", 3));
    CHECK(pd_write_atomically(victim, (const uint8_t *)"victim", 6));
    CHECK(symlink(victim, temporary) == 0);
    CHECK(!pd_write_atomically(path, (const uint8_t *)"new", 3));
    uint8_t *bytes = NULL;
    size_t len = 0;
    CHECK(pd_read_file(victim, &bytes, &len) && len == 6 && memcmp(bytes, "victim", 6) == 0);
    free(bytes);
    CHECK(pd_read_file(path, &bytes, &len) && len == 3 && memcmp(bytes, "old", 3) == 0);
    free(bytes);
    struct stat info;
    CHECK(lstat(temporary, &info) == 0 && S_ISLNK(info.st_mode));
    CHECK(unlink(temporary) == 0);
    /* A stale temporary (same pid, an earlier process): replaced. */
    CHECK(pd_write_atomically(victim, (const uint8_t *)"x", 1));
    CHECK(rename(victim, temporary) == 0);
    CHECK(pd_write_atomically(path, (const uint8_t *)"new", 3));
    CHECK(pd_read_file(path, &bytes, &len) && len == 3 && memcmp(bytes, "new", 3) == 0);
    free(bytes);
    CHECK(lstat(temporary, &info) != 0 && errno == ENOENT);
    remove_tree(directory);
    free(temporary);
    free(victim);
    free(path);
    free(directory);
}
#endif

/* ---- system.rs ------------------------------------------------------------------- */

static void only_safe_schemes_open(void) {
    CHECK(pd_can_open_url(pd_str_c("https://pam.dev/docs")));
    CHECK(pd_can_open_url(pd_str_c("mailto:hi@example.com")));
    CHECK(!pd_can_open_url(pd_str_c("file:///etc/passwd")));
    CHECK(!pd_can_open_url(pd_str_c("javascript:alert(1)")));
    CHECK(!pd_can_open_url(pd_str_c("https:")));
    CHECK(!pd_can_open_url(pd_str_c("no scheme")));
}

static void write_bytes(const char *directory, const char *name, size_t len) {
    char *path = pd_path_join(directory, name);
    uint8_t zeros[64] = {0};
    CHECK(pd_write_atomically(path, zeros, len));
    free(path);
}

static int64_t cache_value(pd_host_module *cache, const char *method, const char *key, uint64_t id, bool preserve,
                           bool with_flag) {
    pd_wiremap request = {0};
    if (with_flag) {
        pd_wiremap_insert_boolean(&request, "preserveOffline", preserve);
    }
    call(cache, method, &request, id);
    pd_wiremap_free(&request);
    answer a = wait_answer(id, 0);
    int64_t value = -1;
    answer_integer(a, key, &value);
    answer_free(&a);
    return value;
}

static void cache_usage_counts_and_clear_keeps_pinned_media(void) {
    char *root = temporary_directory("pam-cache-test");
    remove_tree(root);
    char *images = pd_path_join(root, PD_IMAGE_CACHE_DIRECTORY);
    char *media = pd_path_join(root, PD_MEDIA_CACHE_DIRECTORY);
    write_bytes(images, "a.bin", 10);
    write_bytes(media, "song.media", 20);
    write_bytes(media, "song.pin", 0);
    write_bytes(media, "clip.media", 30);
    pd_host_module *cache = pd_cache_module_new(root);
    CHECK(cache_value(cache, "usage", "totalBytes", 301, false, false) == 60);
    CHECK(cache_value(cache, "usage", "fileCount", 302, false, false) == 4);
    CHECK(cache_value(cache, "clear", "freedBytes", 303, true, false) == 40);
    CHECK(cache_value(cache, "usage", "imageBytes", 304, false, false) == 0);
    CHECK(cache_value(cache, "usage", "mediaBytes", 305, false, false) == 20);
    CHECK(cache_value(cache, "clear", "totalBytes", 306, false, true) == 0);
    cache->free(cache);
    remove_tree(root);
    free(images);
    free(media);
    free(root);
}

static void locale_is_a_bcp47_tag(void) {
    char *tag = pd_locale_tag();
    CHECK(!strchr(tag, '_') && !strchr(tag, '.') && tag[0] != 0);
    free(tag);
}

/* ---- probe.rs ------------------------------------------------------------------ */

static void reports_a_coherent_status(void) {
    pd_device_status status = pd_probe_status();
    CHECK(status.battery_level == -1.0 || (status.battery_level >= 0.0 && status.battery_level <= 1.0));
    CHECK(status.network >= PD_NETWORK_NONE && status.network <= PD_NETWORK_OTHER);
}

static void finds_the_interfaces_with_a_default_route(void) {
    const char *ipv4 = "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT\n"
                       "d0\t00000000\t0100FE0A\t0003\t0\t0\t0\t00000000\t0\t0\t0\n"
                       "d0\t0000FE0A\t00000000\t0001\t0\t0\t0\t00FFFFFF\t0\t0\t0\n"
                       "docker0\t000011AC\t00000000\t0001\t0\t0\t0\t0000FFFF\t0\t0\t0\n";
    const char *ipv6 = "00000000000000000000000000000000 00 00000000000000000000000000000000 00 "
                       "fe800000000000000000000000000001 00000400 00000001 00000000 00000003 wg0\n"
                       "00000000000000000000000000000000 00 00000000000000000000000000000000 00 "
                       "00000000000000000000000000000000 ffffffff 00000001 00000000 00200200 lo\n"
                       "fe800000000000000000000000000000 40 00000000000000000000000000000000 00 "
                       "00000000000000000000000000000000 00000100 00000001 00000000 00000001 d0\n";
    pd_string names = {0};
    size_t count = pd_probe_default_route_interfaces(pd_str_c(ipv4), pd_str_c(ipv6), &names);
    CHECK(count == 2);
    CHECK(names.len == 7 && memcmp(names.ptr, "d0\0wg0\0", 7) == 0);
    pd_string_free(&names);
}

static void reads_the_macos_power_report(void) {
    double level;
    bool charging;
    pd_probe_parse_battery(pd_str_c("Now drawing from 'AC Power'\n -InternalBattery-0 (id=4653155)\t85%; charging; "
                                    "1:02 remaining present: true\n"),
                           &level, &charging);
    CHECK(level == 0.85 && charging);
    pd_probe_parse_battery(pd_str_c("Now drawing from 'Battery Power'\n -InternalBattery-0 (id=4653155)\t7%; "
                                    "discharging; 0:21 remaining present: true\n"),
                           &level, &charging);
    CHECK(level == 0.07 && !charging);
    pd_probe_parse_battery(pd_str_c(" -InternalBattery-0 (id=1)\t100%; charged; 0:00 remaining present: true"), &level,
                           &charging);
    CHECK(level == 1.0 && charging);
    pd_probe_parse_battery(pd_str_c("Now drawing from 'AC Power'\n"), &level, &charging);
    CHECK(level == -1.0 && !charging);

    CHECK(pd_probe_parse_low_power(pd_str_c("Battery Power:\n lowpowermode         1\n sleep                1\n")));
    CHECK(!pd_probe_parse_low_power(pd_str_c(" lowpowermode         0\n")));
    CHECK(!pd_probe_parse_low_power(pd_str_c(" sleep 1\n")));
}

static void tells_wifi_from_wired_ports_on_macos(void) {
    pd_str ports = pd_str_c("Hardware Port: Ethernet Adapter (en4)\nDevice: en4\nEthernet Address: aa\n\nHardware "
                            "Port: Wi-Fi\nDevice: en0\nEthernet Address: bb\n\nHardware Port: Thunderbolt "
                            "Bridge\nDevice: bridge0\n");
    CHECK(pd_probe_is_wifi(ports, pd_str_c("en0")));
    CHECK(!pd_probe_is_wifi(ports, pd_str_c("en4")));
    CHECK(!pd_probe_is_wifi(ports, pd_str_c("utun3")));
}

/* ---- module behaviour through replies ------------------------------------------------------ */

static void timers_answer_in_deadline_order_and_cancel(void) {
    pd_host_module *timers = pd_timers_module_new();
    pd_wiremap request = {0};
    pd_wiremap_insert_integer(&request, "milliseconds", 40);
    pd_wiremap_insert_integer(&request, "timer", 7);
    call(timers, "after", &request, 401);
    /* Re-arming timer 7 drops the first delay unanswered. */
    pd_wiremap_insert_integer(&request, "milliseconds", 10);
    call(timers, "after", &request, 402);
    pd_wiremap_free(&request);
    pd_wiremap_insert_integer(&request, "milliseconds", 0);
    call(timers, "after", &request, 403);
    answer quick = wait_answer(403, 5000);
    CHECK(answer_is(quick, PD_MODULE_SUCCESS, ""));
    answer rearmed = wait_answer(402, 5000);
    CHECK(answer_is(rearmed, PD_MODULE_SUCCESS, ""));
    answer replaced = wait_answer(401, 80);
    CHECK(!replaced.ready);
    pd_wiremap_free(&request);
    pd_wiremap_insert_integer(&request, "milliseconds", 60000);
    pd_wiremap_insert_integer(&request, "timer", 9);
    call(timers, "after", &request, 404);
    pd_wiremap_free(&request);
    pd_wiremap_insert_integer(&request, "timer", 9);
    call(timers, "cancel", &request, 405);
    answer cancelled = wait_answer(404, 1000);
    CHECK(answer_is(cancelled, PD_MODULE_FAILURE, "Timer cancelled"));
    answer done = wait_answer(405, 1000);
    CHECK(answer_is(done, PD_MODULE_SUCCESS, ""));
    call(timers, "cancel", NULL, 406);
    answer missing = wait_answer(406, 1000);
    CHECK(answer_is(missing, PD_MODULE_FAILURE, "Timer id is required"));
    call(timers, "every", NULL, 407);
    answer unknown = wait_answer(407, 1000);
    CHECK(answer_is(unknown, PD_MODULE_FAILURE, "Unknown timers method every"));
    /* Reset drops pending delays; free ends the thread. */
    pd_wiremap_free(&request);
    pd_wiremap_insert_integer(&request, "milliseconds", 60000);
    call(timers, "after", &request, 408);
    timers->reset(timers);
    answer reset = wait_answer(408, 20);
    CHECK(!reset.ready);
    call(timers, "after", &request, 409);
    timers->free(timers);
    pd_sleep_ms(10);
    pd_wiremap_free(&request);
    answer_free(&quick);
    answer_free(&rearmed);
    answer_free(&cancelled);
    answer_free(&done);
    answer_free(&missing);
    answer_free(&unknown);
}

static void links_are_queued_and_delivered_to_one_listener(void) {
    pd_host_module *linking = pd_linking_new("  pam://start  ");
    call(linking, "initialUrl", NULL, 501);
    answer initial = wait_answer(501, 0);
    char *url = answer_text(initial, "url");
    CHECK_STR(url, "  pam://start  ");
    free(url);
    call(linking, "initialUrl", NULL, 502);
    answer second = wait_answer(502, 0);
    url = answer_text(second, "url");
    CHECK_STR(url, "");
    free(url);
    call(linking, "nextUrl", NULL, 503);
    call(linking, "nextUrl", NULL, 504);
    answer busy = wait_answer(504, 0);
    CHECK(answer_is(busy, PD_MODULE_FAILURE, "Only one deep-link listener can wait at a time"));
    pd_linking_deliver(linking, pd_str_c("  pam://a "));
    answer parked = wait_answer(503, 0);
    url = answer_text(parked, "url");
    CHECK_STR(url, "pam://a");
    free(url);
    for (int i = 0; i < 40; i++) {
        char link[32];
        snprintf(link, sizeof link, "pam://%d", i);
        pd_linking_deliver(linking, pd_str_c(link));
    }
    pd_linking_deliver(linking, pd_str_c("   "));
    call(linking, "nextUrl", NULL, 505);
    answer oldest = wait_answer(505, 0);
    url = answer_text(oldest, "url");
    CHECK_STR(url, "pam://8");
    free(url);
    call(linking, "nextUrl", NULL, 506);
    answer next = wait_answer(506, 0);
    url = answer_text(next, "url");
    CHECK_STR(url, "pam://9");
    free(url);
    linking->free(linking);
    answer_free(&initial);
    answer_free(&second);
    answer_free(&busy);
    answer_free(&parked);
    answer_free(&oldest);
    answer_free(&next);
}

static void device_status_and_watch(void) {
    pd_host_module *device = pd_device_module_new();
    call(device, "status", NULL, 601);
    answer status = wait_answer(601, 0);
    int64_t network = 0;
    CHECK(answer_integer(status, "networkType", &network) && network >= 1 && network <= 5);
    pd_wiremap request = {0};
    pd_wiremap_insert_integer(&request, "intervalMs", 10);
    call(device, "watch", &request, 602);
    answer watch = wait_answer(602, 0);
    int64_t id = 0;
    CHECK(answer_integer(watch, "subscription", &id) && id == 1);
    pd_wiremap_free(&request);
    pd_wiremap_insert_integer(&request, "subscription", id);
    call(device, "next", &request, 603);
    answer first = wait_answer(603, 0);
    CHECK(first.ready && first.status == PD_MODULE_SUCCESS && first.len == status.len &&
          memcmp(first.payload, status.payload, status.len) == 0);
    /* Unchanged: the second read parks; a third one fails. */
    call(device, "next", &request, 604);
    call(device, "next", &request, 605);
    answer third = wait_answer(605, 0);
    CHECK(answer_is(third, PD_MODULE_FAILURE, "Observation already has a pending read"));
    call(device, "stop", &request, 606);
    answer parked = wait_answer(604, 0);
    CHECK(answer_is(parked, PD_MODULE_FAILURE, "Observation stopped"));
    answer stopped = wait_answer(606, 0);
    CHECK(answer_is(stopped, PD_MODULE_SUCCESS, ""));
    call(device, "next", &request, 607);
    answer unknown = wait_answer(607, 0);
    CHECK(answer_is(unknown, PD_MODULE_FAILURE, "Unknown device subscription"));
    pd_sleep_ms(30); /* the polling thread sees no subscription and ends */
    device->free(device);
    pd_wiremap_free(&request);
    answer_free(&status);
    answer_free(&watch);
    answer_free(&first);
    answer_free(&third);
    answer_free(&parked);
    answer_free(&stopped);
    answer_free(&unknown);
}

static void serial_jobs_run_in_order_and_survive_the_worker(void) {
    pd_serial_worker *worker = pd_serial_worker_new("pam-test-serial");
    pd_serial_worker_set_idle_ms(worker, 20);
    ordered record = {0};
    pd_mutex_init(&record.lock);
    for (int value = 0; value < 5; value++) {
        pd_serial_worker_run(worker, record_job, job_of(&record, value, "", false));
    }
    CHECK(wait_recorded(&record, 5));
    for (int i = 0; i < 5; i++) {
        CHECK(record.values[i] == i);
    }
    uint64_t start = pd_monotonic_ms();
    while (pd_serial_worker_running(worker) && pd_monotonic_ms() - start < 5000) {
        pd_sleep_ms(2);
    }
    CHECK(!pd_serial_worker_running(worker));
    pd_serial_worker_run(worker, gate_job, &record);
    pd_serial_worker_run(worker, record_job, job_of(&record, 5, "", false));
    pd_serial_worker_free(worker);
    atomic_store(&record.gate, 1);
    CHECK(wait_recorded(&record, 6));
    pd_sleep_ms(10);
    pd_mutex_destroy(&record.lock);
}

typedef struct collector {
    const char **names;
    pd_host_module **modules;
    size_t count;
} collector;

static void collect_module(void *context, const char *name, pd_host_module *module) {
    collector *c = context;
    c->names[c->count] = name;
    c->modules[c->count++] = module;
}

static void core_modules_are_created_in_registration_order(void) {
    const char *names[8];
    pd_host_module *modules[8];
    collector c = {names, modules, 0};
    pd_host_module *linking = NULL;
    pd_core_modules_create("/nonexistent/data", "/nonexistent/cache", NULL, collect_module, &c, &linking);
    CHECK(c.count == 8);
    CHECK_STR(names[0], "timers");
    CHECK_STR(names[4], "linking");
    CHECK(modules[4] == linking);
    CHECK_STR(names[7], "toast");
    call(modules[3], "status", NULL, 701); /* permissions */
    answer missing = wait_answer(701, 0);
    CHECK(answer_is(missing, PD_MODULE_FAILURE, "Missing permission kind"));
    answer_free(&missing);
    for (size_t i = 0; i < c.count; i++) {
        modules[i]->free(modules[i]);
    }
}

/* ---- files: content across the bridge --------------------------------------------- */

static answer bridge_write(pd_host_module *files, const char *path, const uint8_t *bytes, size_t len, uint64_t id) {
    pd_string data = {0};
    pd_base64_encode(&data, bytes, len);
    pd_wiremap request = {0};
    pd_wiremap_insert_text(&request, "path", pd_str_c(path));
    pd_wiremap_insert_text(&request, "data", pd_string_view(&data));
    call(files, "write", &request, id);
    pd_wiremap_free(&request);
    pd_string_free(&data);
    return wait_answer(id, 5000);
}

static void file_contents_cross_the_bridge_up_to_the_documented_limit(void) {
    char template[] = "/tmp/pd-files-limit-XXXXXX";
    char *root = mkdtemp(template);
    CHECK(root != NULL);
    pd_host_module *files = pd_files_module_new(root, root, (pd_http){0});
    size_t max = PD_FILES_MAX_CONTENT_BYTES;
    uint8_t *bytes = pd_xmalloc(max + 1);
    for (size_t i = 0; i <= max; i++) {
        bytes[i] = (uint8_t)(i * 31 + 7);
    }
    answer written = bridge_write(files, "limit.bin", bytes, max, 900);
    CHECK(written.ready && written.status == PD_MODULE_SUCCESS);
    answer_free(&written);
    answer over = bridge_write(files, "over.bin", bytes, max + 1, 901);
    CHECK(answer_is(over, PD_MODULE_FAILURE, PD_FILES_CONTENT_LIMIT));
    answer_free(&over);

    pd_wiremap request = {0};
    pd_wiremap_insert_text(&request, "path", pd_str_c("limit.bin"));
    call(files, "read", &request, 902);
    pd_wiremap_free(&request);
    answer read = wait_answer(902, 5000);
    char *encoded = answer_text(read, "data");
    uint8_t *decoded = NULL;
    size_t decoded_len = 0;
    CHECK(read.status == PD_MODULE_SUCCESS && encoded != NULL &&
          pd_base64_decode(pd_str_c(encoded), &decoded, &decoded_len));
    CHECK(decoded_len == max && decoded != NULL && memcmp(decoded, bytes, max) == 0);
    free(decoded);
    free(encoded);
    answer_free(&read);

    /* A file that grew past the limit inside the sandbox (a copy, a download). */
    char *sandbox = pd_sandbox_root(root);
    char big[1100];
    snprintf(big, sizeof big, "%s/big.bin", sandbox);
    FILE *file = fopen(big, "wb");
    CHECK(file != NULL && fwrite(bytes, 1, max + 1, file) == max + 1);
    if (file) {
        fclose(file);
    }
    request = (pd_wiremap){0};
    pd_wiremap_insert_text(&request, "path", pd_str_c("big.bin"));
    call(files, "read", &request, 903);
    pd_wiremap_free(&request);
    answer refused = wait_answer(903, 5000);
    CHECK(answer_is(refused, PD_MODULE_FAILURE, PD_FILES_CONTENT_LIMIT));
    answer_free(&refused);

    /* With the longest path the sandbox accepts, a write at the limit is
     * still one wire map (what PHP sends; Wire::map refuses anything larger). */
    char path[4097];
    memset(path, 'p', 4096);
    path[4096] = '\0';
    pd_string data = {0};
    pd_base64_encode(&data, bytes, max);
    request = (pd_wiremap){0};
    pd_wiremap_insert_text(&request, "path", pd_str_c(path));
    pd_wiremap_insert_text(&request, "data", pd_string_view(&data));
    size_t encoded_len = 0;
    uint8_t *encoded_request = pd_wiremap_encode(&request, &encoded_len);
    CHECK(encoded_request != NULL && encoded_len <= PD_MAX_WIRE_MAP_BYTES);
    free(encoded_request);
    pd_wiremap_free(&request);
    pd_string_free(&data);

    files->free(files);
    free(bytes);
    char command[1200];
    snprintf(command, sizeof command, "rm -rf '%s'", root);
    CHECK(system(command) == 0);
    free(sandbox);
}

static void setup(void) {
    if (!INBOX) {
        INBOX = pd_inbox_new(NULL, NULL);
    }
}

static void teardown_inbox(void) {
    pd_inbound_list_free(pd_inbox_take(INBOX));
    pd_inbound_list_free(held);
    held = NULL;
    pd_inbox_release(INBOX);
    INBOX = NULL;
}

static void run_setup(void) { setup(); }

const pd_test pd_modules_tests[] = {
    {"setup", run_setup},
    {"languages_follow_the_primary_subtag", languages_follow_the_primary_subtag},
    {"hex_and_digest_are_lower_case", hex_and_digest_are_lower_case},
    {"uuids_are_version_four_and_distinct", uuids_are_version_four_and_distinct},
    {"the_pool_runs_every_job_with_bounded_concurrency", the_pool_runs_every_job_with_bounded_concurrency},
    {"a_panicking_job_does_not_stop_the_pool", a_panicking_job_does_not_stop_the_pool},
    {"jobs_queued_on_a_dropped_pool_never_run", jobs_queued_on_a_dropped_pool_never_run},
    {"higher_priorities_run_first", higher_priorities_run_first},
    {"idle_pool_threads_exit", idle_pool_threads_exit},
    {"bounded_copies_stop_at_the_limit_and_on_cancel", bounded_copies_stop_at_the_limit_and_on_cancel},
    {"required_text_names_the_missing_key", required_text_names_the_missing_key},
    {"queued_values_are_read_in_order", queued_values_are_read_in_order},
    {"the_oldest_value_is_dropped_when_the_queue_is_full", the_oldest_value_is_dropped_when_the_queue_is_full},
    {"a_parked_reader_receives_the_next_value", a_parked_reader_receives_the_next_value},
    {"a_second_concurrent_read_fails", a_second_concurrent_read_fails},
    {"closing_fails_the_parked_reader_and_later_reads", closing_fails_the_parked_reader_and_later_reads},
    {"closing_discards_queued_values", closing_discards_queued_values},
    {"the_terminal_value_survives_a_full_queue_and_closes_the_channel",
     the_terminal_value_survives_a_full_queue_and_closes_the_channel},
    {"a_terminal_value_delivered_to_a_parked_reader_closes_the_channel",
     a_terminal_value_delivered_to_a_parked_reader_closes_the_channel},
    {"producers_and_readers_on_different_threads_lose_nothing_in_order",
     producers_and_readers_on_different_threads_lose_nothing_in_order},
    {"events_answer_module_replies", events_answer_module_replies},
    {"keys_follow_the_sdk_format", keys_follow_the_sdk_format},
    {"atomic_writes_replace_the_file", atomic_writes_replace_the_file},
#if !defined(_WIN32)
    {"app_data_is_private_to_the_user", app_data_is_private_to_the_user},
    {"atomic_writes_never_follow_a_link_at_the_temporary", atomic_writes_never_follow_a_link_at_the_temporary},
#endif
    {"only_safe_schemes_open", only_safe_schemes_open},
    {"cache_usage_counts_and_clear_keeps_pinned_media", cache_usage_counts_and_clear_keeps_pinned_media},
    {"locale_is_a_bcp47_tag", locale_is_a_bcp47_tag},
    {"reports_a_coherent_status", reports_a_coherent_status},
    {"finds_the_interfaces_with_a_default_route", finds_the_interfaces_with_a_default_route},
    {"reads_the_macos_power_report", reads_the_macos_power_report},
    {"tells_wifi_from_wired_ports_on_macos", tells_wifi_from_wired_ports_on_macos},
    {"timers_answer_in_deadline_order_and_cancel", timers_answer_in_deadline_order_and_cancel},
    {"links_are_queued_and_delivered_to_one_listener", links_are_queued_and_delivered_to_one_listener},
    {"device_status_and_watch", device_status_and_watch},
    {"serial_jobs_run_in_order_and_survive_the_worker", serial_jobs_run_in_order_and_survive_the_worker},
    {"core_modules_are_created_in_registration_order", core_modules_are_created_in_registration_order},
    {"file_contents_cross_the_bridge_up_to_the_documented_limit",
     file_contents_cross_the_bridge_up_to_the_documented_limit},
    {"teardown", teardown_inbox},
};
const size_t pd_modules_test_count = sizeof pd_modules_tests / sizeof pd_modules_tests[0];
