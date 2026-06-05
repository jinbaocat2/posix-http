#ifndef POSIX_HTTP_UPLOADER_H
#define POSIX_HTTP_UPLOADER_H

#ifdef __cplusplus
extern "C" {
#endif

enum {
    HTTP_UPLOADER_OK = 0,
    HTTP_UPLOADER_ERR_NOT_READY = -1,
    HTTP_UPLOADER_ERR_TRANSPORT = -2,
    HTTP_UPLOADER_ERR_RESPONSE = -3,
    HTTP_UPLOADER_ERR_INVALID_ARG = -4,
    HTTP_UPLOADER_ERR_CONFIG = -5,
    HTTP_UPLOADER_ERR_NO_MEMORY = -6,
    HTTP_UPLOADER_ERR_TIMEOUT = -7,
    HTTP_UPLOADER_ERR_HTTP_CLIENT = -8,
    HTTP_UPLOADER_ERR_HTTP_SERVER = -9
};

typedef struct {
    int error_code;
    int transport_code;
    int curl_code;
    long http_status;
    long total_time_ms;
    int response_truncated;
    char response_body[1024];
    char error_message[256];
} HttpUploaderResult;

int http_uploader_init(const char *mes_url, const char *api_key);
int http_uploader_send(const char *json_payload);
int http_uploader_send_ex(const char *json_payload, HttpUploaderResult *out);
int http_uploader_is_ready(void);
int http_uploader_set_header(const char *key, const char *value);
void http_uploader_clear_headers(void);
int http_uploader_set_timeouts(long connect_timeout_sec, long request_timeout_sec);
const char *http_uploader_error_string(int error_code);
void http_uploader_cleanup(void);
/* upload modes */
void http_uploader_set_mode(int mode); /* 0=auto,1=http_only,2=mqtt_only */
int http_uploader_get_mode(void);

#ifdef __cplusplus
}
#endif

#endif /* POSIX_HTTP_UPLOADER_H */
