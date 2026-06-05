#include "backend_api.h"
#include "log.h"
#include "devices.h"
#include "http_uploader.h"
#include "db.h"
#include "upload_queue.h"
#include "auth_utils.h"
#include <cjson/cJSON.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdint.h>
#include <time.h>
#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#define CLOSE_SOCKET closesocket
#else
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#define CLOSE_SOCKET close
#endif

#define API_RECV_BUFFER 8192
#define ADMIN_USERNAME "admin"
#define MIN_ADMIN_PASSWORD_LEN 6

static int api_listen_fd = -1;
static pthread_t api_thread;
static int api_running = 0;
static int api_thread_created = 0;
static int api_port = 0;

static int parse_query_param(const char *path, const char *key, char *value, size_t value_len);
static int parse_device_id(cJSON *item, int *out_deviceCode, char *out_deviceId, size_t out_len);
static int devices_get_code_by_type_alias(const char *deviceType);
static cJSON *build_latest_measure_data(const Device *snapshot);
static void add_measure_fields_to_item(cJSON *item, const char *deviceId);
static int extract_bearer_token(const char *authorization, char *token, size_t token_len);
static int request_requires_auth(const char *method, const char *path);
static int path_matches(const char *path, const char *route);
static int verify_admin_password(const char *password, char *stored_hash, size_t stored_hash_len,
                                 char *stored_salt, size_t stored_salt_len);

static void format_local_iso8601(char *out, size_t out_len, time_t now)
{
    if (!out || out_len == 0) return;
    struct tm local_tm;
    struct tm gmt_tm;
#if defined(_WIN32) && !defined(localtime_r)
    localtime_s(&local_tm, &now);
    gmtime_s(&gmt_tm, &now);
#else
    localtime_r(&now, &local_tm);
    gmtime_r(&now, &gmt_tm);
#endif
    time_t local_epoch = mktime(&local_tm);
    time_t gmt_epoch = mktime(&gmt_tm);
    long offset_seconds = (long)difftime(local_epoch, gmt_epoch);
    char sign = '+';
    if (offset_seconds < 0) {
        sign = '-';
        offset_seconds = -offset_seconds;
    }
    int offset_hours = (int)(offset_seconds / 3600);
    int offset_minutes = (int)((offset_seconds % 3600) / 60);
    snprintf(out, out_len, "%04d-%02d-%02dT%02d:%02d:%02d%c%02d:%02d",
             local_tm.tm_year + 1900, local_tm.tm_mon + 1, local_tm.tm_mday,
             local_tm.tm_hour, local_tm.tm_min, local_tm.tm_sec,
             sign, offset_hours, offset_minutes);
}

static int parse_optional_device_code(const char *path, int *deviceCode)
{
    char deviceIdValue[64] = {0};
    if (parse_query_param(path, "deviceId", deviceIdValue, sizeof(deviceIdValue)) != 0) {
        *deviceCode = -1;
        return 0;
    }
    cJSON *temp = cJSON_CreateString(deviceIdValue);
    char deviceId[64] = {0};
    int rc = parse_device_id(temp, deviceCode, deviceId, sizeof(deviceId));
    cJSON_Delete(temp);
    return rc;
}

static int send_http_response(int clientfd, int code, const char *status, const char *body)
{
    char header[512];
    int body_len = body ? (int)strlen(body) : 0;
    int n = snprintf(header, sizeof(header),
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: application/json; charset=utf-8\r\n"
                     "Access-Control-Allow-Origin: *\r\n"
                     "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
                     "Access-Control-Allow-Headers: Content-Type, Authorization, X-Requested-With\r\n"
                     "Content-Length: %d\r\n"
                     "Connection: close\r\n"
                     "\r\n",
                     code, status, body_len);
    if (n > 0) send(clientfd, header, n, 0);
    if (body_len > 0) send(clientfd, body, body_len, 0);
    return 0;
}

static int ascii_iequal_prefix(const char *text, const char *prefix)
{
    if (!text || !prefix) return 0;
    while (*prefix) {
        char a = *text++;
        char b = *prefix++;
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return 0;
    }
    return 1;
}

static void send_api_data_response(int clientfd, const char *data_json)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "code", 0);
    cJSON_AddStringToObject(root, "message", "ok");

    cJSON *data = data_json ? cJSON_Parse(data_json) : NULL;
    if (!data) {
        data = cJSON_CreateArray();
    }
    cJSON_AddItemToObject(root, "data", data);

    char *body = cJSON_PrintUnformatted(root);
    send_http_response(clientfd, 200, "OK", body ? body : "{\"code\":0,\"message\":\"ok\",\"data\":[]}");
    if (body) free(body);
    cJSON_Delete(root);
}

static int path_matches(const char *path, const char *route)
{
    if (!path || !route) return 0;
    size_t route_len = strlen(route);
    if (strncmp(path, route, route_len) != 0) return 0;
    return path[route_len] == '\0' || path[route_len] == '?';
}

static int request_requires_auth(const char *method, const char *path)
{
    if (!method || !path) return 0;
    if (strcmp(method, "OPTIONS") == 0) return 0;
    if (strcmp(method, "GET") == 0 && path_matches(path, "/api/health")) return 0;
    if (strcmp(method, "GET") == 0 && path_matches(path, "/api/auth/status")) return 0;
    if (strcmp(method, "POST") == 0 && path_matches(path, "/api/auth/bootstrap")) return 0;
    if (strcmp(method, "POST") == 0 && path_matches(path, "/api/auth/login")) return 0;
    if (strcmp(method, "POST") == 0 && path_matches(path, "/mes/deviceData")) return 0;

    if (strcmp(method, "GET") == 0 && path_matches(path, "/api/devices")) return 1;
    if (strcmp(method, "GET") == 0 && path_matches(path, "/api/logs")) return 1;
    if (strcmp(method, "GET") == 0 && path_matches(path, "/api/uploadRecords")) return 1;
    if (strcmp(method, "GET") == 0 && path_matches(path, "/api/pendingStatus")) return 1;
    if (strcmp(method, "POST") == 0 && path_matches(path, "/api/setOrder")) return 1;
    if (strcmp(method, "POST") == 0 && path_matches(path, "/api/upload")) return 1;
    if (strcmp(method, "POST") == 0 && path_matches(path, "/api/retryUpload")) return 1;
    if (strcmp(method, "POST") == 0 && path_matches(path, "/api/uploadRecords/clear")) return 1;
    if (strcmp(method, "POST") == 0 && path_matches(path, "/api/logs/clear")) return 1;
    if (strcmp(method, "POST") == 0 && path_matches(path, "/api/auth/changePassword")) return 1;
    return 0;
}

static int extract_bearer_token(const char *authorization, char *token, size_t token_len)
{
    if (!token || token_len == 0) return -1;
    token[0] = '\0';
    if (!authorization || !authorization[0]) return -1;
    if (!ascii_iequal_prefix(authorization, "Bearer ")) return -1;
    const char *value = authorization + 7;
    while (*value == ' ') value++;
    if (*value == '\0') return -1;
    snprintf(token, token_len, "%s", value);
    return 0;
}

static void send_api_error_response(int clientfd, int http_code, const char *status,
                                    int api_code, const char *message)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "code", api_code);
    cJSON_AddStringToObject(root, "message", message ? message : "error");
    cJSON_AddNullToObject(root, "data");
    char *body = cJSON_PrintUnformatted(root);
    send_http_response(clientfd, http_code, status, body ? body : "{\"code\":500,\"message\":\"error\",\"data\":null}");
    if (body) free(body);
    cJSON_Delete(root);
}

static int json_array_has_device_id(cJSON *array, const char *deviceId)
{
    if (!array || !deviceId || deviceId[0] == '\0') return 0;
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, array) {
        cJSON *id = cJSON_GetObjectItem(item, "deviceId");
        if (id && cJSON_IsString(id) && id->valuestring && strcmp(id->valuestring, deviceId) == 0) {
            return 1;
        }
    }
    return 0;
}

static const char *strip_utf8_bom(const char *text)
{
    if (!text) return NULL;
    const unsigned char *bytes = (const unsigned char *)text;
    if (bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) {
        return text + 3;
    }
    return text;
}

static const char *find_json_start(const char *text)
{
    if (!text) return NULL;
    while (*text) {
        if (*text == '{' || *text == '[') {
            return text;
        }
        text++;
    }
    return NULL;
}

static char *remove_control_chars(const char *src)
{
    if (!src) return NULL;
    size_t len = strlen(src);
    char *dst = (char *)malloc(len + 1);
    if (!dst) return NULL;
    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        if (src[i] != '\r' && src[i] != '\n') {
            dst[j++] = src[i];
        }
    }
    dst[j] = '\0';
    return dst;
}

static void build_cjson_error_message(const char *json, char *buffer, size_t buffer_len)
{
    const char *err = cJSON_GetErrorPtr();
    if (!err || err < json) {
        snprintf(buffer, buffer_len, "invalid json");
        return;
    }
    ptrdiff_t offset = err - json;
    if (offset < 0) offset = 0;
    snprintf(buffer, buffer_len, "invalid json at offset %td", offset);
}
// 去除 JSON 字符串中的 \r, \n, \t，并将其替换为空格
static char *normalize_json(const char *src) {
    if (!src) return NULL;
    size_t len = strlen(src);
    char *dst = (char*)malloc(len + 1);
    if (!dst) return NULL;
    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = src[i];
        if (c == '\r' || c == '\n' || c == '\t') {
            dst[j++] = ' ';
        } else {
            dst[j++] = c;
        }
    }
    dst[j] = '\0';
    return dst;
}
static int parse_query_param(const char *path, const char *key, char *value, size_t value_len)
{
    const char *query = strchr(path, '?');
    if (!query) return -1;
    query++;
    const char *p = query;
    while (*p) {
        const char *eq = strchr(p, '=');
        if (!eq) break;
        const char *amp = strchr(p, '&');
        size_t key_len = (size_t)(eq - p);
        if (key_len == strlen(key) && strncmp(p, key, key_len) == 0) {
            const char *val_start = eq + 1;
            size_t val_len = amp ? (size_t)(amp - val_start) : strlen(val_start);
            if (val_len >= value_len) return -1;
            size_t out = 0;
            for (size_t i = 0; i < val_len && out + 1 < value_len; i++) {
                if (val_start[i] == '%' && i + 2 < val_len) {
                    char hex[3] = {val_start[i + 1], val_start[i + 2], '\0'};
                    char *endptr = NULL;
                    long decoded = strtol(hex, &endptr, 16);
                    if (endptr && *endptr == '\0') {
                        value[out++] = (char)decoded;
                        i += 2;
                        continue;
                    }
                }
                value[out++] = (val_start[i] == '+') ? ' ' : val_start[i];
            }
            value[out] = '\0';
            return 0;
        }
        if (!amp) break;
        p = amp + 1;
    }
    return -1;
}

static int parse_device_id(cJSON *item, int *out_deviceCode, char *out_deviceId, size_t out_len)
{
    if (!item || !out_deviceCode) return -1;
    if (cJSON_IsNumber(item)) {
        *out_deviceCode = item->valueint;
        if (out_deviceId && out_len > 0) {
            snprintf(out_deviceId, out_len, "%d", *out_deviceCode);
        }
        return 0;
    }
    if (cJSON_IsString(item) && item->valuestring) {
        const char *id = item->valuestring;
        if (out_deviceId && out_len > 0) {
            strncpy(out_deviceId, id, out_len - 1);
            out_deviceId[out_len - 1] = '\0';
        }
        long code = -1;
        char *endptr = NULL;
        code = strtol(id, &endptr, 10);
        if (endptr && *endptr == '\0' && code >= 0 && code < MAX_DEVICES) {
            *out_deviceCode = (int)code;
            return 0;
        }
        int mappedCode = devices_get_code_by_id(id);
        if (mappedCode >= 0) {
            *out_deviceCode = mappedCode;
            return 0;
        }
        mappedCode = devices_get_code_by_type_alias(id);
        if (mappedCode >= 0) {
            *out_deviceCode = mappedCode;
            return 0;
        }
    }
    return -1;
}

static int devices_get_code_by_type_alias(const char *deviceType)
{
    if (!deviceType || deviceType[0] == '\0') return -1;
    devices_sync_all_from_metadata();
    for (int i = 0; i < MAX_DEVICES; i++) {
        if (!devices_is_known(i)) continue;
        Device snapshot;
        devices_get_snapshot(i, &snapshot);
        if (snapshot.device_type[0] && strcmp(snapshot.device_type, deviceType) == 0) {
            return i;
        }
    }
    return -1;
}

static cJSON *build_latest_measure_data(const Device *snapshot)
{
    if (!snapshot) return NULL;
    if (!snapshot->has_measure_data || !snapshot->measure_data_json[0]) return NULL;
    cJSON *measure = cJSON_Parse(snapshot->measure_data_json);
    if (!measure || !cJSON_IsObject(measure)) {
        if (measure) cJSON_Delete(measure);
        return NULL;
    }
    return measure;
}

static void add_measure_fields_to_item(cJSON *item, const char *deviceId)
{
    if (!item) return;
    cJSON *fields = NULL;
    char *fields_json = (deviceId && deviceId[0]) ? db_get_measure_fields_json(deviceId) : NULL;
    if (fields_json) {
        fields = cJSON_Parse(fields_json);
        free(fields_json);
    }
    if (!fields || !cJSON_IsArray(fields)) {
        if (fields) cJSON_Delete(fields);
        fields = cJSON_CreateArray();
    }
    cJSON_AddItemToObject(item, "measureFields", fields);
}

static cJSON *parse_json_request_body(int clientfd, const char *body, const char *log_prefix)
{
    if (!body) {
        send_api_error_response(clientfd, 400, "Bad Request", 400, "missing body");
        return NULL;
    }

    const char *clean_body = strip_utf8_bom(body);
    if (!clean_body) clean_body = body;
    clean_body = find_json_start(clean_body);
    if (!clean_body || *clean_body == '\0') {
        send_api_error_response(clientfd, 400, "Bad Request", 400, "empty body or no JSON object found");
        return NULL;
    }

    char *normalized = normalize_json(clean_body);
    if (!normalized) {
        send_api_error_response(clientfd, 500, "Internal Server Error", 500, "memory error");
        return NULL;
    }

    cJSON *root = cJSON_Parse(normalized);
    if (!root) {
        char err[128] = {0};
        build_cjson_error_message(normalized, err, sizeof(err));
        if (log_prefix && log_prefix[0]) {
            log_message("%s: %s", log_prefix, err);
        }
        free(normalized);
        send_api_error_response(clientfd, 400, "Bad Request", 400, err);
        return NULL;
    }

    free(normalized);
    return root;
}

static int verify_admin_password(const char *password, char *stored_hash, size_t stored_hash_len,
                                 char *stored_salt, size_t stored_salt_len)
{
    if (!password || password[0] == '\0' || !stored_hash || !stored_salt) return -1;

    char username[32] = {0};
    if (db_auth_get_admin_credentials(username, sizeof(username),
                                      stored_hash, stored_hash_len,
                                      stored_salt, stored_salt_len) != 0) {
        return -2;
    }
    if (strcmp(username, ADMIN_USERNAME) != 0) {
        return -2;
    }

    char computed_hash[65] = {0};
    if (auth_hash_password_sha256(stored_salt, password, computed_hash, sizeof(computed_hash)) != 0) {
        return -2;
    }
    return strcmp(computed_hash, stored_hash) == 0 ? 1 : 0;
}

static void handle_health(int clientfd)
{
    cJSON *data = cJSON_CreateObject();
    cJSON_AddStringToObject(data, "status", "ok");
    cJSON_AddStringToObject(data, "service", "backend-api");
    char *json = cJSON_PrintUnformatted(data);
    send_api_data_response(clientfd, json ? json : "{\"status\":\"ok\",\"service\":\"backend-api\"}");
    if (json) free(json);
    cJSON_Delete(data);
}

static void handle_auth_status(int clientfd, const char *authorization)
{
    int initialized = db_auth_is_initialized();
    if (initialized < 0) {
        send_api_error_response(clientfd, 500, "Internal Server Error", 500, "failed to query auth status");
        return;
    }

    int authenticated = 0;
    char token[256] = {0};
    if (extract_bearer_token(authorization, token, sizeof(token)) == 0) {
        int valid = db_auth_validate_token(token);
        if (valid < 0) {
            send_api_error_response(clientfd, 500, "Internal Server Error", 500, "failed to validate token");
            return;
        }
        authenticated = (valid == 1) ? 1 : 0;
    }

    cJSON *data = cJSON_CreateObject();
    cJSON_AddBoolToObject(data, "initialized", initialized ? 1 : 0);
    cJSON_AddBoolToObject(data, "authenticated", authenticated ? 1 : 0);
    cJSON_AddStringToObject(data, "username", ADMIN_USERNAME);
    char *json = cJSON_PrintUnformatted(data);
    send_api_data_response(clientfd, json ? json : "{\"initialized\":false,\"authenticated\":false,\"username\":\"admin\"}");
    if (json) free(json);
    cJSON_Delete(data);
}

static void handle_auth_bootstrap(int clientfd, const char *body)
{
    int initialized = db_auth_is_initialized();
    if (initialized < 0) {
        send_api_error_response(clientfd, 500, "Internal Server Error", 500, "failed to query auth status");
        return;
    }
    if (initialized == 1) {
        send_api_error_response(clientfd, 409, "Conflict", 409, "admin is already initialized");
        return;
    }

    cJSON *root = parse_json_request_body(clientfd, body, "backend_api: auth bootstrap json parse error");
    if (!root) return;

    cJSON *username_item = cJSON_GetObjectItem(root, "username");
    if (!username_item || !cJSON_IsString(username_item) || !username_item->valuestring || username_item->valuestring[0] == '\0') {
        cJSON_Delete(root);
        send_api_error_response(clientfd, 400, "Bad Request", 400, "username is required");
        return;
    }
    if (strcmp(username_item->valuestring, ADMIN_USERNAME) != 0) {
        cJSON_Delete(root);
        send_api_error_response(clientfd, 401, "Unauthorized", 401, "invalid username");
        return;
    }

    cJSON *password_item = cJSON_GetObjectItem(root, "password");
    if (!password_item || !cJSON_IsString(password_item) || !password_item->valuestring || password_item->valuestring[0] == '\0') {
        cJSON_Delete(root);
        send_api_error_response(clientfd, 400, "Bad Request", 400, "password is required");
        return;
    }

    char salt[33] = {0};
    char hash[65] = {0};
    if (db_generate_random_hex(16, salt, sizeof(salt)) != 0 ||
        auth_hash_password_sha256(salt, password_item->valuestring, hash, sizeof(hash)) != 0) {
        cJSON_Delete(root);
        send_api_error_response(clientfd, 500, "Internal Server Error", 500, "failed to initialize admin credentials");
        return;
    }

    int rc = db_auth_bootstrap_admin(ADMIN_USERNAME, hash, salt);
    cJSON_Delete(root);
    if (rc == 1) {
        send_api_error_response(clientfd, 409, "Conflict", 409, "admin is already initialized");
        return;
    }
    if (rc != 0) {
        send_api_error_response(clientfd, 500, "Internal Server Error", 500, "failed to persist admin credentials");
        return;
    }

    cJSON *data = cJSON_CreateObject();
    cJSON_AddBoolToObject(data, "initialized", 1);
    cJSON_AddStringToObject(data, "username", ADMIN_USERNAME);
    char *json = cJSON_PrintUnformatted(data);
    send_api_data_response(clientfd, json ? json : "{\"initialized\":true,\"username\":\"admin\"}");
    if (json) free(json);
    cJSON_Delete(data);
}

static void handle_auth_login(int clientfd, const char *body)
{
    int initialized = db_auth_is_initialized();
    if (initialized < 0) {
        send_api_error_response(clientfd, 500, "Internal Server Error", 500, "failed to query auth status");
        return;
    }
    if (initialized == 0) {
        send_api_error_response(clientfd, 409, "Conflict", 409, "admin is not initialized");
        return;
    }

    cJSON *root = parse_json_request_body(clientfd, body, "backend_api: auth login json parse error");
    if (!root) return;

    cJSON *password_item = cJSON_GetObjectItem(root, "password");
    if (!password_item || !cJSON_IsString(password_item) || !password_item->valuestring || password_item->valuestring[0] == '\0') {
        cJSON_Delete(root);
        send_api_error_response(clientfd, 400, "Bad Request", 400, "password is required");
        return;
    }

    char stored_hash[65] = {0};
    char stored_salt[65] = {0};
    int verify_rc = verify_admin_password(password_item->valuestring,
                                          stored_hash, sizeof(stored_hash),
                                          stored_salt, sizeof(stored_salt));
    if (verify_rc == -2) {
        cJSON_Delete(root);
        send_api_error_response(clientfd, 500, "Internal Server Error", 500, "failed to load admin credentials");
        return;
    }
    if (verify_rc == 0) {
        cJSON_Delete(root);
        send_api_error_response(clientfd, 401, "Unauthorized", 401, "invalid password");
        return;
    }

    char token[65] = {0};
    if (db_generate_random_hex(32, token, sizeof(token)) != 0 ||
        db_auth_replace_session(ADMIN_USERNAME, token) != 0) {
        cJSON_Delete(root);
        send_api_error_response(clientfd, 500, "Internal Server Error", 500,
                                "failed to create login session");
        return;
    }
    cJSON_Delete(root);

    cJSON *data = cJSON_CreateObject();
    cJSON_AddStringToObject(data, "username", ADMIN_USERNAME);
    cJSON_AddStringToObject(data, "token", token);
    cJSON_AddStringToObject(data, "tokenType", "Bearer");
    char *json = cJSON_PrintUnformatted(data);
    send_api_data_response(clientfd, json ? json : "{\"username\":\"admin\",\"tokenType\":\"Bearer\"}");
    if (json) free(json);
    cJSON_Delete(data);
}

static void handle_auth_change_password(int clientfd, const char *body)
{
    cJSON *root = parse_json_request_body(clientfd, body, "backend_api: auth changePassword json parse error");
    if (!root) return;

    cJSON *old_password_item = cJSON_GetObjectItem(root, "oldPassword");
    if (!old_password_item || !cJSON_IsString(old_password_item) ||
        !old_password_item->valuestring || old_password_item->valuestring[0] == '\0') {
        cJSON_Delete(root);
        send_api_error_response(clientfd, 400, "Bad Request", 400, "oldPassword is required");
        return;
    }

    cJSON *new_password_item = cJSON_GetObjectItem(root, "newPassword");
    if (!new_password_item || !cJSON_IsString(new_password_item) ||
        !new_password_item->valuestring || new_password_item->valuestring[0] == '\0') {
        cJSON_Delete(root);
        send_api_error_response(clientfd, 400, "Bad Request", 400, "newPassword is required");
        return;
    }
    if ((int)strlen(new_password_item->valuestring) < MIN_ADMIN_PASSWORD_LEN) {
        cJSON_Delete(root);
        send_api_error_response(clientfd, 400, "Bad Request", 400, "newPassword must be at least 6 characters");
        return;
    }

    char stored_hash[65] = {0};
    char stored_salt[65] = {0};
    int verify_rc = verify_admin_password(old_password_item->valuestring,
                                          stored_hash, sizeof(stored_hash),
                                          stored_salt, sizeof(stored_salt));
    if (verify_rc == -2) {
        cJSON_Delete(root);
        send_api_error_response(clientfd, 500, "Internal Server Error", 500, "failed to load admin credentials");
        return;
    }
    if (verify_rc == 0) {
        cJSON_Delete(root);
        send_api_error_response(clientfd, 401, "Unauthorized", 401, "invalid old password");
        return;
    }

    char new_salt[33] = {0};
    char new_hash[65] = {0};
    if (db_generate_random_hex(16, new_salt, sizeof(new_salt)) != 0 ||
        auth_hash_password_sha256(new_salt, new_password_item->valuestring, new_hash, sizeof(new_hash)) != 0) {
        cJSON_Delete(root);
        send_api_error_response(clientfd, 500, "Internal Server Error", 500, "failed to update password");
        return;
    }

    int update_rc = db_auth_update_admin_password(ADMIN_USERNAME, new_hash, new_salt);
    if (update_rc == 1) {
        cJSON_Delete(root);
        send_api_error_response(clientfd, 404, "Not Found", 404, "admin is not initialized");
        return;
    }
    if (update_rc != 0 || db_auth_delete_session() != 0) {
        cJSON_Delete(root);
        send_api_error_response(clientfd, 500, "Internal Server Error", 500, "failed to update password");
        return;
    }
    cJSON_Delete(root);

    cJSON *data = cJSON_CreateObject();
    cJSON_AddBoolToObject(data, "passwordChanged", 1);
    cJSON_AddBoolToObject(data, "loggedOut", 1);
    char *json = cJSON_PrintUnformatted(data);
    send_api_data_response(clientfd, json ? json : "{\"passwordChanged\":true,\"loggedOut\":true}");
    if (json) free(json);
    cJSON_Delete(data);
}

static void handle_auth_logout(int clientfd, const char *authorization)
{
    char token[256] = {0};
    if (extract_bearer_token(authorization, token, sizeof(token)) != 0) {
        send_api_error_response(clientfd, 401, "Unauthorized", 401, "missing or invalid Authorization header");
        return;
    }

    int valid = db_auth_validate_token(token);
    if (valid < 0) {
        send_api_error_response(clientfd, 500, "Internal Server Error", 500, "failed to validate token");
        return;
    }
    if (valid == 0) {
        send_api_error_response(clientfd, 401, "Unauthorized", 401, "invalid token");
        return;
    }

    if (db_auth_delete_session() != 0) {
        send_api_error_response(clientfd, 500, "Internal Server Error", 500, "failed to clear session");
        return;
    }

    cJSON *data = cJSON_CreateObject();
    cJSON_AddBoolToObject(data, "loggedOut", 1);
    char *json = cJSON_PrintUnformatted(data);
    send_api_data_response(clientfd, json ? json : "{\"loggedOut\":true}");
    if (json) free(json);
    cJSON_Delete(data);
}

static void handle_set_order(int clientfd, const char *body)
{
    if (!body) {
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"missing body\"}");
        return;
    }
    const char *cleanBody = strip_utf8_bom(body);
    if (!cleanBody) cleanBody = body;
    cleanBody = find_json_start(cleanBody);
    if (!cleanBody || *cleanBody == '\0') {
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"empty body or no JSON object found\"}");
        return;
    }
    char *normalized = normalize_json(cleanBody);
    if (!normalized) {
        send_http_response(clientfd, 500, "Internal Server Error", "{\"error\":\"memory error\"}");
        return;
    }
    cJSON *root = cJSON_Parse(normalized);
    free(normalized);
    if (!root) {
        char err[128] = {0};
        build_cjson_error_message(normalized ? normalized : cleanBody, err, sizeof(err));
        log_message("backend_api: json parse error: %s", err);
        cJSON *errObj = cJSON_CreateObject();
        cJSON_AddStringToObject(errObj, "error", err);
        char *errBody = cJSON_PrintUnformatted(errObj);
        if (errBody) {
            send_http_response(clientfd, 400, "Bad Request", errBody);
            free(errBody);
        } else {
            send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"invalid json\"}");
        }
        cJSON_Delete(errObj);
        return;
    }
   

    cJSON *code_item = cJSON_GetObjectItem(root, "deviceId");
    cJSON *inspection_item = cJSON_GetObjectItem(root, "inspectionNo");
    cJSON *sn_item = cJSON_GetObjectItem(root, "snCode");
    int deviceCode;
    char deviceId[64] = {0};
    if (parse_device_id(code_item, &deviceCode, deviceId, sizeof(deviceId)) != 0) {
        cJSON_Delete(root);
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"deviceId is required and must be valid\"}");
        return;
    }
    if (deviceCode < 0 || deviceCode >= MAX_DEVICES || !devices_is_known(deviceCode)) {
        cJSON_Delete(root);
        send_http_response(clientfd, 404, "Not Found", "{\"error\":\"Device not found\"}");
        return;
    }

    const char *inspectionNo = NULL;
    const char *snCode = NULL;
    if (inspection_item && cJSON_IsString(inspection_item) && inspection_item->valuestring[0] != '\0') {
        inspectionNo = inspection_item->valuestring;
    }
    if (sn_item && cJSON_IsString(sn_item) && sn_item->valuestring[0] != '\0') {
        snCode = sn_item->valuestring;
    }
    if (!inspectionNo && !snCode) {
        cJSON_Delete(root);
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"inspectionNo or snCode must be provided\"}");
        return;
    }

    // Frontend is only allowed to override business fields here.
    devices_set_order(deviceCode, inspectionNo, snCode);
    db_update_device_metadata(deviceCode, inspectionNo ? inspectionNo : "", snCode ? snCode : "");

    cJSON_Delete(root);
    send_http_response(clientfd, 200, "OK", "{\"status\":\"ok\"}");
}

static void handle_upload(int clientfd, const char *body)
{
    if (!body) {
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"missing body\"}");
        return;
    }
    const char *cleanBody = strip_utf8_bom(body);
    if (!cleanBody) cleanBody = body;
    char *no_newlines = remove_control_chars(cleanBody);
    if (!no_newlines) {
        send_http_response(clientfd, 500, "Internal Server Error", "{\"error\":\"memory error\"}");
        return;
    }
    const char *json_start = find_json_start(no_newlines);
    if (!json_start || *json_start == '\0') {
        free(no_newlines);
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"empty body or no JSON object found\"}");
        return;
    }
    cJSON *root = cJSON_Parse(json_start);
    if (!root) {
        char err[128] = {0};
        build_cjson_error_message(json_start, err, sizeof(err));
        log_message("backend_api: json parse error: %s", err);
        cJSON *errObj = cJSON_CreateObject();
        cJSON_AddStringToObject(errObj, "error", err);
        char *errBody = cJSON_PrintUnformatted(errObj);
        if (errBody) {
            send_http_response(clientfd, 400, "Bad Request", errBody);
            free(errBody);
        } else {
            send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"invalid json\"}");
        }
        cJSON_Delete(errObj);
        free(no_newlines);
        return;
    }
    free(no_newlines);

    cJSON *code_item = cJSON_GetObjectItem(root, "deviceId");
    cJSON *request_measure = cJSON_GetObjectItem(root, "measureData");
    int deviceCode;
    char deviceId[64] = {0};
    if (parse_device_id(code_item, &deviceCode, deviceId, sizeof(deviceId)) != 0) {
        cJSON_Delete(root);
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"deviceId is required and must be valid\"}");
        return;
    }
    if (request_measure) {
        cJSON_Delete(root);
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"measureData must come from latest parsed device data, do not pass it in /api/upload\"}");
        return;
    }
    if (deviceCode < 0 || deviceCode >= MAX_DEVICES || !devices_is_known(deviceCode)) {
        cJSON_Delete(root);
        send_http_response(clientfd, 404, "Not Found", "{\"error\":\"Device not found\"}");
        return;
    }

    // Reload saved business fields after restart before checking upload preconditions.
    devices_sync_from_metadata(deviceCode);
    if (!devices_has_order(deviceCode)) {
        cJSON_Delete(root);
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"inspectionNo and snCode must be set before upload\"}");
        return;
    }

    Device snapshot;
    devices_get_snapshot(deviceCode, &snapshot);
    char inspectionNo[64] = {0};
    char snCode[64] = {0};
    devices_get_order(deviceCode, inspectionNo, sizeof(inspectionNo), snCode, sizeof(snCode));
    if (!snapshot.device_id[0]) {
        cJSON_Delete(root);
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"MES deviceId is not configured for this device\"}");
        return;
    }
    if (!snapshot.has_measure_data || !snapshot.measure_data_json[0]) {
        cJSON_Delete(root);
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"latest measureData is not available\"}");
        return;
    }

    if (!http_uploader_is_ready()) {
        send_http_response(clientfd, 503, "Service Unavailable", "{\"error\":\"MES uploader not ready\"}");
        cJSON_Delete(root);
        return;
    }

    time_t now = time(NULL);
    long long seq = db_next_upload_seq(snapshot.device_id);
    if (seq <= 0) {
        cJSON_Delete(root);
        send_http_response(clientfd, 500, "Internal Server Error", "{\"error\":\"failed to allocate upload seq\"}");
        return;
    }
    char timestr[64];
    format_local_iso8601(timestr, sizeof(timestr), now);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "deviceId", snapshot.device_id);
    cJSON_AddNumberToObject(out, "seq", seq);
    cJSON_AddStringToObject(out, "inspectionNo", inspectionNo);
    cJSON_AddStringToObject(out, "snCode", snCode);
    cJSON_AddStringToObject(out, "timestamp", timestr);
    cJSON *measure = build_latest_measure_data(&snapshot);
    if (!measure) {
        cJSON_Delete(out);
        cJSON_Delete(root);
        send_http_response(clientfd, 500, "Internal Server Error", "{\"error\":\"failed to build latest measureData\"}");
        return;
    }
    cJSON_AddItemToObject(out, "measureData", measure);
    char *json_payload = cJSON_PrintUnformatted(out);

    int enqueue_result = -1;
    if (json_payload) {
        enqueue_result = upload_queue_enqueue_with_source(deviceCode, inspectionNo, snCode, json_payload, "manual");
    }

    if (json_payload) free(json_payload);
    cJSON_Delete(out);
    cJSON_Delete(root);

    if (enqueue_result == 0) {
        char resp[128];
        snprintf(resp, sizeof(resp), "{\"status\":\"ok\",\"seq\":%lld}", seq);
        send_http_response(clientfd, 200, "OK", resp);
    } else {
        send_http_response(clientfd, 500, "Internal Server Error", "{\"error\":\"MES upload enqueue failed\"}");
    }
}

static void handle_retry_upload(int clientfd, const char *body)
{
    if (!body) {
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"missing body\"}");
        return;
    }

    const char *cleanBody = strip_utf8_bom(body);
    if (!cleanBody) cleanBody = body;
    char *no_newlines = remove_control_chars(cleanBody);
    if (!no_newlines) {
        send_http_response(clientfd, 500, "Internal Server Error", "{\"error\":\"memory error\"}");
        return;
    }
    const char *json_start = find_json_start(no_newlines);
    if (!json_start || *json_start == '\0') {
        free(no_newlines);
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"empty body or no JSON object found\"}");
        return;
    }

    cJSON *root = cJSON_Parse(json_start);
    free(no_newlines);
    if (!root) {
        char err[128] = {0};
        build_cjson_error_message(json_start, err, sizeof(err));
        log_message("backend_api: retryUpload json parse error: %s", err);
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"invalid json\"}");
        return;
    }

    cJSON *seq_item = cJSON_GetObjectItem(root, "seq");
    cJSON *device_item = cJSON_GetObjectItem(root, "deviceId");
    if (!device_item) {
        cJSON_Delete(root);
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"deviceId is required\"}");
        return;
    }
    if (!seq_item || !cJSON_IsNumber(seq_item)) {
        cJSON_Delete(root);
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"seq is required and must be a number\"}");
        return;
    }

    long long seq = (long long)seq_item->valuedouble;
    int requestedDeviceCode = -1;
    char requestedDeviceId[64] = {0};
    if (parse_device_id(device_item, &requestedDeviceCode, requestedDeviceId, sizeof(requestedDeviceId)) != 0) {
        cJSON_Delete(root);
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"deviceId is required and must be valid\"}");
        return;
    }

    char inspectionNo[64] = {0};
    char snCode[64] = {0};
    char payload[8192] = {0};
    int deviceCode = -1;
    long long recordId = 0;
    if (db_get_upload_record_by_device_seq(requestedDeviceId, seq, &deviceCode,
                                           inspectionNo, sizeof(inspectionNo), snCode, sizeof(snCode),
                                           payload, sizeof(payload), &recordId) != 0) {
        cJSON_Delete(root);
        send_http_response(clientfd, 404, "Not Found", "{\"error\":\"upload record not found for deviceId+seq\"}");
        return;
    }

    if (requestedDeviceCode != deviceCode) {
        cJSON_Delete(root);
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"deviceId does not match seq record\"}");
        return;
    }

    if (!http_uploader_is_ready()) {
        cJSON_Delete(root);
        send_http_response(clientfd, 503, "Service Unavailable", "{\"error\":\"MES uploader not ready\"}");
        return;
    }

    int enqueue_result = upload_queue_requeue_existing(recordId, deviceCode, inspectionNo, snCode, payload);
    cJSON_Delete(root);

    if (enqueue_result == 0) {
        char resp[160];
        snprintf(resp, sizeof(resp), "{\"status\":\"ok\",\"seq\":%lld,\"requeued\":true}", seq);
        send_http_response(clientfd, 200, "OK", resp);
    } else if (enqueue_result == 1) {
        char resp[160];
        snprintf(resp, sizeof(resp), "{\"status\":\"ok\",\"seq\":%lld,\"requeued\":false,\"message\":\"already pending\"}", seq);
        send_http_response(clientfd, 200, "OK", resp);
    } else {
        send_http_response(clientfd, 500, "Internal Server Error", "{\"error\":\"retry upload enqueue failed\"}");
    }
}

static void handle_mes_device_data(int clientfd, const char *body)
{
    if (!body) {
        send_api_error_response(clientfd, 400, "Bad Request", 400, "missing body");
        return;
    }

    const char *cleanBody = strip_utf8_bom(body);
    if (!cleanBody) cleanBody = body;
    char *no_newlines = remove_control_chars(cleanBody);
    if (!no_newlines) {
        send_api_error_response(clientfd, 500, "Internal Server Error", 500, "memory error");
        return;
    }

    const char *json_start = find_json_start(no_newlines);
    if (!json_start || *json_start == '\0') {
        free(no_newlines);
        send_api_error_response(clientfd, 400, "Bad Request", 400, "empty body or no JSON object found");
        return;
    }

    cJSON *root = cJSON_Parse(json_start);
    if (!root) {
        char err[128] = {0};
        build_cjson_error_message(json_start, err, sizeof(err));
        log_message("backend_api: /mes/deviceData json parse error: %s", err);
        free(no_newlines);
        send_api_error_response(clientfd, 400, "Bad Request", 400, err);
        return;
    }
    free(no_newlines);

    cJSON *device_id = cJSON_GetObjectItem(root, "deviceId");
    cJSON *seq_item = cJSON_GetObjectItem(root, "seq");
    cJSON *inspection_no = cJSON_GetObjectItem(root, "inspectionNo");
    cJSON *sn_code = cJSON_GetObjectItem(root, "snCode");
    cJSON *timestamp = cJSON_GetObjectItem(root, "timestamp");
    cJSON *measure_data = cJSON_GetObjectItem(root, "measureData");

    if (!cJSON_IsString(device_id) || !device_id->valuestring || device_id->valuestring[0] == '\0' ||
        !cJSON_IsNumber(seq_item) ||
        !cJSON_IsString(inspection_no) || !inspection_no->valuestring || inspection_no->valuestring[0] == '\0' ||
        !cJSON_IsString(sn_code) || !sn_code->valuestring || sn_code->valuestring[0] == '\0' ||
        !cJSON_IsString(timestamp) || !timestamp->valuestring || timestamp->valuestring[0] == '\0' ||
        !cJSON_IsObject(measure_data)) {
        cJSON_Delete(root);
        send_api_error_response(clientfd, 400, "Bad Request", 400, "invalid MES deviceData payload");
        return;
    }

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddNumberToObject(resp, "code", 0);
    cJSON_AddStringToObject(resp, "message", "ok");
    cJSON *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(data, "seq", seq_item->valuedouble);
    cJSON_AddBoolToObject(data, "duplicate", 0);
    cJSON_AddBoolToObject(data, "missingDetected", 0);
    cJSON_AddItemToObject(data, "missingSeqList", cJSON_CreateArray());
    cJSON_AddItemToObject(resp, "data", data);

    char *json = cJSON_PrintUnformatted(resp);
    send_http_response(clientfd, 200, "OK",
                       json ? json : "{\"code\":0,\"message\":\"ok\",\"data\":{\"duplicate\":false,\"missingDetected\":false,\"missingSeqList\":[]}}");
    if (json) free(json);
    cJSON_Delete(resp);
    cJSON_Delete(root);
}

static int read_http_request(int clientfd, char *method, size_t method_len, char *path, size_t path_len,
                             char *authorization, size_t authorization_len, char **body)
{
    char buffer[API_RECV_BUFFER];
    int received = recv(clientfd, buffer, sizeof(buffer) - 1, 0);
    if (received <= 0) return -1;
    buffer[received] = '\0';

    char *header_end = strstr(buffer, "\r\n\r\n");
    if (!header_end) return -1;
    int header_len = (int)(header_end - buffer + 4);

    if (sscanf(buffer, "%15s %255s", method, path) != 2) {
        return -1;
    }

    int content_length = 0;
    if (authorization && authorization_len > 0) authorization[0] = '\0';
    char *line = buffer;
    while (line && *line) {
        char *next = strstr(line, "\r\n");
        if (!next) break;
        *next = '\0';
        if (strncmp(line, "Content-Length:", 15) == 0 || strncmp(line, "content-length:", 15) == 0) {
            content_length = atoi(line + 15);
        } else if ((strncmp(line, "Authorization:", 14) == 0 || strncmp(line, "authorization:", 14) == 0) &&
                   authorization && authorization_len > 0) {
            const char *value = line + 14;
            while (*value == ' ' || *value == '\t') value++;
            snprintf(authorization, authorization_len, "%s", value);
        }
        line = next + 2;
    }

    if (content_length > 0) {
        int body_bytes = received - header_len;
        *body = (char *)malloc(content_length + 1);
        if (!*body) return -1;
        if (body_bytes > 0) {
            memcpy(*body, buffer + header_len, body_bytes);
        }
        int left = content_length - body_bytes;
        char *write_ptr = *body + body_bytes;
        while (left > 0) {
            int chunk = recv(clientfd, write_ptr, left, 0);
            if (chunk <= 0) break;
            write_ptr += chunk;
            left -= chunk;
        }
        (*body)[content_length] = '\0';
        if (left != 0) {
            free(*body);
            *body = NULL;
            return -1;
        }
    } else {
        *body = NULL;
    }
    return 0;
}

static void handle_get_devices(int clientfd)
{
    devices_sync_all_from_metadata();
    cJSON *array = cJSON_CreateArray();
    for (int i = 0; i < MAX_DEVICES; i++) {
        if (!devices_is_known(i)) continue;
        Device snapshot;
        devices_get_snapshot(i, &snapshot);
        char inspectionNo[64] = {0};
        char snCode[64] = {0};
        char deviceId[64] = {0};
        devices_get_order(i, inspectionNo, sizeof(inspectionNo), snCode, sizeof(snCode));
        devices_get_id(i, deviceId, sizeof(deviceId));
        int pendingCount = upload_queue_pending_count_for_device(i);

        cJSON *latest = build_latest_measure_data(&snapshot);
        if (!latest) {
            latest = cJSON_CreateObject();
        }

        cJSON *item = cJSON_CreateObject();
        cJSON_AddNumberToObject(item, "deviceCode", i);
        cJSON_AddStringToObject(item, "deviceId", deviceId[0] ? deviceId : "");
        cJSON_AddStringToObject(item, "deviceType", snapshot.device_type);
        cJSON_AddStringToObject(item, "protocolName", snapshot.protocol_name);
        cJSON_AddStringToObject(item, "remoteAddr", snapshot.remote_addr);
        cJSON_AddItemToObject(item, "latestData", latest);
        cJSON_AddStringToObject(item, "latestSummary", snapshot.latest_summary);
        cJSON_AddBoolToObject(item, "hasMeasureData", snapshot.has_measure_data ? 1 : 0);
        cJSON_AddStringToObject(item, "measureDataSource", snapshot.measure_data_source);
        cJSON_AddStringToObject(item, "measureDataTime", snapshot.measure_data_time);
        cJSON_AddStringToObject(item, "inspectionNo", inspectionNo);
        cJSON_AddStringToObject(item, "snCode", snCode);
        cJSON_AddStringToObject(item, "lastSampleTime", snapshot.last_sample_time);
        cJSON_AddStringToObject(item, "lastReceiveTime", snapshot.last_receive_time);
        cJSON_AddNumberToObject(item, "pendingUploadCount", pendingCount);
        cJSON_AddStringToObject(item, "lastError", snapshot.last_error);
        cJSON_AddBoolToObject(item, "isOnline", snapshot.is_online ? 1 : 0);
        cJSON_AddStringToObject(item, "source", "runtime");
        add_measure_fields_to_item(item, deviceId[0] ? deviceId : "");
        cJSON_AddItemToArray(array, item);
    }

    char *history_json = db_get_historical_devices_json(1000);
    cJSON *history = history_json ? cJSON_Parse(history_json) : NULL;
    if (history && cJSON_IsArray(history)) {
        cJSON *item = NULL;
        cJSON_ArrayForEach(item, history) {
            cJSON *id = cJSON_GetObjectItem(item, "deviceId");
            const char *deviceId = (id && cJSON_IsString(id)) ? id->valuestring : "";
            if (!json_array_has_device_id(array, deviceId)) {
                cJSON *copy = cJSON_Duplicate(item, 1);
                if (copy) {
                    add_measure_fields_to_item(copy, deviceId);
                    cJSON_AddItemToArray(array, copy);
                }
            }
        }
    }
    if (history) cJSON_Delete(history);
    if (history_json) free(history_json);

    char *body = cJSON_PrintUnformatted(array);
    send_api_data_response(clientfd, body ? body : "[]");
    if (body) free(body);
    cJSON_Delete(array);
}

static void handle_pending_status(int clientfd, const char *path)
{
    char deviceIdValue[64] = {0};
    if (parse_query_param(path, "deviceId", deviceIdValue, sizeof(deviceIdValue)) != 0) {
        send_api_error_response(clientfd, 400, "Bad Request", 400, "deviceId query parameter is required");
        return;
    }
    cJSON *temp = cJSON_CreateString(deviceIdValue);
    int deviceCode;
    char deviceId[64] = {0};
    if (parse_device_id(temp, &deviceCode, deviceId, sizeof(deviceId)) != 0) {
        cJSON_Delete(temp);
        send_api_error_response(clientfd, 400, "Bad Request", 400, "deviceId must be valid");
        return;
    }
    cJSON_Delete(temp);
    if (deviceCode < 0 || deviceCode >= MAX_DEVICES || !devices_is_known(deviceCode)) {
        send_api_error_response(clientfd, 404, "Not Found", 404, "Device not found");
        return;
    }
    int pending = upload_queue_pending_count_for_device(deviceCode);
    cJSON *data = cJSON_CreateObject();
    cJSON_AddStringToObject(data, "deviceId", deviceId);
    cJSON_AddNumberToObject(data, "deviceCode", deviceCode);
    cJSON_AddNumberToObject(data, "pendingCount", pending);
    char *json = cJSON_PrintUnformatted(data);
    send_api_data_response(clientfd, json ? json : "{}");
    if (json) free(json);
    cJSON_Delete(data);
}

static void handle_get_logs(int clientfd, const char *path)
{
    int deviceCode = -1;
    int limit = 100;
    char value[32] = {0};
    if (parse_query_param(path, "limit", value, sizeof(value)) == 0) {
        int parsed = atoi(value);
        if (parsed > 0 && parsed <= 1000) limit = parsed;
    }
    if (parse_optional_device_code(path, &deviceCode) != 0) {
        send_api_error_response(clientfd, 400, "Bad Request", 400, "deviceId must be valid");
        return;
    }
    char *json = db_get_recent_device_events_json(limit, deviceCode);
    send_api_data_response(clientfd, json ? json : "[]");
    if (json) free(json);
}

static void handle_get_upload_records(int clientfd, const char *path)
{
    int deviceCode = -1;
    int limit = 100;
    char value[32] = {0};
    if (parse_query_param(path, "limit", value, sizeof(value)) == 0) {
        int parsed = atoi(value);
        if (parsed > 0 && parsed <= 1000) limit = parsed;
    }
    char deviceIdValue[64] = {0};
    char *json = NULL;
    if (parse_query_param(path, "deviceId", deviceIdValue, sizeof(deviceIdValue)) == 0 &&
        deviceIdValue[0] != '\0') {
        cJSON *temp = cJSON_CreateString(deviceIdValue);
        char parsedDeviceId[64] = {0};
        if (parse_device_id(temp, &deviceCode, parsedDeviceId, sizeof(parsedDeviceId)) == 0) {
            json = db_get_upload_records_json(limit, deviceCode);
        } else {
            json = db_get_upload_records_json_by_device_id(limit, deviceIdValue);
        }
        cJSON_Delete(temp);
    } else {
        json = db_get_upload_records_json(limit, deviceCode);
    }
    send_api_data_response(clientfd, json ? json : "[]");
    if (json) free(json);
}

static int read_optional_device_id_from_body(int clientfd, const char *body,
                                             char *deviceId, size_t deviceIdLen)
{
    if (!deviceId || deviceIdLen == 0) return -1;
    deviceId[0] = '\0';
    cJSON *root = parse_json_request_body(clientfd, body, "backend_api: clear json parse error");
    if (!root) return -1;
    cJSON *device_item = cJSON_GetObjectItem(root, "deviceId");
    if (device_item) {
        if (!cJSON_IsString(device_item) || !device_item->valuestring) {
            cJSON_Delete(root);
            send_api_error_response(clientfd, 400, "Bad Request", 400, "deviceId must be a string");
            return -1;
        }
        snprintf(deviceId, deviceIdLen, "%s", device_item->valuestring);
    }
    cJSON_Delete(root);
    return 0;
}

static void send_deleted_count_response(int clientfd, int deleted)
{
    cJSON *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(data, "deleted", deleted);
    char *json = cJSON_PrintUnformatted(data);
    send_api_data_response(clientfd, json ? json : "{\"deleted\":0}");
    if (json) free(json);
    cJSON_Delete(data);
}

static void handle_clear_upload_records(int clientfd, const char *body)
{
    char deviceId[64] = {0};
    if (read_optional_device_id_from_body(clientfd, body, deviceId, sizeof(deviceId)) != 0) {
        return;
    }
    int deleted = 0;
    if (db_clear_upload_records(deviceId, &deleted) != 0) {
        send_api_error_response(clientfd, 500, "Internal Server Error", 500, "failed to clear upload records");
        return;
    }
    send_deleted_count_response(clientfd, deleted);
}

static void handle_clear_logs(int clientfd, const char *body)
{
    char deviceId[64] = {0};
    if (read_optional_device_id_from_body(clientfd, body, deviceId, sizeof(deviceId)) != 0) {
        return;
    }

    int deviceCode = -1;
    if (deviceId[0]) {
        DeviceMetadataRecord metadata;
        if (db_get_device_metadata_by_device_id(deviceId, &metadata) != 0) {
            send_api_error_response(clientfd, 400, "Bad Request", 400, "deviceId must be valid");
            return;
        }
        deviceCode = metadata.deviceCode;
    }

    int deleted = 0;
    if (db_clear_device_events(deviceCode, &deleted) != 0) {
        send_api_error_response(clientfd, 500, "Internal Server Error", 500, "failed to clear logs");
        return;
    }
    send_deleted_count_response(clientfd, deleted);
}

static void handle_client(int clientfd)
{
    char method[16] = {0};
    char path[256] = {0};
    char authorization[512] = {0};
    char *body = NULL;
    if (read_http_request(clientfd, method, sizeof(method), path, sizeof(path),
                          authorization, sizeof(authorization), &body) != 0) {
        send_http_response(clientfd, 400, "Bad Request", "{\"error\":\"invalid request\"}");
        if (body) free(body);
        CLOSE_SOCKET(clientfd);
        return;
    }

    if (request_requires_auth(method, path)) {
        char token[256] = {0};
        if (extract_bearer_token(authorization, token, sizeof(token)) != 0) {
            send_api_error_response(clientfd, 401, "Unauthorized", 401, "missing or invalid Authorization header");
            if (body) free(body);
            CLOSE_SOCKET(clientfd);
            return;
        }
        int valid = db_auth_validate_token(token);
        if (valid < 0) {
            send_api_error_response(clientfd, 500, "Internal Server Error", 500, "failed to validate token");
            if (body) free(body);
            CLOSE_SOCKET(clientfd);
            return;
        }
        if (valid == 0) {
            send_api_error_response(clientfd, 401, "Unauthorized", 401, "invalid token");
            if (body) free(body);
            CLOSE_SOCKET(clientfd);
            return;
        }
    }

    if (strcmp(method, "OPTIONS") == 0) {
        send_http_response(clientfd, 204, "No Content", "");
    } else if (strcmp(method, "GET") == 0 && path_matches(path, "/api/health")) {
        handle_health(clientfd);
    } else if (strcmp(method, "GET") == 0 && path_matches(path, "/api/auth/status")) {
        handle_auth_status(clientfd, authorization);
    } else if (strcmp(method, "POST") == 0 && path_matches(path, "/api/auth/bootstrap")) {
        handle_auth_bootstrap(clientfd, body);
    } else if (strcmp(method, "POST") == 0 && path_matches(path, "/api/auth/login")) {
        handle_auth_login(clientfd, body);
    } else if (strcmp(method, "POST") == 0 && path_matches(path, "/api/auth/changePassword")) {
        handle_auth_change_password(clientfd, body);
    } else if (strcmp(method, "POST") == 0 && path_matches(path, "/api/auth/logout")) {
        handle_auth_logout(clientfd, authorization);
    } else if (strcmp(method, "GET") == 0 && path_matches(path, "/api/devices")) {
        handle_get_devices(clientfd);
    } else if (strcmp(method, "GET") == 0 && path_matches(path, "/api/logs")) {
        handle_get_logs(clientfd, path);
    } else if (strcmp(method, "GET") == 0 && path_matches(path, "/api/uploadRecords")) {
        handle_get_upload_records(clientfd, path);
    } else if (strcmp(method, "POST") == 0 && path_matches(path, "/api/uploadRecords/clear")) {
        handle_clear_upload_records(clientfd, body);
    } else if (strcmp(method, "POST") == 0 && path_matches(path, "/api/logs/clear")) {
        handle_clear_logs(clientfd, body);
    } else if (strcmp(method, "POST") == 0 && path_matches(path, "/api/setOrder")) {
        handle_set_order(clientfd, body);
    } else if (strcmp(method, "POST") == 0 && path_matches(path, "/api/upload")) {
        handle_upload(clientfd, body);
    } else if (strcmp(method, "POST") == 0 && path_matches(path, "/api/retryUpload")) {
        handle_retry_upload(clientfd, body);
    } else if (strcmp(method, "POST") == 0 && path_matches(path, "/mes/deviceData")) {
        handle_mes_device_data(clientfd, body);
    } else if (strcmp(method, "GET") == 0 && path_matches(path, "/api/pendingStatus")) {
        handle_pending_status(clientfd, path);
    } else {
        send_http_response(clientfd, 404, "Not Found", "{\"error\":\"endpoint not found\"}");
    }

    if (body) free(body);
    CLOSE_SOCKET(clientfd);
}

static void *api_server_thread(void *arg)
{
    (void)arg;
    while (api_running) {
        struct sockaddr_in client_addr;
        socklen_t addr_len = sizeof(client_addr);
        int clientfd = accept(api_listen_fd, (struct sockaddr *)&client_addr, &addr_len);
        if (clientfd < 0) {
            continue;
        }
        handle_client(clientfd);
    }
    return NULL;
}

int backend_api_start(int port)
{
    if (api_running) return 0;
#if defined(_WIN32)
    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        log_message("backend_api: WSAStartup failed");
        return -1;
    }
#endif
    api_listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (api_listen_fd < 0) {
        log_message("backend_api: failed to create socket");
#if defined(_WIN32)
        WSACleanup();
#endif
        return -1;
    }
    int opt = 1;
    setsockopt(api_listen_fd, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    addr.sin_port = htons(port);
    if (bind(api_listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        log_message("backend_api: bind failed: %s", strerror(errno));
        CLOSE_SOCKET(api_listen_fd);
        api_listen_fd = -1;
#if defined(_WIN32)
        WSACleanup();
#endif
        return -1;
    }
    if (listen(api_listen_fd, 8) < 0) {
        log_message("backend_api: listen failed: %s", strerror(errno));
        CLOSE_SOCKET(api_listen_fd);
        api_listen_fd = -1;
#if defined(_WIN32)
        WSACleanup();
#endif
        return -1;
    }
    api_port = port;
    api_running = 1;
    if (pthread_create(&api_thread, NULL, api_server_thread, NULL) != 0) {
        log_message("backend_api: failed to create thread");
        CLOSE_SOCKET(api_listen_fd);
        api_listen_fd = -1;
        api_running = 0;
        api_port = 0;
#if defined(_WIN32)
        WSACleanup();
#endif
        return -1;
    }
    api_thread_created = 1;
    return 0;
}

int backend_api_stop(void)
{
    pthread_t thread_to_join;
    int should_join = 0;
    int listen_fd = -1;
    int listen_port = 0;

    if (!api_running) {
        return 0;
    }

    listen_fd = api_listen_fd;
    listen_port = api_port;
    api_running = 0;
    api_listen_fd = -1;
    api_port = 0;
    thread_to_join = api_thread;
    should_join = api_thread_created;
    api_thread_created = 0;

    if (listen_port > 0) {
        int wake_fd = socket(AF_INET, SOCK_STREAM, 0);
        if (wake_fd >= 0) {
            struct sockaddr_in wake_addr;
            memset(&wake_addr, 0, sizeof(wake_addr));
            wake_addr.sin_family = AF_INET;
            wake_addr.sin_addr.s_addr = inet_addr("127.0.0.1");
            wake_addr.sin_port = htons((unsigned short)listen_port);
            connect(wake_fd, (struct sockaddr *)&wake_addr, sizeof(wake_addr));
            CLOSE_SOCKET(wake_fd);
        }
    }

    if (listen_fd >= 0) {
#if defined(_WIN32)
        shutdown(listen_fd, SD_BOTH);
#else
        shutdown(listen_fd, SHUT_RDWR);
#endif
        CLOSE_SOCKET(listen_fd);
    }

    if (should_join) {
        pthread_join(thread_to_join, NULL);
    }

#if defined(_WIN32)
    WSACleanup();
#endif
    return 0;
}
