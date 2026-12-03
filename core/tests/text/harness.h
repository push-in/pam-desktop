/* Stage 5e test harness: a scene plus the three controllers and the Ctx they
 * share, the case-file parser and the serialization the Rust recorder
 * (recorder/src/main.rs) prints for the same inputs. */
#ifndef PD_TEXT_HARNESS_H
#define PD_TEXT_HARNESS_H

#include "pd_context.h"
#include "pd_geometry.h"
#include "pd_input_config.h"
#include "pd_scene.h"
#include "pd_text.h"
#include "pd_input_format.h"
#include "pd_inputs.h"
#include "pd_selection.h"
#include "pd_textlayout.h"

typedef struct world {
    pd_scene scene;
    pd_timers timers;
    pd_out_events events;
    pd_host_commands commands;
    pd_inputs inputs;
    pd_text_selection selection;
    pd_text_layouts layouts;
    uint64_t now_ms;
} world;

void world_init(world *w);
void world_free(world *w);
pd_ctx world_ctx(world *w);
/* Takes the scene's changes and runs the controllers as runtime.rs does. */
void world_commit(world *w);

/* The fake typesetter both sides use (fixed f32 arithmetic). */
void fake_measure(void *context, const pd_text_block *block, float width, pd_text_metrics *out);

/* Output: appends the drained events and commands, then the timer line. */
void out_drain(world *w, pd_string *out);
void out_line(pd_string *out, const char *text);
void out_hex(pd_string *out, const void *bytes, size_t length);
void out_u64(pd_string *out, uint64_t value);
void out_i64(pd_string *out, int64_t value);
void out_f32(pd_string *out, float value);

/* Tokenizer over one case line. */
typedef struct tokens {
    char *cursor;
} tokens;

const char *tok(tokens *t);
uint64_t tok_u64(tokens *t);
int64_t tok_i64(tokens *t);
float tok_f32(tokens *t);   /* hex bits */
/* Hex bytes (`-` is empty) into `out` (malloc, NUL terminated). */
size_t tok_hex(tokens *t, char **out);

/* Runs one case (lines until `end`), appending its output. */
void run_case(char **lines, size_t count, pd_string *out);

#endif
