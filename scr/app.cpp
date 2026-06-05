#include "app.h"
#include "ini.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *strdup_trim(const char *s)
{
    if (!s) return NULL;
    size_t len = strlen(s);
    while (len > 0) {
        char c = s[len - 1];
        if (c == '\r' || c == '\n' || c == ' ' || c == '\t') {
            len--;
        } else {
            break;
        }
    }
    char *r = (char *)malloc(len + 1);
    if (!r) return NULL;
    memcpy(r, s, len);
    r[len] = '\0';
    return r;
}

static int config_handler(void *user, const char *section, const char *name, const char *value)
{
    AppConfig *cfg = (AppConfig *)user;

    if (strcmp(section, "mqtt") == 0) {
        if (strcmp(name, "broker") == 0) {
            free(cfg->mqtt_broker);
            cfg->mqtt_broker = strdup_trim(value);
        } else if (strcmp(name, "port") == 0) {
            cfg->mqtt_port = atoi(value);
        } else if (strcmp(name, "username") == 0) {
            free(cfg->mqtt_username);
            cfg->mqtt_username = strdup_trim(value);
        } else if (strcmp(name, "password") == 0) {
            free(cfg->mqtt_password);
            cfg->mqtt_password = strdup_trim(value);
        }
    } else if (strcmp(section, "log") == 0) {
        if (strcmp(name, "file_path") == 0) {
            free(cfg->log_file_path);
            cfg->log_file_path = strdup_trim(value);
        }
    } else if (strcmp(section, "server") == 0) {
        if (strcmp(name, "listen_port") == 0) {
            cfg->listen_port = atoi(value);
        } else if (strcmp(name, "api_port") == 0) {
            cfg->http_api_port = atoi(value);
        }
    } else if (strcmp(section, "db") == 0) {
        if (strcmp(name, "path") == 0) {
            free(cfg->db_path);
            cfg->db_path = strdup_trim(value);
        } else if (strcmp(name, "device_events_retain_days") == 0) {
            int days = atoi(value);
            cfg->device_events_retain_days = days > 0 ? days : 0;
        } else if (strcmp(name, "upload_records_retain_days") == 0) {
            int days = atoi(value);
            cfg->upload_records_retain_days = days > 0 ? days : 0;
        }
    } else if (strcmp(section, "mes") == 0) {
        if (strcmp(name, "url") == 0) {
            free(cfg->mes_url);
            cfg->mes_url = strdup_trim(value);
        } else if (strcmp(name, "api_key") == 0) {
            free(cfg->mes_api_key);
            cfg->mes_api_key = strdup_trim(value);
        } else if (strcmp(name, "mode") == 0) {
            if (strcmp(value, "http") == 0) {
                cfg->upload_mode = 1;
            } else if (strcmp(value, "mqtt") == 0) {
                cfg->upload_mode = 2;
            } else {
                cfg->upload_mode = 0;
            }
        }
    } else if (strcmp(section, "auth") == 0) {
        if (strcmp(name, "token_ttl_sec") == 0) {
            int ttl = atoi(value);
            cfg->auth_token_ttl_sec = ttl > 0 ? ttl : 28800;
        }
    }

    return 1;
}

AppConfig app_load_config(const char *config_path)
{
    AppConfig cfg = {
        .mqtt_broker = strdup("192.168.31.223"),
        .mqtt_port = 1883,
        .mqtt_username = strdup("abc"),
        .mqtt_password = strdup("123"),
        .log_file_path = strdup("./GatWayLog.txt"),
        .listen_port = 16669,
        .db_path = strdup("./gateway.db"),
        .mes_url = NULL,
        .mes_api_key = NULL,
        .upload_mode = 0,
        .http_api_port = 9000,
        .auth_token_ttl_sec = 28800,
        .device_events_retain_days = 30,
        .upload_records_retain_days = 180
    };

    FILE *fp = fopen(config_path, "r");
    if (!fp) {
        fprintf(stderr, "Warning: Config file %s not found, using default config\n", config_path);
        return cfg;
    }
    fclose(fp);

    int parse_result = ini_parse(config_path, config_handler, &cfg);
    if (parse_result != 0) {
        fprintf(stderr, "Warning: Failed to parse config at line %d, using partial config\n", parse_result);
    }

    return cfg;
}
