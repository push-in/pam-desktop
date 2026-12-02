/* Paragraph description shared by text measurement and drawing (text.rs,
 * the data model part: runs, inline boxes, spacers, sources). */
#ifndef PD_TEXT_H
#define PD_TEXT_H

#include "pd_base.h"
#include "pd_color.h"
#include "pd_geometry.h"
#include "pd_props.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pd_font_spec {
    pd_string family;   /* empty: the platform UI font */
    float size;         /* logical, accessibility scale applied */
    uint16_t weight;    /* CSS 1..=1000 */
    bool italic;
    pd_string features; /* OpenType feature settings, empty when unset */
} pd_font_spec;

/* `FontSpec::default()`: 14, 400, upright. */
pd_font_spec pd_font_spec_default(void);
bool pd_font_spec_eq(const pd_font_spec *a, const pd_font_spec *b);

typedef struct pd_text_run {
    pd_string text;
    pd_font_spec font;
    pd_opt_color color; /* None: the platform's label color */
    pd_opt_color background;
    bool underline;
    bool strikethrough;
    float letter_spacing;
    bool has_press;
    uint32_t press; /* SpanPress slot */
} pd_text_run;

void pd_text_run_free(pd_text_run *run);
pd_text_run pd_text_run_clone(const pd_text_run *run);
bool pd_text_run_eq(const pd_text_run *a, const pd_text_run *b);

typedef enum pd_text_align { PD_ALIGN_START = 0, PD_ALIGN_CENTER, PD_ALIGN_END, PD_ALIGN_JUSTIFY } pd_text_align;
typedef enum pd_text_wrap { PD_WRAP_WORD = 0, PD_WRAP_WORD_CHAR, PD_WRAP_CHAR } pd_text_wrap;
typedef enum pd_ellipsize { PD_ELLIPSIZE_TAIL = 0, PD_ELLIPSIZE_HEAD, PD_ELLIPSIZE_MIDDLE, PD_ELLIPSIZE_CLIP } pd_ellipsize;

/* From the wire `TextBreakStrategy` (2 simple = break-all, 3 balanced = overflow-wrap). */
pd_text_wrap pd_text_wrap_from_break_strategy(int64_t strategy);

typedef struct pd_text_shadow {
    pd_point offset;
    float radius;
    pd_color color;
} pd_text_shadow;

/* The CSS inline box of a nested text. Padding and border: top, right, bottom, left. */
typedef struct pd_inline_box {
    size_t run_start, run_end; /* runs of the block the box wraps */
    float padding[4];
    float border[4];
    pd_opt_color border_color;
    float radius;
    pd_opt_color background;
    float line_height; /* content box height; 0 uses the font's */
    bool inline_block;
} pd_inline_box;

bool pd_inline_box_eq(const pd_inline_box *a, const pd_inline_box *b);
float pd_inline_box_edge_above(const pd_inline_box *box);
float pd_inline_box_edge_below(const pd_inline_box *box);
float pd_inline_box_line_box_height(const pd_inline_box *box);
float pd_inline_box_leading(const pd_inline_box *box);
float pd_inline_box_trailing(const pd_inline_box *box);

#define PD_SPACER_OPEN 0x28u   /* '(' */
#define PD_SPACER_CLOSE 0x2060u /* WORD JOINER */

typedef struct pd_spacer {
    size_t run; /* inserted before this run (run count for the end) */
    uint32_t character;
    float width;
    size_t box_index;
} pd_spacer;

typedef struct pd_spacer_map {
    uint32_t *offsets; /* paragraph offset of each spacer, ascending */
    size_t len;
} pd_spacer_map;

void pd_spacer_map_free(pd_spacer_map *map);
static inline bool pd_spacer_map_is_empty(const pd_spacer_map *map) { return map->len == 0; }
uint32_t pd_spacer_map_layout_index(const pd_spacer_map *map, uint32_t offset, bool after);
uint32_t pd_spacer_map_paragraph_index(const pd_spacer_map *map, uint32_t layout);

typedef struct pd_text_block {
    pd_text_run *runs;
    size_t run_count;
    pd_inline_box *boxes; /* outer boxes before the boxes they hold */
    size_t box_count;
    pd_text_wrap wrap;
    bool hyphens;
    pd_text_align align;
    uint32_t max_lines; /* 0: unlimited */
    pd_ellipsize ellipsize;
    float line_height; /* fixed line box height; 0 keeps the font's */
    bool has_shadow;
    pd_text_shadow shadow;
    bool selectable;
    bool antialiased;
} pd_text_block;

/* `TextBlock::default()` */
void pd_text_block_init(pd_text_block *block);
void pd_text_block_free(pd_text_block *block);
pd_text_block pd_text_block_clone(const pd_text_block *block);
bool pd_text_block_eq(const pd_text_block *a, const pd_text_block *b);
bool pd_text_block_is_empty(const pd_text_block *block);
/* Appends the runs' text to `out`. */
void pd_text_block_plain_text(const pd_text_block *block, pd_string *out);
/* Caller frees with free(). */
pd_spacer *pd_text_block_spacers(const pd_text_block *block, size_t *count);
pd_spacer_map pd_text_block_spacer_map(const pd_text_block *block);
uint64_t pd_text_block_layout_key(const pd_text_block *block, float max_width);

typedef struct pd_text_metrics {
    float width;
    float height;
    float first_baseline;
    uint32_t line_count;
} pd_text_metrics;

typedef struct pd_char_metrics {
    float average;
    float maximum;
} pd_char_metrics;

/* 1 none, 2 uppercase, 3 lowercase, 4 capitalize; appended to `out`. */
void pd_transform_text(pd_str text, int64_t transform, pd_string *out);

/* The paragraph inputs of a text-bearing node (borrowed from its props). */
typedef struct pd_text_source {
    pd_str text;
    pd_str spans;
    pd_str boxes;
    pd_str family;
    pd_str features;
    float font_size;
    float font_scale;
    float letter_spacing;
    float line_height;
    uint16_t weight;
    bool italic;
    int64_t transform;
    uint32_t max_lines;
    int64_t break_strategy;
    int64_t hyphenation;
    bool nowrap;
} pd_text_source;

pd_text_source pd_text_source_from_props(uint8_t kind, pd_props props, float font_scale);
/* The runs and the inline boxes over them (written into `block`, whose other
 * fields are left alone). */
void pd_text_source_styled(const pd_text_source *source, pd_opt_color color, int64_t decoration,
                           pd_text_block *block);
pd_text_block pd_text_source_measure_block(const pd_text_source *source);

/* A CSS line height as a Blink LayoutUnit (1/64 px, rounded). */
float pd_layout_unit(float value);
uint32_t pd_utf16_len(pd_str text);
uint32_t pd_utf16_to_char_offset(pd_str text, uint32_t offset);
uint32_t pd_char_to_utf16_offset(pd_str text, uint32_t offset);
float pd_effective_font_scale(pd_props props, float scale);

#ifdef __cplusplus
}
#endif

#endif
