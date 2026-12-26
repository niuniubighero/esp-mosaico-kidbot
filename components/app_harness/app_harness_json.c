// SPDX-License-Identifier: Apache-2.0

#include "app_harness_json.h"

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define JSON_NUMBER_TOKEN_MAX 48

typedef struct {
    const char *cursor;
    const char *end;
    int depth_limit;
    size_t node_limit;
    size_t nodes;
} json_parser_t;

/* ---- UTF-8 helpers ------------------------------------------------------- */

static bool utf8_sequence(const unsigned char *s, size_t avail, size_t *advance,
                          uint32_t *out_cp)
{
    if (avail == 0) {
        return false;
    }
    const unsigned char b0 = s[0];
    if (b0 < 0x80) {
        *advance = 1;
        if (out_cp != NULL) {
            *out_cp = b0;
        }
        return true;
    }
    int need;
    uint32_t cp;
    uint32_t minimum;
    if ((b0 & 0xE0) == 0xC0) {
        need = 2;
        cp = b0 & 0x1Fu;
        minimum = 0x80u;
    } else if ((b0 & 0xF0) == 0xE0) {
        need = 3;
        cp = b0 & 0x0Fu;
        minimum = 0x800u;
    } else if ((b0 & 0xF8) == 0xF0) {
        need = 4;
        cp = b0 & 0x07u;
        minimum = 0x10000u;
    } else {
        return false;
    }
    if (avail < (size_t)need) {
        return false;
    }
    for (int i = 1; i < need; i++) {
        if ((s[i] & 0xC0) != 0x80) {
            return false;
        }
        cp = (cp << 6) | (uint32_t)(s[i] & 0x3F);
    }
    if (cp < minimum || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        return false;
    }
    *advance = (size_t)need;
    if (out_cp != NULL) {
        *out_cp = cp;
    }
    return true;
}

bool app_json_utf8_valid(const char *text, size_t len)
{
    if (text == NULL) {
        return len == 0;
    }
    size_t i = 0;
    while (i < len) {
        size_t advance = 0;
        if (!utf8_sequence((const unsigned char *)text + i, len - i, &advance, NULL)) {
            return false;
        }
        i += advance;
    }
    return true;
}

static size_t utf8_encode(uint32_t cp, char *dst)
{
    if (cp < 0x80u) {
        dst[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800u) {
        dst[0] = (char)(0xC0u | (cp >> 6));
        dst[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        dst[0] = (char)(0xE0u | (cp >> 12));
        dst[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        dst[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    dst[0] = (char)(0xF0u | (cp >> 18));
    dst[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    dst[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    dst[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4;
}

/* ---- DOM ----------------------------------------------------------------- */

void app_json_free(app_json_value_t *value)
{
    if (value == NULL) {
        return;
    }
    switch (value->type) {
    case APP_JSON_STRING:
        free(value->u.string.ptr);
        break;
    case APP_JSON_ARRAY:
        for (size_t i = 0; i < value->u.array.count; i++) {
            app_json_free(value->u.array.items[i]);
        }
        free(value->u.array.items);
        break;
    case APP_JSON_OBJECT:
        for (size_t i = 0; i < value->u.object.count; i++) {
            free(value->u.object.members[i].key);
            app_json_free(value->u.object.members[i].value);
        }
        free(value->u.object.members);
        break;
    default:
        break;
    }
    free(value);
}

const app_json_value_t *app_json_object_get(const app_json_value_t *object, const char *key)
{
    if (object == NULL || object->type != APP_JSON_OBJECT || key == NULL) {
        return NULL;
    }
    const size_t key_len = strlen(key);
    for (size_t i = 0; i < object->u.object.count; i++) {
        const app_json_member_t *member = &object->u.object.members[i];
        if (member->key_len == key_len && memcmp(member->key, key, key_len) == 0) {
            return member->value;
        }
    }
    return NULL;
}

bool app_json_get_string(const app_json_value_t *object, const char *key,
                         const char **out, size_t *out_len)
{
    const app_json_value_t *value = app_json_object_get(object, key);
    if (value == NULL || value->type != APP_JSON_STRING) {
        return false;
    }
    if (out != NULL) {
        *out = value->u.string.ptr;
    }
    if (out_len != NULL) {
        *out_len = value->u.string.len;
    }
    return true;
}

bool app_json_get_int(const app_json_value_t *object, const char *key, int *out)
{
    const app_json_value_t *value = app_json_object_get(object, key);
    if (value == NULL || value->type != APP_JSON_NUMBER || out == NULL) {
        return false;
    }
    const double number = value->u.number;
    if (number < (double)INT_MIN || number > (double)INT_MAX) {
        return false;
    }
    const int converted = (int)number;
    if ((double)converted != number) {
        return false;
    }
    *out = converted;
    return true;
}

bool app_json_get_bool(const app_json_value_t *object, const char *key, bool *out)
{
    const app_json_value_t *value = app_json_object_get(object, key);
    if (value == NULL || value->type != APP_JSON_BOOL || out == NULL) {
        return false;
    }
    *out = value->u.boolean;
    return true;
}

bool app_json_get_array(const app_json_value_t *object, const char *key,
                        const app_json_value_t **out)
{
    const app_json_value_t *value = app_json_object_get(object, key);
    if (value == NULL || value->type != APP_JSON_ARRAY || out == NULL) {
        return false;
    }
    *out = value;
    return true;
}

/* ---- Parser -------------------------------------------------------------- */

static void skip_ws(json_parser_t *parser)
{
    while (parser->cursor < parser->end) {
        const char c = *parser->cursor;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            parser->cursor++;
        } else {
            break;
        }
    }
}

static app_json_value_t *parse_value(json_parser_t *parser, int depth);

static app_json_value_t *alloc_value(json_parser_t *parser, app_json_type_t type)
{
    if (parser->nodes >= parser->node_limit) {
        return NULL;
    }
    app_json_value_t *value = calloc(1, sizeof(*value));
    if (value == NULL) {
        return NULL;
    }
    value->type = type;
    parser->nodes++;
    return value;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/* Decodes one JSON string starting at cursor (which must be '"'). On success
 * returns a malloc'd NUL-terminated UTF-8 buffer and advances the cursor. */
static bool parse_string_raw(json_parser_t *parser, char **out, size_t *out_len)
{
    *out = NULL;
    *out_len = 0;
    if (parser->cursor >= parser->end || *parser->cursor != '"') {
        return false;
    }
    const char *scan = parser->cursor + 1;
    const char *const start = scan;

    /* First pass: locate the closing quote and validate escape shapes. */
    while (scan < parser->end) {
        const unsigned char c = (unsigned char)*scan;
        if (c == '"') {
            break;
        }
        if (c < 0x20) {
            return false;
        }
        if (c == '\\') {
            scan++;
            if (scan >= parser->end) {
                return false;
            }
            const char esc = *scan++;
            if (esc == 'u') {
                for (int i = 0; i < 4; i++) {
                    if (scan >= parser->end || hex_digit(*scan) < 0) {
                        return false;
                    }
                    scan++;
                }
            } else if (esc != '"' && esc != '\\' && esc != '/' && esc != 'b' && esc != 'f' &&
                       esc != 'n' && esc != 'r' && esc != 't') {
                return false;
            }
        } else {
            scan++;
        }
    }
    if (scan >= parser->end) {
        return false;
    }

    const size_t raw_len = (size_t)(scan - start);
    char *decoded = malloc(raw_len + 1);
    if (decoded == NULL) {
        return false;
    }
    size_t used = 0;
    const char *p = start;
    while (p < scan) {
        const unsigned char c = (unsigned char)*p;
        if (c != '\\') {
            decoded[used++] = (char)c;
            p++;
            continue;
        }
        p++;
        const char esc = *p++;
        switch (esc) {
        case '"':
            decoded[used++] = '"';
            break;
        case '\\':
            decoded[used++] = '\\';
            break;
        case '/':
            decoded[used++] = '/';
            break;
        case 'b':
            decoded[used++] = '\b';
            break;
        case 'f':
            decoded[used++] = '\f';
            break;
        case 'n':
            decoded[used++] = '\n';
            break;
        case 'r':
            decoded[used++] = '\r';
            break;
        case 't':
            decoded[used++] = '\t';
            break;
        case 'u': {
            uint32_t cp = 0;
            for (int i = 0; i < 4; i++) {
                cp = (cp << 4) | (uint32_t)hex_digit(*p++);
            }
            if (cp >= 0xD800u && cp <= 0xDBFFu) {
                /* A high surrogate must be followed by a low surrogate escape. */
                if ((size_t)(scan - p) < 6 || p[0] != '\\' || p[1] != 'u') {
                    free(decoded);
                    return false;
                }
                p += 2;
                uint32_t low = 0;
                for (int i = 0; i < 4; i++) {
                    low = (low << 4) | (uint32_t)hex_digit(*p++);
                }
                if (low < 0xDC00u || low > 0xDFFFu) {
                    free(decoded);
                    return false;
                }
                cp = 0x10000u + ((cp - 0xD800u) << 10) + (low - 0xDC00u);
            } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                free(decoded);
                return false;
            }
            used += utf8_encode(cp, decoded + used);
            break;
        }
        default:
            free(decoded);
            return false;
        }
    }
    decoded[used] = '\0';
    if (!app_json_utf8_valid(decoded, used)) {
        free(decoded);
        return false;
    }
    parser->cursor = scan + 1;
    *out = decoded;
    *out_len = used;
    return true;
}

static app_json_value_t *parse_number(json_parser_t *parser)
{
    const char *start = parser->cursor;
    const char *c = start;
    if (c < parser->end && *c == '-') {
        c++;
    }
    if (c >= parser->end) {
        return NULL;
    }
    if (*c == '0') {
        c++;
    } else if (*c >= '1' && *c <= '9') {
        while (c < parser->end && *c >= '0' && *c <= '9') {
            c++;
        }
    } else {
        return NULL;
    }
    if (c < parser->end && *c == '.') {
        c++;
        if (c >= parser->end || *c < '0' || *c > '9') {
            return NULL;
        }
        while (c < parser->end && *c >= '0' && *c <= '9') {
            c++;
        }
    }
    if (c < parser->end && (*c == 'e' || *c == 'E')) {
        c++;
        if (c < parser->end && (*c == '+' || *c == '-')) {
            c++;
        }
        if (c >= parser->end || *c < '0' || *c > '9') {
            return NULL;
        }
        while (c < parser->end && *c >= '0' && *c <= '9') {
            c++;
        }
    }
    const size_t len = (size_t)(c - start);
    if (len == 0 || len >= JSON_NUMBER_TOKEN_MAX) {
        return NULL;
    }
    char token[JSON_NUMBER_TOKEN_MAX];
    memcpy(token, start, len);
    token[len] = '\0';
    char *parsed_end = NULL;
    const double number = strtod(token, &parsed_end);
    if (parsed_end != token + len || !isfinite(number)) {
        return NULL;
    }
    app_json_value_t *value = alloc_value(parser, APP_JSON_NUMBER);
    if (value == NULL) {
        return NULL;
    }
    value->u.number = number;
    parser->cursor = c;
    return value;
}

static app_json_value_t *parse_literal(json_parser_t *parser, const char *literal,
                                       app_json_type_t type, bool boolean)
{
    const size_t len = strlen(literal);
    if ((size_t)(parser->end - parser->cursor) < len ||
        memcmp(parser->cursor, literal, len) != 0) {
        return NULL;
    }
    app_json_value_t *value = alloc_value(parser, type);
    if (value == NULL) {
        return NULL;
    }
    value->u.boolean = boolean;
    parser->cursor += len;
    return value;
}

static app_json_value_t *parse_array(json_parser_t *parser, int depth)
{
    if (depth >= parser->depth_limit) {
        return NULL;
    }
    app_json_value_t *array = alloc_value(parser, APP_JSON_ARRAY);
    if (array == NULL) {
        return NULL;
    }
    parser->cursor++; /* '[' */
    skip_ws(parser);
    if (parser->cursor < parser->end && *parser->cursor == ']') {
        parser->cursor++;
        return array;
    }
    for (;;) {
        app_json_value_t *item = parse_value(parser, depth + 1);
        if (item == NULL) {
            goto fail;
        }
        app_json_value_t **grown = realloc(array->u.array.items,
                                           (array->u.array.count + 1) * sizeof(*grown));
        if (grown == NULL) {
            app_json_free(item);
            goto fail;
        }
        array->u.array.items = grown;
        grown[array->u.array.count++] = item;
        skip_ws(parser);
        if (parser->cursor >= parser->end) {
            goto fail;
        }
        if (*parser->cursor == ',') {
            parser->cursor++;
            continue;
        }
        if (*parser->cursor == ']') {
            parser->cursor++;
            return array;
        }
        goto fail;
    }
fail:
    app_json_free(array);
    return NULL;
}

static app_json_value_t *parse_object(json_parser_t *parser, int depth)
{
    if (depth >= parser->depth_limit) {
        return NULL;
    }
    app_json_value_t *object = alloc_value(parser, APP_JSON_OBJECT);
    if (object == NULL) {
        return NULL;
    }
    parser->cursor++; /* '{' */
    skip_ws(parser);
    if (parser->cursor < parser->end && *parser->cursor == '}') {
        parser->cursor++;
        return object;
    }
    for (;;) {
        skip_ws(parser);
        if (parser->cursor >= parser->end || *parser->cursor != '"') {
            goto fail;
        }
        char *key = NULL;
        size_t key_len = 0;
        if (!parse_string_raw(parser, &key, &key_len)) {
            goto fail;
        }
        skip_ws(parser);
        if (parser->cursor >= parser->end || *parser->cursor != ':') {
            free(key);
            goto fail;
        }
        parser->cursor++;
        app_json_value_t *item = parse_value(parser, depth + 1);
        if (item == NULL) {
            free(key);
            goto fail;
        }
        app_json_member_t *grown = realloc(object->u.object.members,
                                           (object->u.object.count + 1) * sizeof(*grown));
        if (grown == NULL) {
            free(key);
            app_json_free(item);
            goto fail;
        }
        object->u.object.members = grown;
        grown[object->u.object.count].key = key;
        grown[object->u.object.count].key_len = key_len;
        grown[object->u.object.count].value = item;
        object->u.object.count++;
        skip_ws(parser);
        if (parser->cursor >= parser->end) {
            goto fail;
        }
        if (*parser->cursor == ',') {
            parser->cursor++;
            continue;
        }
        if (*parser->cursor == '}') {
            parser->cursor++;
            return object;
        }
        goto fail;
    }
fail:
    app_json_free(object);
    return NULL;
}

static app_json_value_t *parse_value(json_parser_t *parser, int depth)
{
    skip_ws(parser);
    if (parser->cursor >= parser->end) {
        return NULL;
    }
    const char c = *parser->cursor;
    switch (c) {
    case '{':
        return parse_object(parser, depth);
    case '[':
        return parse_array(parser, depth);
    case '"': {
        app_json_value_t *value = alloc_value(parser, APP_JSON_STRING);
        if (value == NULL) {
            return NULL;
        }
        if (!parse_string_raw(parser, &value->u.string.ptr, &value->u.string.len)) {
            free(value);
            return NULL;
        }
        return value;
    }
    case 't':
        return parse_literal(parser, "true", APP_JSON_BOOL, true);
    case 'f':
        return parse_literal(parser, "false", APP_JSON_BOOL, false);
    case 'n':
        return parse_literal(parser, "null", APP_JSON_NULL, false);
    default:
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number(parser);
        }
        return NULL;
    }
}

app_json_value_t *app_json_parse(const char *text, size_t len, int depth_limit,
                                 size_t node_limit)
{
    if (text == NULL || depth_limit < 0 || node_limit == 0) {
        return NULL;
    }
    json_parser_t parser = {
        .cursor = text,
        .end = text + len,
        .depth_limit = depth_limit,
        .node_limit = node_limit,
        .nodes = 0,
    };
    app_json_value_t *root = parse_value(&parser, 0);
    if (root == NULL) {
        return NULL;
    }
    skip_ws(&parser);
    if (parser.cursor != parser.end) {
        app_json_free(root);
        return NULL;
    }
    return root;
}

/* ---- Writer -------------------------------------------------------------- */

void app_json_writer_init(app_json_writer_t *writer, size_t limit)
{
    if (writer == NULL) {
        return;
    }
    memset(writer, 0, sizeof(*writer));
    writer->limit = limit;
}

void app_json_writer_free(app_json_writer_t *writer)
{
    if (writer == NULL) {
        return;
    }
    free(writer->data);
    memset(writer, 0, sizeof(*writer));
}

static bool writer_reserve(app_json_writer_t *writer, size_t extra)
{
    if (writer->failed) {
        return false;
    }
    if (extra > writer->limit - writer->len) {
        writer->failed = true;
        return false;
    }
    const size_t needed = writer->len + extra + 1; /* keep room for NUL */
    if (needed <= writer->cap) {
        return true;
    }
    const size_t max_cap = writer->limit + 1;
    size_t new_cap = writer->cap == 0 ? 128 : writer->cap;
    while (new_cap < needed) {
        if (new_cap > max_cap / 2) {
            new_cap = max_cap;
            break;
        }
        new_cap *= 2;
    }
    if (new_cap > max_cap) {
        new_cap = max_cap;
    }
    char *grown = realloc(writer->data, new_cap);
    if (grown == NULL) {
        writer->failed = true;
        writer->oom = true;
        return false;
    }
    writer->data = grown;
    writer->cap = new_cap;
    return true;
}

bool app_json_writer_raw(app_json_writer_t *writer, const char *text, size_t len)
{
    if (!writer_reserve(writer, len)) {
        return false;
    }
    if (len > 0) {
        memcpy(writer->data + writer->len, text, len);
        writer->len += len;
    }
    writer->data[writer->len] = '\0';
    return true;
}

bool app_json_writer_cstr(app_json_writer_t *writer, const char *text)
{
    return app_json_writer_raw(writer, text, strlen(text));
}

bool app_json_writer_int(app_json_writer_t *writer, int value)
{
    char buffer[16];
    const int len = snprintf(buffer, sizeof(buffer), "%d", value);
    if (len < 0 || (size_t)len >= sizeof(buffer)) {
        return false;
    }
    return app_json_writer_raw(writer, buffer, (size_t)len);
}

bool app_json_writer_string(app_json_writer_t *writer, const char *text)
{
    if (!app_json_writer_raw(writer, "\"", 1)) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)text; *p != '\0'; p++) {
        const unsigned char c = *p;
        bool ok;
        switch (c) {
        case '"':
            ok = app_json_writer_raw(writer, "\\\"", 2);
            break;
        case '\\':
            ok = app_json_writer_raw(writer, "\\\\", 2);
            break;
        case '\b':
            ok = app_json_writer_raw(writer, "\\b", 2);
            break;
        case '\f':
            ok = app_json_writer_raw(writer, "\\f", 2);
            break;
        case '\n':
            ok = app_json_writer_raw(writer, "\\n", 2);
            break;
        case '\r':
            ok = app_json_writer_raw(writer, "\\r", 2);
            break;
        case '\t':
            ok = app_json_writer_raw(writer, "\\t", 2);
            break;
        default:
            if (c < 0x20) {
                char escape[7];
                snprintf(escape, sizeof(escape), "\\u%04x", (unsigned)c);
                ok = app_json_writer_raw(writer, escape, 6);
            } else {
                ok = app_json_writer_raw(writer, (const char *)p, 1);
            }
            break;
        }
        if (!ok) {
            return false;
        }
    }
    return app_json_writer_raw(writer, "\"", 1);
}
