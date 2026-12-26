// SPDX-License-Identifier: Apache-2.0

#include "app_harness.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "mbedtls/platform_util.h"
#include "sdkconfig.h"

#include "app_harness_json.h"

#define TAG "app_harness"

#define APP_HARNESS_BASE_URL_MAX      256u
#define APP_HARNESS_URL_MAX           512u
#define APP_HARNESS_ERROR_CODE_MAX    48u
#define APP_HARNESS_AUTH_MAX          (APP_HARNESS_DEVICE_TOKEN_CAP + 8u)
#define APP_HARNESS_IO_CHUNK_BYTES    1024u
#define APP_HARNESS_RX_BUFFER_BYTES   1024
#define APP_HARNESS_TX_BUFFER_BYTES   2048
#define APP_HARNESS_ERROR_BODY_MAX    1024u
#define APP_HARNESS_REQUEST_MAX       (16u * 1024u)
#define APP_HARNESS_JSON_DEPTH_LIMIT  12
#define APP_HARNESS_JSON_NODE_LIMIT   512u
#define APP_HARNESS_TIMEOUT_MIN_MS    1000
#define APP_HARNESS_TIMEOUT_MAX_MS    120000

/* All mutable state belongs to one handle. A handle is not thread-safe: callers
 * must serialise requests per handle. The URL and scratch buffers are reused
 * between calls and only touched from inside the calling task. */
struct app_harness {
    char base_url[APP_HARNESS_BASE_URL_MAX];
    char origin[APP_HARNESS_BASE_URL_MAX];
    char url[APP_HARNESS_URL_MAX];
    char token[APP_HARNESS_DEVICE_TOKEN_CAP];
    char auth_value[APP_HARNESS_AUTH_MAX];
    char last_error_code[APP_HARNESS_ERROR_CODE_MAX];
    char io[APP_HARNESS_IO_CHUNK_BYTES];
    int last_http_status;
    int timeout_ms;
    bool is_https;
};

typedef struct {
    esp_http_client_handle_t client;
    int status;
    int64_t content_length; /* -1 when the response has no Content-Length */
} http_response_t;

/* ---- Small helpers ------------------------------------------------------- */

static void diag_reset(app_harness_handle_t h)
{
    h->last_http_status = 0;
    h->last_error_code[0] = '\0';
}

static esp_err_t finish(app_harness_handle_t h, const char *op, esp_err_t err)
{
    if (err == ESP_OK) {
        ESP_LOGD(TAG, "%s: ok (HTTP %d)", op, h->last_http_status);
    } else if (err != ESP_ERR_INVALID_ARG && err != ESP_ERR_INVALID_SIZE &&
               err != APP_HARNESS_ERR_NO_TOKEN && err != APP_HARNESS_ERR_TOO_LARGE) {
        /* Only the fixed operation name, HTTP status and gateway machine error
         * code are logged. Tokens, child text, audio bytes and URLs are not. */
        ESP_LOGW(TAG, "%s: %s (HTTP %d%s%s)", op, app_harness_strerror(err),
                 h->last_http_status, h->last_error_code[0] != '\0' ? ", " : "",
                 h->last_error_code);
    }
    return err;
}

static bool printable_ascii(const char *text, size_t max_len)
{
    if (text == NULL) {
        return false;
    }
    const size_t len = strlen(text);
    if (len == 0 || len > max_len) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        const unsigned char c = (unsigned char)text[i];
        if (c < 0x21 || c > 0x7E) {
            return false;
        }
    }
    return true;
}

static bool url_chars_valid(const char *url)
{
    for (const unsigned char *p = (const unsigned char *)url; *p != '\0'; p++) {
        if (*p < 0x21 || *p > 0x7E || *p == '\\') {
            return false;
        }
    }
    return true;
}

static esp_err_t parse_base_url(struct app_harness *h, const char *base_url)
{
    const size_t len = strlen(base_url);
    if (len == 0 || len >= APP_HARNESS_BASE_URL_MAX || !url_chars_valid(base_url) ||
        strchr(base_url, '?') != NULL || strchr(base_url, '#') != NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t authority_offset;
    if (strncasecmp(base_url, "https://", 8) == 0) {
        h->is_https = true;
        authority_offset = 8;
    } else if (strncasecmp(base_url, "http://", 7) == 0) {
        h->is_https = false;
        authority_offset = 7;
    } else {
        return ESP_ERR_INVALID_ARG;
    }
    const char *authority = base_url + authority_offset;
    const char *path = strchr(authority, '/');
    const size_t authority_len = path != NULL ? (size_t)(path - authority) : strlen(authority);
    if (authority_len == 0 || memchr(authority, '@', authority_len) != NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memcpy(h->base_url, base_url, len + 1);
    size_t base_len = len;
    while (base_len > authority_offset + authority_len && h->base_url[base_len - 1] == '/') {
        h->base_url[--base_len] = '\0';
    }
    memcpy(h->origin, base_url, authority_offset + authority_len);
    h->origin[authority_offset + authority_len] = '\0';
    return ESP_OK;
}

static esp_err_t build_api_url(app_harness_handle_t h, const char *path)
{
    const int written = snprintf(h->url, sizeof(h->url), "%s%s", h->base_url, path);
    if (written < 0 || (size_t)written >= sizeof(h->url)) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

/* Resolves an audio_url from a turn response. Only relative paths or absolute
 * URLs on the configured origin are accepted so the Bearer token is never sent
 * to another host. */
static esp_err_t resolve_audio_url(app_harness_handle_t h, const char *url)
{
    const size_t len = strlen(url);
    if (len == 0 || len >= APP_HARNESS_URL_MAX || !url_chars_valid(url) ||
        strchr(url, '#') != NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    int written;
    if (strncasecmp(url, "https://", 8) == 0 || strncasecmp(url, "http://", 7) == 0) {
        const size_t origin_len = strlen(h->origin);
        if (len <= origin_len || strncasecmp(url, h->origin, origin_len) != 0 ||
            url[origin_len] != '/') {
            return ESP_ERR_INVALID_ARG;
        }
        written = snprintf(h->url, sizeof(h->url), "%s", url);
    } else if (url[0] == '/') {
        if (url[1] == '/' || url[1] == '\\') {
            return ESP_ERR_INVALID_ARG;
        }
        written = snprintf(h->url, sizeof(h->url), "%s%s", h->origin, url);
    } else {
        written = snprintf(h->url, sizeof(h->url), "%s/%s", h->base_url, url);
    }
    if (written < 0 || (size_t)written >= sizeof(h->url)) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

/* ---- JSON field helpers -------------------------------------------------- */

static esp_err_t json_field_string(const app_json_value_t *object, const char *key,
                                   char *dst, size_t cap, bool allow_empty)
{
    const char *value = NULL;
    size_t value_len = 0;
    if (!app_json_get_string(object, key, &value, &value_len)) {
        return APP_HARNESS_ERR_RESPONSE_FORMAT;
    }
    if ((value_len > 0 && memchr(value, '\0', value_len) != NULL) ||
        (!allow_empty && value_len == 0)) {
        return APP_HARNESS_ERR_RESPONSE_FORMAT;
    }
    if (value_len >= cap) {
        return APP_HARNESS_ERR_RESPONSE_TOO_LONG;
    }
    memcpy(dst, value, value_len);
    dst[value_len] = '\0';
    return ESP_OK;
}

/* Extracts the machine error code from an error body. Only [a-z0-9_] is kept,
 * so free-form messages (which may be Chinese) are never exposed. */
static void record_error_code(app_harness_handle_t h, const char *body, size_t len)
{
    h->last_error_code[0] = '\0';
    if (len == 0) {
        return;
    }
    app_json_value_t *root = app_json_parse(body, len, 8, 64);
    if (root == NULL) {
        return;
    }
    const char *code = NULL;
    size_t code_len = 0;
    if (app_json_get_string(root, "error", &code, &code_len) && code != NULL) {
        size_t used = 0;
        for (size_t i = 0; i < code_len && used + 1 < sizeof(h->last_error_code); i++) {
            unsigned char c = (unsigned char)code[i];
            if (c >= 'A' && c <= 'Z') {
                c = (unsigned char)(c - 'A' + 'a');
            }
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_') {
                h->last_error_code[used++] = (char)c;
            } else {
                break;
            }
        }
        h->last_error_code[used] = '\0';
    }
    app_json_free(root);
}

/* ---- Low-level HTTP ------------------------------------------------------ */

static esp_err_t classify_io_failure(esp_http_client_handle_t client)
{
    int e = esp_http_client_get_errno(client);
    if (e == 0) {
        e = errno;
    }
    if (e == ETIMEDOUT || e == EAGAIN || e == EWOULDBLOCK) {
        return APP_HARNESS_ERR_TIMEOUT;
    }
    return APP_HARNESS_ERR_TRANSPORT;
}

static esp_err_t classify_open_failure(esp_http_client_handle_t client, esp_err_t err)
{
    if (err == ESP_ERR_NO_MEM) {
        return ESP_ERR_NO_MEM;
    }
    if (err == ESP_ERR_TIMEOUT || err == ESP_ERR_HTTP_EAGAIN ||
        err == ESP_ERR_HTTP_READ_TIMEOUT || err == ESP_ERR_HTTP_CONNECTING) {
        return APP_HARNESS_ERR_TIMEOUT;
    }
    if (err == ESP_ERR_HTTP_CONNECT) {
        return classify_io_failure(client);
    }
    return APP_HARNESS_ERR_TRANSPORT;
}

static esp_err_t classify_read_failure(esp_http_client_handle_t client, int read_result)
{
    /* esp_http_client_read() returns -ESP_ERR_HTTP_EAGAIN when no data arrived
     * before the timeout and ESP_FAIL for other transport errors. */
    if (read_result == -ESP_ERR_HTTP_EAGAIN || read_result == -ESP_ERR_HTTP_READ_TIMEOUT) {
        return APP_HARNESS_ERR_TIMEOUT;
    }
    return classify_io_failure(client);
}

/* Reads at most cap bytes of the response body into dst and NUL-terminates it
 * at dst[used]. If the body is larger, returns APP_HARNESS_ERR_RESPONSE_TOO_LARGE
 * and sets *out_len to the number of bytes already copied. */
static esp_err_t read_fixed_body(app_harness_handle_t h, esp_http_client_handle_t client,
                                 int64_t content_length, char *dst, size_t cap,
                                 size_t *out_len)
{
    *out_len = 0;
    dst[0] = '\0';
    if (content_length == 0) {
        return ESP_OK;
    }
    size_t used = 0;
    for (;;) {
        if (content_length > 0 && (int64_t)used >= content_length) {
            break;
        }
        if (used >= cap) {
            /* The destination is full; probe whether the peer still has data.
             * For Content-Length responses used == content_length is caught above. */
            const int rd = esp_http_client_read(client, h->io, (int)sizeof(h->io));
            if (rd > 0) {
                *out_len = used;
                return APP_HARNESS_ERR_RESPONSE_TOO_LARGE;
            }
            if (rd == 0) {
                if (content_length > 0 && (int64_t)used < content_length) {
                    return APP_HARNESS_ERR_TRANSPORT;
                }
                break;
            }
            *out_len = used;
            return classify_read_failure(client, rd);
        }
        const size_t room = cap - used;
        const int want = (int)(room < sizeof(h->io) ? room : sizeof(h->io));
        const int rd = esp_http_client_read(client, dst + used, want);
        if (rd > 0) {
            used += (size_t)rd;
            continue;
        }
        if (rd == 0) {
            if (content_length > 0 && (int64_t)used < content_length) {
                *out_len = used;
                return APP_HARNESS_ERR_TRANSPORT;
            }
            break;
        }
        *out_len = used;
        return classify_read_failure(client, rd);
    }
    dst[used] = '\0';
    *out_len = used;
    return ESP_OK;
}

/* Performs one request and returns the client positioned after the response
 * headers when the status is 2xx. Non-2xx responses are consumed here (bounded
 * error body, only the machine error code is kept) and reported as
 * APP_HARNESS_ERR_HTTP_STATUS. On failure *out is left without a client. */
static esp_err_t http_obtain(app_harness_handle_t h, const char *op,
                             esp_http_client_method_t method, bool auth,
                             const char *content_type, const char *accept,
                             const void *body, size_t body_len, http_response_t *out)
{
    (void)op;
    out->client = NULL;
    out->status = 0;
    out->content_length = -1;

    if (auth && h->token[0] == '\0') {
        return APP_HARNESS_ERR_NO_TOKEN;
    }

    esp_http_client_config_t config = {
        .url = h->url,
        .method = method,
        .timeout_ms = h->timeout_ms,
        .disable_auto_redirect = true,
        .buffer_size = APP_HARNESS_RX_BUFFER_BYTES,
        .buffer_size_tx = APP_HARNESS_TX_BUFFER_BYTES,
        .user_agent = "app_harness/1.0",
        .keep_alive_enable = false,
    };
    if (h->is_https) {
#if defined(CONFIG_MBEDTLS_CERTIFICATE_BUNDLE) && CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
        /* Verify the server against the mbedTLS CA bundle; certificate checks
         * are never disabled. */
        config.crt_bundle_attach = esp_crt_bundle_attach;
#else
        ESP_LOGW(TAG, "%s: HTTPS requires CONFIG_MBEDTLS_CERTIFICATE_BUNDLE", op);
        return ESP_ERR_NOT_SUPPORTED;
#endif
    }

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = ESP_OK;

    err = esp_http_client_set_header(client, "Accept", accept);
    if (err == ESP_OK && body_len > 0 && content_type != NULL) {
        err = esp_http_client_set_header(client, "Content-Type", content_type);
    }
    if (err == ESP_OK && auth) {
        const int written = snprintf(h->auth_value, sizeof(h->auth_value), "Bearer %s",
                                     h->token);
        if (written < 0 || (size_t)written >= sizeof(h->auth_value)) {
            err = ESP_FAIL;
        } else {
            err = esp_http_client_set_header(client, "Authorization", h->auth_value);
        }
        /* The client keeps its own copy; do not leave the header in our buffer. */
        mbedtls_platform_zeroize(h->auth_value, sizeof(h->auth_value));
    }
    if (err != ESP_OK) {
        err = (err == ESP_ERR_NO_MEM) ? ESP_ERR_NO_MEM : APP_HARNESS_ERR_TRANSPORT;
        goto done;
    }

    err = esp_http_client_open(client, body_len > 0 ? (int)body_len : 0);
    if (err != ESP_OK) {
        err = classify_open_failure(client, err);
        goto done;
    }

    if (body_len > 0) {
        size_t sent = 0;
        while (sent < body_len) {
            errno = 0;
            const int written = esp_http_client_write(client, (const char *)body + sent,
                                                      (int)(body_len - sent));
            if (written <= 0) {
                err = classify_io_failure(client);
                goto done;
            }
            sent += (size_t)written;
        }
    }

    const int64_t header_result = esp_http_client_fetch_headers(client);
    if (header_result < 0) {
        err = header_result == -ESP_ERR_HTTP_EAGAIN ? APP_HARNESS_ERR_TIMEOUT
                                                    : classify_io_failure(client);
        goto done;
    }

    const int status = esp_http_client_get_status_code(client);
    h->last_http_status = status;
    const int64_t content_length = esp_http_client_get_content_length(client);
    if (status < 200 || status >= 300) {
        char *error_body = malloc(APP_HARNESS_ERROR_BODY_MAX);
        if (error_body != NULL && content_length != 0) {
            size_t error_len = 0;
            (void)read_fixed_body(h, client, content_length, error_body,
                                  APP_HARNESS_ERROR_BODY_MAX - 1, &error_len);
            record_error_code(h, error_body, error_len);
        }
        free(error_body);
        err = APP_HARNESS_ERR_HTTP_STATUS;
        goto done;
    }

    out->client = client;
    out->status = status;
    out->content_length = content_length;
    return ESP_OK;

done:
    if (client != NULL) {
        esp_http_client_cleanup(client);
    }
    return err;
}

/* Builds the URL, performs the request (optionally with a body) and parses the
 * 2xx JSON response into a DOM object owned by the caller. */
static esp_err_t json_exchange(app_harness_handle_t h, const char *op,
                               esp_http_client_method_t method, const char *path, bool auth,
                               const char *content_type, const void *body, size_t body_len,
                               app_json_value_t **root_out)
{
    *root_out = NULL;
    esp_err_t err = build_api_url(h, path);
    if (err != ESP_OK) {
        return err;
    }
    http_response_t response;
    err = http_obtain(h, op, method, auth, content_type, "application/json", body, body_len,
                      &response);
    if (err != ESP_OK) {
        return err;
    }

    char *buffer = malloc(APP_HARNESS_JSON_MAX_BYTES + 1);
    if (buffer == NULL) {
        esp_http_client_cleanup(response.client);
        return ESP_ERR_NO_MEM;
    }
    size_t body_read = 0;
    err = read_fixed_body(h, response.client, response.content_length, buffer,
                          APP_HARNESS_JSON_MAX_BYTES, &body_read);
    esp_http_client_cleanup(response.client);
    if (err == ESP_OK) {
        buffer[body_read] = '\0';
        app_json_value_t *root = app_json_parse(buffer, body_read,
                                                APP_HARNESS_JSON_DEPTH_LIMIT,
                                                APP_HARNESS_JSON_NODE_LIMIT);
        if (root == NULL || root->type != APP_JSON_OBJECT) {
            if (root != NULL) {
                app_json_free(root);
            }
            err = APP_HARNESS_ERR_RESPONSE_FORMAT;
        } else {
            *root_out = root;
        }
    }
    /* Responses may contain the one-time device token or child-facing text;
     * neither stays in heap memory after this call. */
    mbedtls_platform_zeroize(buffer, APP_HARNESS_JSON_MAX_BYTES + 1);
    free(buffer);
    return err;
}

/* ---- Public API: lifecycle and configuration ----------------------------- */

esp_err_t app_harness_init(app_harness_handle_t *out, const char *base_url,
                           const char *device_token_or_null)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (base_url == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    struct app_harness *h = calloc(1, sizeof(*h));
    if (h == NULL) {
        return ESP_ERR_NO_MEM;
    }
    h->timeout_ms = APP_HARNESS_DEFAULT_TIMEOUT_MS;
    esp_err_t err = parse_base_url(h, base_url);
    if (err == ESP_OK) {
        err = app_harness_set_token(h, device_token_or_null);
    }
    if (err != ESP_OK) {
        mbedtls_platform_zeroize(h, sizeof(*h));
        free(h);
        return err;
    }
    *out = h;
    return ESP_OK;
}

void app_harness_deinit(app_harness_handle_t handle)
{
    if (handle == NULL) {
        return;
    }
    mbedtls_platform_zeroize(handle, sizeof(*handle));
    free(handle);
}

esp_err_t app_harness_set_token(app_harness_handle_t handle, const char *device_token_or_null)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const bool has_token = device_token_or_null != NULL && device_token_or_null[0] != '\0';
    if (has_token && !printable_ascii(device_token_or_null, APP_HARNESS_DEVICE_TOKEN_CAP - 1)) {
        return ESP_ERR_INVALID_ARG;
    }
    mbedtls_platform_zeroize(handle->token, sizeof(handle->token));
    if (has_token) {
        const size_t len = strlen(device_token_or_null);
        memcpy(handle->token, device_token_or_null, len + 1);
    }
    return ESP_OK;
}

bool app_harness_has_token(app_harness_handle_t handle)
{
    return handle != NULL && handle->token[0] != '\0';
}

esp_err_t app_harness_set_timeout_ms(app_harness_handle_t handle, int timeout_ms)
{
    if (handle == NULL || timeout_ms < APP_HARNESS_TIMEOUT_MIN_MS ||
        timeout_ms > APP_HARNESS_TIMEOUT_MAX_MS) {
        return ESP_ERR_INVALID_ARG;
    }
    handle->timeout_ms = timeout_ms;
    return ESP_OK;
}

int app_harness_last_http_status(app_harness_handle_t handle)
{
    return handle != NULL ? handle->last_http_status : 0;
}

const char *app_harness_last_error_code(app_harness_handle_t handle)
{
    return handle != NULL ? handle->last_error_code : "";
}

const char *app_harness_strerror(esp_err_t err)
{
    switch (err) {
    case ESP_OK:
        return "ok";
    case ESP_ERR_NO_MEM:
        return "out of memory";
    case ESP_ERR_INVALID_ARG:
        return "invalid argument";
    case ESP_ERR_INVALID_SIZE:
        return "value or request does not fit the configured size limit";
    case ESP_ERR_TIMEOUT:
        return "operation timed out";
    case ESP_ERR_NOT_SUPPORTED:
        return "not supported by this build (HTTPS needs the mbedTLS CA bundle)";
    case APP_HARNESS_ERR_NO_TOKEN:
        return "no device token; pair first or call app_harness_set_token()";
    case APP_HARNESS_ERR_TRANSPORT:
        return "network transport failed (connection, TLS, DNS, write or incomplete read)";
    case APP_HARNESS_ERR_TIMEOUT:
        return "network operation timed out";
    case APP_HARNESS_ERR_HTTP_STATUS:
        return "gateway returned a non-2xx HTTP status (see app_harness_last_http_status())";
    case APP_HARNESS_ERR_RESPONSE_TOO_LARGE:
        return "response body exceeded the client limit";
    case APP_HARNESS_ERR_RESPONSE_FORMAT:
        return "malformed JSON response or unexpected field/type";
    case APP_HARNESS_ERR_RESPONSE_TOO_LONG:
        return "a response field or array exceeded the fixed output capacity";
    case APP_HARNESS_ERR_TOO_LARGE:
        return "input exceeds the allowed audio size";
    default:
        return esp_err_to_name(err);
    }
}

/* ---- Public API: endpoints ----------------------------------------------- */

esp_err_t app_harness_health(app_harness_handle_t handle, app_harness_health_t *out)
{
    if (handle == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    diag_reset(handle);
    app_json_value_t *root = NULL;
    esp_err_t err = json_exchange(handle, "health", HTTP_METHOD_GET, "/api/v1/health", false,
                                  NULL, NULL, 0, &root);
    if (err == ESP_OK) {
        bool ok = false;
        if (!app_json_get_bool(root, "ok", &ok)) {
            err = APP_HARNESS_ERR_RESPONSE_FORMAT;
        } else {
            err = json_field_string(root, "mode", out->mode, sizeof(out->mode), false);
            if (err == ESP_OK) {
                out->ok = ok;
            }
        }
    }
    if (root != NULL) {
        app_json_free(root);
    }
    if (err != ESP_OK) {
        memset(out, 0, sizeof(*out));
    }
    return finish(handle, "health", err);
}

static bool is_pair_code(const char *code)
{
    for (int i = 0; i < 6; i++) {
        if (code[i] < '0' || code[i] > '9') {
            return false;
        }
    }
    return code[6] == '\0';
}

esp_err_t app_harness_pair(app_harness_handle_t handle, const char *code,
                           app_harness_pairing_t *out)
{
    if (handle == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    diag_reset(handle);
    if (code == NULL || !is_pair_code(code)) {
        return ESP_ERR_INVALID_ARG;
    }

    app_json_writer_t writer;
    app_json_writer_init(&writer, APP_HARNESS_REQUEST_MAX);
    const bool built = app_json_writer_cstr(&writer, "{\"code\":") &&
                       app_json_writer_string(&writer, code) &&
                       app_json_writer_cstr(&writer, "}");
    esp_err_t err = built ? ESP_OK : (writer.oom ? ESP_ERR_NO_MEM : ESP_ERR_INVALID_SIZE);
    app_json_value_t *root = NULL;
    if (err == ESP_OK) {
        err = json_exchange(handle, "pair", HTTP_METHOD_POST, "/api/v1/pair", false,
                            "application/json", writer.data, writer.len, &root);
    }
    if (writer.data != NULL) {
        mbedtls_platform_zeroize(writer.data, writer.cap);
    }
    app_json_writer_free(&writer);

    if (err == ESP_OK) {
        err = json_field_string(root, "device_id", out->device_id, sizeof(out->device_id), false);
        if (err == ESP_OK) {
            err = json_field_string(root, "device_token", out->device_token,
                                    sizeof(out->device_token), false);
        }
        if (err == ESP_OK) {
            /* Adopt the newly issued token so the next call can use it directly. */
            err = app_harness_set_token(handle, out->device_token);
        }
    }
    if (root != NULL) {
        app_json_free(root);
    }
    if (err != ESP_OK) {
        mbedtls_platform_zeroize(out, sizeof(*out));
    }
    return finish(handle, "pair", err);
}

esp_err_t app_harness_bootstrap(app_harness_handle_t handle, app_harness_bootstrap_t *out)
{
    if (handle == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    diag_reset(handle);
    app_json_value_t *root = NULL;
    esp_err_t err = json_exchange(handle, "bootstrap", HTTP_METHOD_GET, "/api/v1/bootstrap",
                                  true, NULL, NULL, 0, &root);
    if (err == ESP_OK) {
        if (!app_json_get_int(root, "age_code", &out->age_code) ||
            !app_json_get_int(root, "theme", &out->theme)) {
            err = APP_HARNESS_ERR_RESPONSE_FORMAT;
        } else {
            /* session_limit, volume, captions and language are optional. */
            (void)app_json_get_int(root, "session_limit", &out->session_limit);
            int volume = -1;
            if (app_json_get_int(root, "volume", &volume)) {
                out->volume = volume;
            } else {
                out->volume = -1;
            }
            bool captions = true;
            out->captions = app_json_get_bool(root, "captions", &captions) ? (captions ? 1 : 0) : -1;
            char lang[8] = {0};
            out->language = 0;
            if (json_field_string(root, "language", lang, sizeof(lang), false) == ESP_OK) {
                out->language = strcmp(lang, "en") == 0 ? 2 : (strcmp(lang, "zh") == 0 ? 1 : 0);
            }
            err = json_field_string(root, "profile", out->profile, sizeof(out->profile), false);
        }
    }
    if (root != NULL) {
        app_json_free(root);
    }
    if (err != ESP_OK) {
        memset(out, 0, sizeof(*out));
    }
    return finish(handle, "bootstrap", err);
}

static bool valid_age_code(int value)
{
    return value == 24 || value == 35 || value == 46;
}

static bool valid_language(int value)
{
    return value == 1 || value == 2;
}

static bool valid_theme(int value)
{
    return value >= 0 && value <= 5;
}

esp_err_t app_harness_put_preferences(app_harness_handle_t handle, int age_code,
                                      int language, int theme, int volume, bool captions)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    diag_reset(handle);
    if (!valid_age_code(age_code) || !valid_language(language) ||
        !valid_theme(theme) || volume < 0 || volume > 100) {
        return ESP_ERR_INVALID_ARG;
    }
    app_json_writer_t writer;
    app_json_writer_init(&writer, APP_HARNESS_REQUEST_MAX);
    const bool built = app_json_writer_cstr(&writer, "{\"age_code\":") &&
                       app_json_writer_int(&writer, age_code) &&
                       app_json_writer_cstr(&writer, language == 2 ? ",\"language\":\"en\"" : ",\"language\":\"zh\"") &&
                       app_json_writer_cstr(&writer, ",\"theme\":") &&
                       app_json_writer_int(&writer, theme) &&
                       app_json_writer_cstr(&writer, ",\"volume\":") &&
                       app_json_writer_int(&writer, volume) &&
                       app_json_writer_cstr(&writer, captions ? ",\"captions\":true}" : ",\"captions\":false}");
    esp_err_t err = built ? ESP_OK : (writer.oom ? ESP_ERR_NO_MEM : ESP_ERR_INVALID_SIZE);
    app_json_value_t *root = NULL;
    if (err == ESP_OK) {
        err = json_exchange(handle, "preferences", HTTP_METHOD_PUT, "/api/v1/preferences",
                            true, "application/json", writer.data, writer.len, &root);
    }
    app_json_writer_free(&writer);
    if (err == ESP_OK) {
        bool ok = false;
        if (!app_json_get_bool(root, "ok", &ok) || !ok) {
            err = APP_HARNESS_ERR_RESPONSE_FORMAT;
        }
    }
    if (root != NULL) {
        app_json_free(root);
    }
    return finish(handle, "preferences", err);
}

static esp_err_t copy_segment(const app_json_value_t *item, app_harness_segment_t *segment)
{
    if (item == NULL || item->type != APP_JSON_OBJECT) {
        return APP_HARNESS_ERR_RESPONSE_FORMAT;
    }
    esp_err_t err = json_field_string(item, "text", segment->text, sizeof(segment->text), false);
    if (err != ESP_OK) {
        return err;
    }
    err = json_field_string(item, "mood", segment->mood, sizeof(segment->mood), false);
    if (err != ESP_OK) {
        return err;
    }
    const app_json_value_t *audio = app_json_object_get(item, "audio_url");
    if (audio == NULL) {
        return APP_HARNESS_ERR_RESPONSE_FORMAT;
    }
    if (audio->type == APP_JSON_NULL) {
        segment->audio_url[0] = '\0';
        return ESP_OK;
    }
    if (audio->type != APP_JSON_STRING) {
        return APP_HARNESS_ERR_RESPONSE_FORMAT;
    }
    if (audio->u.string.len > 0 && memchr(audio->u.string.ptr, '\0', audio->u.string.len) != NULL) {
        return APP_HARNESS_ERR_RESPONSE_FORMAT;
    }
    if (audio->u.string.len >= sizeof(segment->audio_url)) {
        return APP_HARNESS_ERR_RESPONSE_TOO_LONG;
    }
    memcpy(segment->audio_url, audio->u.string.ptr, audio->u.string.len);
    segment->audio_url[audio->u.string.len] = '\0';
    return ESP_OK;
}

static esp_err_t parse_turn_response(const app_json_value_t *root, app_harness_turn_t *out)
{
    esp_err_t err = json_field_string(root, "turn_id", out->turn_id, sizeof(out->turn_id), false);
    if (err != ESP_OK) {
        return err;
    }
    err = json_field_string(root, "session_id", out->session_id, sizeof(out->session_id), false);
    if (err != ESP_OK) {
        return err;
    }

    const app_json_value_t *segments = NULL;
    if (!app_json_get_array(root, "segments", &segments)) {
        return APP_HARNESS_ERR_RESPONSE_FORMAT;
    }
    if (segments->u.array.count == 0) {
        return APP_HARNESS_ERR_RESPONSE_FORMAT;
    }
    if (segments->u.array.count > APP_HARNESS_MAX_SEGMENTS) {
        return APP_HARNESS_ERR_RESPONSE_TOO_LONG;
    }
    for (size_t i = 0; i < segments->u.array.count; i++) {
        err = copy_segment(segments->u.array.items[i], &out->segments[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    out->segment_count = (int)segments->u.array.count;

    const app_json_value_t *choices = NULL;
    if (!app_json_get_array(root, "choices", &choices)) {
        return APP_HARNESS_ERR_RESPONSE_FORMAT;
    }
    if (choices->u.array.count > APP_HARNESS_MAX_CHOICES) {
        return APP_HARNESS_ERR_RESPONSE_TOO_LONG;
    }
    for (size_t i = 0; i < choices->u.array.count; i++) {
        const app_json_value_t *item = choices->u.array.items[i];
        if (item == NULL || item->type != APP_JSON_OBJECT) {
            return APP_HARNESS_ERR_RESPONSE_FORMAT;
        }
        err = json_field_string(item, "id", out->choices[i].id, sizeof(out->choices[i].id), false);
        if (err != ESP_OK) {
            return err;
        }
        err = json_field_string(item, "label", out->choices[i].label,
                                sizeof(out->choices[i].label), false);
        if (err != ESP_OK) {
            return err;
        }
    }
    out->choice_count = (int)choices->u.array.count;

    bool ending = false;
    if (!app_json_get_bool(root, "ending", &ending)) {
        return APP_HARNESS_ERR_RESPONSE_FORMAT;
    }
    /* The gateway never combines ending=true with pending choices; refuse such
     * a contradictory response so the UI cannot offer a dead choice. */
    if (ending && out->choice_count != 0) {
        return APP_HARNESS_ERR_RESPONSE_FORMAT;
    }
    out->ending = ending;
    return ESP_OK;
}

esp_err_t app_harness_turn(app_harness_handle_t handle, app_harness_input_kind_t kind,
                           int seed, const char *text, const char *choice_id,
                           const char *session_id, app_harness_turn_t *out)
{
    if (handle == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    diag_reset(handle);

    app_json_writer_t writer;
    app_json_writer_init(&writer, APP_HARNESS_REQUEST_MAX);
    bool built = false;
    esp_err_t err = ESP_OK;

    switch (kind) {
    case APP_HARNESS_INPUT_SEED:
        if (seed < -1 || seed > 2) {
            err = ESP_ERR_INVALID_ARG;
            break;
        }
        built = app_json_writer_cstr(&writer, "{\"input\":\"seed\"");
        if (built && seed >= 0) {
            built = app_json_writer_cstr(&writer, ",\"seed\":") &&
                    app_json_writer_int(&writer, seed);
        }
        built = built && app_json_writer_cstr(&writer, "}");
        break;
    case APP_HARNESS_INPUT_FREE:
        built = app_json_writer_cstr(&writer, "{\"input\":\"free\"}");
        break;
    case APP_HARNESS_INPUT_TEXT: {
        if (text == NULL) {
            err = ESP_ERR_INVALID_ARG;
            break;
        }
        const size_t text_len = strlen(text);
        if (text_len == 0 || text_len > APP_HARNESS_TEXT_MAX_BYTES ||
            !app_json_utf8_valid(text, text_len)) {
            err = ESP_ERR_INVALID_ARG;
            break;
        }
        built = app_json_writer_cstr(&writer, "{\"input\":\"text\",\"text\":") &&
                app_json_writer_string(&writer, text) &&
                app_json_writer_cstr(&writer, "}");
        break;
    }
    case APP_HARNESS_INPUT_CHOICE:
        if (!printable_ascii(choice_id, 63) ||
            (session_id != NULL && session_id[0] != '\0' && !printable_ascii(session_id, 63))) {
            err = ESP_ERR_INVALID_ARG;
            break;
        }
        built = app_json_writer_cstr(&writer, "{\"input\":\"choice\",\"choice_id\":") &&
                app_json_writer_string(&writer, choice_id);
        if (built && session_id != NULL && session_id[0] != '\0') {
            built = app_json_writer_cstr(&writer, ",\"session_id\":") &&
                    app_json_writer_string(&writer, session_id);
        }
        built = built && app_json_writer_cstr(&writer, "}");
        break;
    default:
        err = ESP_ERR_INVALID_ARG;
        break;
    }

    app_json_value_t *root = NULL;
    if (err == ESP_OK) {
        if (!built) {
            err = writer.oom ? ESP_ERR_NO_MEM : ESP_ERR_INVALID_SIZE;
        } else {
            err = json_exchange(handle, "turn", HTTP_METHOD_POST, "/api/v1/turns", true,
                                "application/json", writer.data, writer.len, &root);
        }
    }
    if (writer.data != NULL) {
        /* The body can contain child-provided text. */
        mbedtls_platform_zeroize(writer.data, writer.cap);
    }
    app_json_writer_free(&writer);

    if (err == ESP_OK) {
        err = parse_turn_response(root, out);
    }
    if (root != NULL) {
        app_json_free(root);
    }
    if (err != ESP_OK) {
        memset(out, 0, sizeof(*out));
    }
    return finish(handle, "turn", err);
}

esp_err_t app_harness_asr(app_harness_handle_t handle, const void *audio, size_t audio_len,
                          const char *content_type, char *text, size_t text_cap)
{
    if (handle == NULL || audio == NULL || audio_len == 0 || text == NULL || text_cap == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    text[0] = '\0';
    diag_reset(handle);
    const char *const resolved_type = content_type != NULL ? content_type : "audio/wav";
    if (!printable_ascii(resolved_type, 63)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (audio_len > APP_HARNESS_ASR_MAX_BYTES) {
        return APP_HARNESS_ERR_TOO_LARGE;
    }

    app_json_value_t *root = NULL;
    esp_err_t err = json_exchange(handle, "asr", HTTP_METHOD_POST, "/api/v1/asr", true,
                                  resolved_type, audio, audio_len, &root);
    if (err == ESP_OK) {
        const app_json_value_t *value = app_json_object_get(root, "text");
        if (value == NULL || value->type != APP_JSON_STRING ||
            (value->u.string.len > 0 &&
             memchr(value->u.string.ptr, '\0', value->u.string.len) != NULL)) {
            err = APP_HARNESS_ERR_RESPONSE_FORMAT;
        } else if (value->u.string.len >= text_cap) {
            err = APP_HARNESS_ERR_RESPONSE_TOO_LONG;
        } else {
            memcpy(text, value->u.string.ptr, value->u.string.len);
            text[value->u.string.len] = '\0';
        }
    }
    if (root != NULL) {
        app_json_free(root);
    }
    if (err != ESP_OK) {
        text[0] = '\0';
    }
    return finish(handle, "asr", err);
}

/* Reads a 2xx audio body into a malloc'd buffer bounded by
 * APP_HARNESS_AUDIO_MAX_BYTES. */
static esp_err_t read_audio_body(app_harness_handle_t h, const http_response_t *response,
                                 uint8_t **out, size_t *out_len)
{
    const int64_t content_length = response->content_length;
    if (content_length > (int64_t)APP_HARNESS_AUDIO_MAX_BYTES) {
        return APP_HARNESS_ERR_RESPONSE_TOO_LARGE;
    }
    if (content_length == 0) {
        return APP_HARNESS_ERR_RESPONSE_FORMAT; /* an empty audio body is unusable */
    }
    size_t cap = content_length > 0 ? (size_t)content_length : 4096;
    uint8_t *buffer = malloc(cap);
    if (buffer == NULL) {
        return ESP_ERR_NO_MEM;
    }
    size_t used = 0;
    esp_err_t err = ESP_OK;
    for (;;) {
        if (content_length > 0 && (int64_t)used >= content_length) {
            break;
        }
        if (used == cap) {
            if (cap >= APP_HARNESS_AUDIO_MAX_BYTES) {
                /* At the hard limit: probe whether the peer still sends data. */
                const int rd = esp_http_client_read(response->client, h->io, (int)sizeof(h->io));
                if (rd > 0) {
                    err = APP_HARNESS_ERR_RESPONSE_TOO_LARGE;
                    break;
                }
                if (rd == 0) {
                    break;
                }
                err = classify_read_failure(response->client, rd);
                break;
            }
            size_t new_cap = cap * 2;
            if (new_cap > APP_HARNESS_AUDIO_MAX_BYTES) {
                new_cap = APP_HARNESS_AUDIO_MAX_BYTES;
            }
            uint8_t *grown = realloc(buffer, new_cap);
            if (grown == NULL) {
                err = ESP_ERR_NO_MEM;
                break;
            }
            buffer = grown;
            cap = new_cap;
        }
        const size_t room = cap - used;
        const int want = (int)(room < sizeof(h->io) ? room : sizeof(h->io));
        const int rd = esp_http_client_read(response->client, (char *)buffer + used, want);
        if (rd > 0) {
            used += (size_t)rd;
            continue;
        }
        if (rd == 0) {
            if (content_length > 0 && (int64_t)used < content_length) {
                err = APP_HARNESS_ERR_TRANSPORT;
            }
            break;
        }
        err = classify_read_failure(response->client, rd);
        break;
    }
    if (err == ESP_OK && used == 0) {
        err = APP_HARNESS_ERR_RESPONSE_FORMAT;
    }
    if (err != ESP_OK) {
        free(buffer);
        return err;
    }
    *out = buffer;
    *out_len = used;
    return ESP_OK;
}

esp_err_t app_harness_download_audio(app_harness_handle_t handle, const char *url,
                                     uint8_t **out, size_t *out_len)
{
    if (out != NULL) {
        *out = NULL;
    }
    if (out_len != NULL) {
        *out_len = 0;
    }
    if (handle == NULL || url == NULL || out == NULL || out_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    diag_reset(handle);
    esp_err_t err = resolve_audio_url(handle, url);
    if (err != ESP_OK) {
        return finish(handle, "audio", err);
    }
    http_response_t response;
    err = http_obtain(handle, "audio", HTTP_METHOD_GET, true, NULL, "audio/*", NULL, 0,
                      &response);
    if (err != ESP_OK) {
        return finish(handle, "audio", err);
    }
    err = read_audio_body(handle, &response, out, out_len);
    esp_http_client_cleanup(response.client);
    if (err != ESP_OK) {
        *out = NULL;
        *out_len = 0;
    }
    return finish(handle, "audio", err);
}

