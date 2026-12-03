#include "json_struct.h"

#include <stdlib.h>
#include <string.h>

typedef enum outcome {
    OK,
    ERROR,    /* message and position set */
    SYNTAX,   /* the document's syntax error comes first */
    FLOATING, /* a data error without position yet, raised at `index` */
} outcome;

typedef struct context {
    const pj_document *document;
    char *message;
    size_t line, column;
    size_t index; /* for FLOATING */
} context;

static outcome positioned(context *c, char *message, size_t offset) {
    c->message = message;
    pj_position(c->document, offset, &c->line, &c->column);
    return ERROR;
}

static outcome floating(context *c, char *message, size_t index) {
    c->message = message;
    c->index = index;
    return FLOATING;
}

/* serde_json's `fix_position` after `end_map`/`end_seq` ran: the
 * whitespace after the error point is consumed, and the closing bracket
 * when it comes next. */
static outcome settle(context *c, char closing) {
    const uint8_t *text = c->document->text;
    size_t length = c->document->length, index = c->index;
    while (index < length && (text[index] == ' ' || text[index] == '\n' || text[index] == '\t' || text[index] == '\r'))
        index++;
    if (index < length && text[index] == (uint8_t)closing) index++;
    pj_position(c->document, index, &c->line, &c->column);
    return ERROR;
}

static void unexpected(pam_buf *buffer, const pj_value *value) {
    switch (value->kind) {
    case PJ_NULL: pam_buf_append_str(buffer, "null"); break;
    case PJ_BOOL: pam_buf_printf(buffer, "boolean `%s`", value->boolean ? "true" : "false"); break;
    case PJ_UINT: pam_buf_printf(buffer, "integer `%llu`", (unsigned long long)value->u); break;
    case PJ_INT: pam_buf_printf(buffer, "integer `%lld`", (long long)value->i); break;
    case PJ_FLOAT:
        pam_buf_append_str(buffer, "floating point `");
        pj_write_f64(buffer, value->f);
        pam_buf_push(buffer, '`');
        break;
    case PJ_STRING:
        pam_buf_append_str(buffer, "string ");
        pam_buf_debug_str(buffer, value->string.text, value->string.length);
        break;
    case PJ_ARRAY: pam_buf_append_str(buffer, "sequence"); break;
    case PJ_OBJECT: pam_buf_append_str(buffer, "map"); break;
    }
}

static char *expected(const pjs_field *field) {
    switch (field->type) {
    case PJS_STRING: return pam_strdup("a string");
    case PJS_U8:
    case PJS_ENUM_U8: return pam_strdup("u8");
    case PJS_U16: return pam_strdup("u16");
    case PJS_U64: return pam_strdup("u64");
    case PJS_STRUCT: return pam_format("struct %s", field->nested->name);
    case PJS_VEC_STRUCT: return pam_strdup("a sequence");
    }
    return pam_strdup("a value");
}

/* `invalid type`, positioned where serde_json's peek_invalid_type leaves
 * the reader: after a scalar, before a bracket. */
static outcome invalid_type(context *c, const pj_value *value, const pjs_field *field) {
    pam_buf buffer = {0};
    pam_buf_append_str(&buffer, "invalid type: ");
    unexpected(&buffer, value);
    char *label = expected(field);
    pam_buf_printf(&buffer, ", expected %s", label);
    free(label);
    size_t offset = value->kind == PJ_ARRAY || value->kind == PJ_OBJECT ? value->start : value->end;
    return positioned(c, pam_buf_take_string(&buffer), offset);
}

static outcome invalid_value(context *c, const pj_value *value, const char *label) {
    pam_buf buffer = {0};
    pam_buf_append_str(&buffer, "invalid value: ");
    unexpected(&buffer, value);
    pam_buf_printf(&buffer, ", expected %s", label);
    return positioned(c, pam_buf_take_string(&buffer), value->end);
}

static outcome check_struct(context *c, const pj_value *value, const pjs_struct *shape, const pjs_field *as_field);

static outcome check_integer(context *c, const pj_value *value, const pjs_field *field, uint64_t maximum,
                             const char *label) {
    if (value->kind == PJ_UINT) {
        if (value->u > maximum) return invalid_value(c, value, label);
        if (field->type == PJS_ENUM_U8) {
            for (size_t index = 0; index < field->enum_count; index++) {
                if (field->enum_values[index] == value->u) return OK;
            }
            return floating(c, pam_format("unknown %s %llu", field->enum_name, (unsigned long long)value->u),
                            value->end);
        }
        return OK;
    }
    if (value->kind == PJ_INT) return invalid_value(c, value, label);
    return invalid_type(c, value, field);
}

static outcome check_value(context *c, const pj_value *value, const pjs_field *field) {
    if (!value) return SYNTAX;
    if (field->optional && value->kind == PJ_NULL) return OK;
    switch (field->type) {
    case PJS_STRING: return value->kind == PJ_STRING ? OK : invalid_type(c, value, field);
    case PJS_U8:
    case PJS_ENUM_U8: return check_integer(c, value, field, 255, "u8");
    case PJS_U16: return check_integer(c, value, field, 65535, "u16");
    case PJS_U64: return check_integer(c, value, field, UINT64_MAX, "u64");
    case PJS_STRUCT: return check_struct(c, value, field->nested, field);
    case PJS_VEC_STRUCT: {
        if (value->kind != PJ_ARRAY) return invalid_type(c, value, field);
        pjs_field element = {.name = field->name, .type = PJS_STRUCT, .nested = field->nested};
        for (size_t index = 0; index < value->array.count; index++) {
            outcome result = check_struct(c, value->array.items[index], field->nested, &element);
            if (result != OK) return result;
        }
        return value->complete ? OK : SYNTAX;
    }
    }
    return OK;
}

static outcome unknown_field(context *c, const pjs_struct *shape, const pj_member *member) {
    pam_buf buffer = {0};
    pam_buf_append_str(&buffer, "unknown field `");
    pam_buf_append(&buffer, member->key, member->key_length);
    pam_buf_append_str(&buffer, "`, ");
    if (shape->count == 0) {
        pam_buf_append_str(&buffer, "there are no fields");
    } else if (shape->count == 1) {
        pam_buf_printf(&buffer, "expected `%s`", shape->fields[0].name);
    } else if (shape->count == 2) {
        pam_buf_printf(&buffer, "expected `%s` or `%s`", shape->fields[0].name, shape->fields[1].name);
    } else {
        pam_buf_append_str(&buffer, "expected one of ");
        for (size_t index = 0; index < shape->count; index++) {
            pam_buf_printf(&buffer, "%s`%s`", index ? ", " : "", shape->fields[index].name);
        }
    }
    return floating(c, pam_buf_take_string(&buffer), member->key_end);
}

static outcome check_map(context *c, const pj_value *value, const pjs_struct *shape) {
    bool seen[64] = {0};
    for (size_t index = 0; index < value->object.count; index++) {
        const pj_member *member = &value->object.members[index];
        size_t field_index = shape->count;
        for (size_t at = 0; at < shape->count; at++) {
            if (strlen(shape->fields[at].name) == member->key_length &&
                memcmp(shape->fields[at].name, member->key, member->key_length) == 0) {
                field_index = at;
                break;
            }
        }
        if (field_index == shape->count) {
            if (shape->deny_unknown_fields) return unknown_field(c, shape, member);
            if (!member->value || !member->value->complete) return SYNTAX;
            continue;
        }
        if (seen[field_index]) {
            return floating(c, pam_format("duplicate field `%s`", shape->fields[field_index].name), member->key_end);
        }
        seen[field_index] = true;
        outcome result = check_value(c, member->value, &shape->fields[field_index]);
        if (result != OK) return result;
    }
    if (!value->complete) return SYNTAX;
    for (size_t at = 0; at < shape->count; at++) {
        const pjs_field *field = &shape->fields[at];
        if (!seen[at] && !field->optional && !field->has_default) {
            return floating(c, pam_format("missing field `%s`", field->name), value->end - 1);
        }
    }
    return OK;
}

static outcome check_seq(context *c, const pj_value *value, const pjs_struct *shape) {
    size_t count = value->array.count;
    for (size_t at = 0; at < shape->count; at++) {
        if (at < count) {
            outcome result = check_value(c, value->array.items[at], &shape->fields[at]);
            if (result != OK) return result;
            continue;
        }
        if (!value->complete) return SYNTAX;
        if (shape->fields[at].has_default) continue;
        return floating(c,
                        pam_format("invalid length %zu, expected struct %s with %zu elements", at, shape->name,
                                   shape->count),
                        value->end - 1);
    }
    if (count > shape->count) {
        /* end_seq meets a comma where the closing bracket should be. */
        const uint8_t *text = c->document->text;
        size_t length = c->document->length;
        size_t index = value->array.items[shape->count - 1]->end;
        while (index < length && (text[index] == ' ' || text[index] == '\n' || text[index] == '\t' || text[index] == '\r'))
            index++;
        index++; /* the comma */
        while (index < length && (text[index] == ' ' || text[index] == '\n' || text[index] == '\t' || text[index] == '\r'))
            index++;
        pj_code code = index < length && text[index] == ']' ? PJ_TRAILING_COMMA : PJ_TRAILING_CHARACTERS;
        return positioned(c, pam_strdup(pj_code_text(code)), index + 1 < length ? index + 1 : length);
    }
    return value->complete ? OK : SYNTAX;
}

static outcome check_struct(context *c, const pj_value *value, const pjs_struct *shape, const pjs_field *as_field) {
    if (!value) return SYNTAX;
    outcome result;
    char closing;
    if (value->kind == PJ_OBJECT) {
        result = check_map(c, value, shape);
        closing = '}';
    } else if (value->kind == PJ_ARRAY) {
        result = check_seq(c, value, shape);
        closing = ']';
    } else {
        return invalid_type(c, value, as_field);
    }
    if (result == FLOATING) return settle(c, closing);
    return result;
}

char *pjs_check(const pj_document *document, const pjs_struct *shape) {
    context c = {.document = document};
    pjs_field root = {.name = shape->name, .type = PJS_STRUCT, .nested = shape};
    outcome result = check_struct(&c, document->root, shape, &root);
    if (result == ERROR) {
        char *message = pam_format("%s at line %zu column %zu", c.message, c.line, c.column);
        free(c.message);
        return message;
    }
    free(c.message);
    if (result == SYNTAX || document->code != PJ_OK) return pj_error_message(document);
    return NULL;
}

/* ---- the guided parse ------------------------------------------------------------ */

typedef struct element_slot {
    const pjs_field *sequence;
    pjs_field element;
} element_slot;

typedef struct struct_guide {
    pj_guide base;
    element_slot *slots;
    size_t count, capacity;
} struct_guide;

static const void *guide_member(const pj_guide *guide, const void *at, const char *key, size_t length) {
    (void)guide;
    const pjs_field *field = at;
    if (field->type != PJS_STRUCT) return NULL; /* serde stops at the opener */
    const pjs_struct *shape = field->nested;
    for (size_t index = 0; index < shape->count; index++) {
        if (strlen(shape->fields[index].name) == length && !memcmp(shape->fields[index].name, key, length))
            return &shape->fields[index];
    }
    return NULL; /* an unknown field: ignored */
}

static const void *guide_element(const pj_guide *guide, const void *at, size_t index) {
    const pjs_field *field = at;
    if (field->type == PJS_STRUCT) return index < field->nested->count ? &field->nested->fields[index] : NULL;
    if (field->type != PJS_VEC_STRUCT) return NULL;
    struct_guide *self = (struct_guide *)guide;
    for (size_t slot = 0; slot < self->count; slot++)
        if (self->slots[slot].sequence == field) return &self->slots[slot].element;
    if (self->count == self->capacity) {
        /* No shape tree has anywhere near 16 sequence fields. */
        return NULL;
    }
    element_slot *slot = &self->slots[self->count++];
    slot->sequence = field;
    slot->element = (pjs_field){.name = field->name, .type = PJS_STRUCT, .nested = field->nested};
    return &slot->element;
}

char *pjs_parse(const uint8_t *text, size_t length, const pjs_struct *shape, pj_document *document) {
    element_slot slots[16];
    struct_guide guide = {{guide_member, guide_element}, slots, 0, 16};
    pjs_field root = {.name = shape->name, .type = PJS_STRUCT, .nested = shape};
    pj_parse_guided(text, length, document, &guide.base, &root);
    return pjs_check(document, shape);
}
