#ifndef POSIX_APP_H
#define POSIX_APP_H

typedef struct {
    char *mqtt_broker;
    int mqtt_port;
    char *mqtt_username;
    char *mqtt_password;
    char *log_file_path;
    int listen_port;
    char *db_path;
    char *mes_url;
    char *mes_api_key;
    int upload_mode;
    int http_api_port;
    int auth_token_ttl_sec;
    int device_events_retain_days;
    int upload_records_retain_days;
} AppConfig;

AppConfig app_load_config(const char *config_path);

#endif /* POSIX_APP_H */
