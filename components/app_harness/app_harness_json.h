// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Private, self-contained and bounded JSON DOM/writer for app_harness.
 * ESP-IDF 6.x no longer ships the "json" (cJSON) component, and this component
 * must not add a managed dependency, so requests and responses are handled by
 * this small parser instead. Only what the gateway protocol needs is supported. */

typedef enum {
    APP_JSON_NULL = 0,
    APP_JSON_BOOL,
    APP_JSON_NUMBER,
    APP_JSON_STRING,
    APP_JSON_ARRAY,
    APP_JSON_OBJECT,
} app_json_type_t;

typedef struct app_json_value app_json_value_t;

typedef struct {
    char *key; /* NUL-terminated decoded key, owned by the member. */
    size_t key_len;
    app_json_value_t *value;
} app_json_member_t;

struct app_json_value {
    app_json_type_t type;
    union {
        bool boolean;
        double number;
        struct {
            char *ptr; /* NUL-terminated decoded UTF-8; may contain \u0000. */
            size_t len;
        } string;
        struct {
            app_json_value_t **items;
            size_t count;
        } array;
        struct {
            app_json_member_t *members;
            size_t count;
        } object;
    } u;
};

/* Parse exactly one JSON value; trailing non-whitespace is rejected. Returns
 * NULL for malformed input, nesting deeper than depth_limit, or more than
 * node_limit values. The caller frees the result with app_json_free(). */
app_json_value_t *app_json_parse(const char *text, size_t len, int depth_limit,
                                 size_t node_limit);
void app_json_free(app_json_value_t *value);

/* Object accessors. Each returns false when the key is missing or mistyped. */
const app_json_value_t *app_json_object_get(const app_json_value_t *object, const char *key);
bool app_json_get_string(const app_json_value_t *object, const char *key,
                         const char **out, size_t *out_len);
bool app_json_get_int(const app_json_value_t *object, const char *key, int *out);
bool app_json_get_bool(const app_json_value_t *object, const char *key, bool *out);
bool app_json_get_array(const app_json_value_t *object, const char *key,
                        const app_json_value_t **out);

/* Strict UTF-8 validation (rejects overlong forms, surrogates and > U+10FFFF). */
bool app_json_utf8_valid(const char *text, size_t len);

/* Growable JSON text writer with a hard content-byte limit (excluding NUL).
 * After any failure the builder latches "failed" and further writes are no-ops. */
typedef struct {
    char *data;
    size_t len;
    size_t cap;   /* includes room for the terminating NUL */
    size_t limit; /* maximum content bytes, excluding the terminating NUL */
    bool failed;  /* a write failed (size limit or allocation) */
    bool oom;     /* the failure was an allocation failure */
} app_json_writer_t;

void app_json_writer_init(app_json_writer_t *writer, size_t limit);
void app_json_writer_free(app_json_writer_t *writer);
bool app_json_writer_raw(app_json_writer_t *writer, const char *text, size_t len);
bool app_json_writer_cstr(app_json_writer_t *writer, const char *text);
bool app_json_writer_string(app_json_writer_t *writer, const char *text);
bool app_json_writer_int(app_json_writer_t *writer, int value);

#ifdef __cplusplus
}
#endif
