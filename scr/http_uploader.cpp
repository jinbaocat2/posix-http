#include "http_uploader.h"
#include "log.h"
#include <curl/curl.h>
#include <stdio.h>
#include <string.h>
#include <mutex>
#include <vector>
#include <string>

static std::mutex g_config_mutex;
static bool g_curl_global_ready = false;
static std::string g_mes_url;
static int g_mode = 0; /* 0=auto,1=http_only,2=mqtt_only */
static long g_connect_timeout_sec = 3;
static long g_request_timeout_sec = 5;
static std::vector<std::pair<std::string, std::string> > g_headers;

static const size_t HTTP_RESPONSE_BODY_LIMIT = 4096;

struct ResponseBuffer {
    std::string data;
    size_t size;
    size_t limit;
    bool truncated;
};

static size_t write_response_callback(void *contents, size_t size, size_t nmemb, void *userp)
{
    size_t total = size * nmemb;
    ResponseBuffer *buffer = (ResponseBuffer *)userp;
    if (!buffer || !contents) {
        return 0;
    }

    size_t remaining = (buffer->size < buffer->limit) ? (buffer->limit - buffer->size) : 0;
    size_t copy_size = (total < remaining) ? total : remaining;
    if (copy_size > 0) {
        buffer->data.append((const char *)contents, copy_size);
        buffer->size += copy_size;
    }
    if (copy_size < total) {
        buffer->truncated = true;
    }
    return total;
}

static void set_result_error(HttpUploaderResult *out, int error_code, int curl_code,
                             long http_status, const char *message)
{
    if (!out) {
        return;
    }
    out->error_code = error_code;
    out->transport_code = curl_code;
    out->curl_code = curl_code;
    out->http_status = http_status;
    if (message) {
        snprintf(out->error_message, sizeof(out->error_message), "%s", message);
    }
}

static int append_header(struct curl_slist **headers, const char *line)
{
    struct curl_slist *next = curl_slist_append(*headers, line);
    if (!next) {
        return HTTP_UPLOADER_ERR_NO_MEMORY;
    }
    *headers = next;
    return HTTP_UPLOADER_OK;
}

static int classify_http_status(long http_status)
{
    if (http_status >= 400 && http_status < 500) {
        return HTTP_UPLOADER_ERR_HTTP_CLIENT;
    }
    if (http_status >= 500) {
        return HTTP_UPLOADER_ERR_HTTP_SERVER;
    }
    return HTTP_UPLOADER_ERR_RESPONSE;
}

const char *http_uploader_error_string(int error_code)
{
    switch (error_code) {
    case HTTP_UPLOADER_OK:
        return "ok";
    case HTTP_UPLOADER_ERR_NOT_READY:
        return "uploader not ready";
    case HTTP_UPLOADER_ERR_TRANSPORT:
        return "transport error";
    case HTTP_UPLOADER_ERR_RESPONSE:
        return "unexpected http response";
    case HTTP_UPLOADER_ERR_INVALID_ARG:
        return "invalid argument";
    case HTTP_UPLOADER_ERR_CONFIG:
        return "configuration error";
    case HTTP_UPLOADER_ERR_NO_MEMORY:
        return "out of memory";
    case HTTP_UPLOADER_ERR_TIMEOUT:
        return "request timeout";
    case HTTP_UPLOADER_ERR_HTTP_CLIENT:
        return "http client error";
    case HTTP_UPLOADER_ERR_HTTP_SERVER:
        return "http server error";
    default:
        return "unknown error";
    }
}

int http_uploader_init(const char *mes_url, const char *api_key)
{
    if (!mes_url || mes_url[0] == '\0') return HTTP_UPLOADER_ERR_INVALID_ARG;

    std::lock_guard<std::mutex> lock(g_config_mutex);
    if (!g_curl_global_ready) {
        CURLcode code = curl_global_init(CURL_GLOBAL_DEFAULT);
        if (code != CURLE_OK) {
            log_message("HTTP uploader curl_global_init failed: %s", curl_easy_strerror(code));
            return HTTP_UPLOADER_ERR_CONFIG;
        }
        g_curl_global_ready = true;
    }

    g_mes_url = mes_url;
    g_headers.clear();
    if (api_key && api_key[0] != '\0') {
        g_headers.push_back(std::make_pair(std::string("X-API-Key"), std::string(api_key)));
    }
    return 0;
}

int http_uploader_is_ready(void)
{
    std::lock_guard<std::mutex> lock(g_config_mutex);
    return (g_curl_global_ready && !g_mes_url.empty()) ? 1 : 0;
}

void http_uploader_set_mode(int mode)
{
    std::lock_guard<std::mutex> lock(g_config_mutex);
    g_mode = mode;
}

int http_uploader_get_mode(void)
{
    std::lock_guard<std::mutex> lock(g_config_mutex);
    return g_mode;
}

int http_uploader_set_header(const char *key, const char *value)
{
    if (!key || !value || key[0] == '\0') return HTTP_UPLOADER_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> lock(g_config_mutex);
    for (size_t i = 0; i < g_headers.size(); i++) {
        if (g_headers[i].first == key) {
            g_headers[i].second = value;
            return 0;
        }
    }
    g_headers.push_back(std::make_pair(std::string(key), std::string(value)));
    return 0;
}

void http_uploader_clear_headers(void)
{
    std::lock_guard<std::mutex> lock(g_config_mutex);
    g_headers.clear();
}

int http_uploader_set_timeouts(long connect_timeout_sec, long request_timeout_sec)
{
    if (connect_timeout_sec <= 0 || request_timeout_sec <= 0 ||
        connect_timeout_sec > request_timeout_sec) {
        return HTTP_UPLOADER_ERR_INVALID_ARG;
    }

    std::lock_guard<std::mutex> lock(g_config_mutex);
    g_connect_timeout_sec = connect_timeout_sec;
    g_request_timeout_sec = request_timeout_sec;
    return 0;
}

int http_uploader_send_ex(const char *json_payload, HttpUploaderResult *out)
{
    if (out) memset(out, 0, sizeof(*out));

    if (!json_payload) {
        set_result_error(out, HTTP_UPLOADER_ERR_INVALID_ARG, 0, 0, "json payload is null");
        return HTTP_UPLOADER_ERR_INVALID_ARG;
    }

    std::string mes_url;
    std::vector<std::pair<std::string, std::string> > headers_config;
    long connect_timeout_sec = 0;
    long request_timeout_sec = 0;
    {
        std::lock_guard<std::mutex> lock(g_config_mutex);
        if (!g_curl_global_ready || g_mes_url.empty()) {
            set_result_error(out, HTTP_UPLOADER_ERR_NOT_READY, 0, 0, "uploader not ready");
            return HTTP_UPLOADER_ERR_NOT_READY;
        }
        mes_url = g_mes_url;
        headers_config = g_headers;
        connect_timeout_sec = g_connect_timeout_sec;
        request_timeout_sec = g_request_timeout_sec;
    }

    CURL *curl = curl_easy_init();
    if (!curl) {
        set_result_error(out, HTTP_UPLOADER_ERR_CONFIG, 0, 0, "curl_easy_init failed");
        log_message("HTTP upload failed: curl_easy_init failed");
        return HTTP_UPLOADER_ERR_CONFIG;
    }

    ResponseBuffer response;
    response.size = 0;
    response.limit = HTTP_RESPONSE_BODY_LIMIT;
    response.truncated = false;

    char error_buffer[CURL_ERROR_SIZE];
    memset(error_buffer, 0, sizeof(error_buffer));

    struct curl_slist *headers = NULL;
    if (append_header(&headers, "Content-Type: application/json") != HTTP_UPLOADER_OK ||
        append_header(&headers, "Accept: application/json") != HTTP_UPLOADER_OK) {
        if (headers) {
            curl_slist_free_all(headers);
        }
        curl_easy_cleanup(curl);
        set_result_error(out, HTTP_UPLOADER_ERR_NO_MEMORY, 0, 0, "failed to allocate http headers");
        return HTTP_UPLOADER_ERR_NO_MEMORY;
    }
    for (size_t i = 0; i < headers_config.size(); i++) {
        std::string line = headers_config[i].first + ": " + headers_config[i].second;
        if (append_header(&headers, line.c_str()) != HTTP_UPLOADER_OK) {
            curl_slist_free_all(headers);
            curl_easy_cleanup(curl);
            set_result_error(out, HTTP_UPLOADER_ERR_NO_MEMORY, 0, 0, "failed to allocate custom header");
            return HTTP_UPLOADER_ERR_NO_MEMORY;
        }
    }

    curl_easy_setopt(curl, CURLOPT_URL, mes_url.c_str());
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json_payload);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(json_payload));
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, connect_timeout_sec);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, request_timeout_sec);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, error_buffer);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_response_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);

    CURLcode res = curl_easy_perform(curl);
    long http_status = 0;
    double total_time = 0.0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_status);
    curl_easy_getinfo(curl, CURLINFO_TOTAL_TIME, &total_time);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (out) {
        out->http_status = http_status;
        out->transport_code = (int)res;
        out->curl_code = (int)res;
        out->total_time_ms = (long)(total_time * 1000.0);
        if (!response.data.empty()) {
            strncpy(out->response_body, response.data.c_str(), sizeof(out->response_body) - 1);
            out->response_body[sizeof(out->response_body) - 1] = '\0';
        }
        out->response_truncated = (response.truncated ||
                                  response.data.size() >= sizeof(out->response_body)) ? 1 : 0;
    }

    if (res != CURLE_OK) {
        const char *message = error_buffer[0] ? error_buffer : curl_easy_strerror(res);
        int error_code = (res == CURLE_OPERATION_TIMEDOUT) ?
                         HTTP_UPLOADER_ERR_TIMEOUT : HTTP_UPLOADER_ERR_TRANSPORT;
        set_result_error(out, error_code, (int)res, http_status, message);
        log_message("HTTP upload transport failed: code=%d curl=%d status=%ld cost=%ldms error=%s",
                    error_code, (int)res, http_status, out ? out->total_time_ms : 0, message);
        return error_code;
    }

    if (http_status < 200 || http_status >= 300) {
        char message[128];
        int error_code = classify_http_status(http_status);
        snprintf(message, sizeof(message), "http status %ld", http_status);
        set_result_error(out, error_code, (int)res, http_status, message);
        log_message("HTTP upload response failed: code=%d status=%ld cost=%ldms truncated=%d body=%s",
                    error_code, http_status, out ? out->total_time_ms : 0,
                    out ? out->response_truncated : (response.truncated ? 1 : 0),
                    response.data.c_str());
        return error_code;
    }

    if (out) {
        out->error_code = HTTP_UPLOADER_OK;
    }
    log_message("HTTP upload success: status=%ld cost=%ldms truncated=%d body=%s",
                http_status, out ? out->total_time_ms : 0, response.truncated ? 1 : 0,
                response.data.c_str());
    return HTTP_UPLOADER_OK;
}

int http_uploader_send(const char *json_payload)
{
    HttpUploaderResult result;
    return http_uploader_send_ex(json_payload, &result);
}

void http_uploader_cleanup(void)
{
    std::lock_guard<std::mutex> lock(g_config_mutex);
    g_mes_url.clear();
    g_headers.clear();
    if (g_curl_global_ready) {
        curl_global_cleanup();
        g_curl_global_ready = false;
    }
}
