#include "mqtt.h"
#include "log.h"
#include <mosquitto.h>
#include <cjson/cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <stdint.h>

/* Provide gmtime_r compatibility on Windows/MSYS2 (uses gmtime_s internally) */
#if defined(_WIN32) && !defined(gmtime_r)
static inline struct tm *gmtime_r(const time_t *timep, struct tm *result) {
    if (!result) return NULL;
    gmtime_s(result, timep);
    return result;
}
#endif

/* Provide localtime_r compatibility on Windows/MSYS2 (uses localtime_s internally) */
#if defined(_WIN32) && !defined(localtime_r)
static inline struct tm *localtime_r(const time_t *timep, struct tm *result) {
    if (!result) return NULL;
    localtime_s(result, timep);
    return result;
}
#endif

static struct mosquitto *mosq = NULL;
static pthread_mutex_t mqtt_mutex = PTHREAD_MUTEX_INITIALIZER;  // MQTT互斥锁

static void on_connect(struct mosquitto *mosq_local, void *obj, int rc)
{
    (void)mosq_local; (void)obj;
    if (rc == 0) log_message("MQTT connection established successfully");
    else log_message("MQTT failed to connect, rc=%d", rc);
}
static void on_disconnect(struct mosquitto *mosq_local, void *obj, int rc)
{
    (void)mosq_local; (void)obj;
    log_message("MQTT connection lost: rc=%d", rc);
}

int mqtt_start(const char *broker, int port, const char *username, const char *password)
{
    mosquitto_lib_init();
    char clientid[64];
    snprintf(clientid, sizeof(clientid), "gatway_%lld", (long long)time(NULL));
    mosq = mosquitto_new(clientid, true, NULL);
    if (!mosq) {
        log_message("Failed to create mosquitto client");
        return -1;
    }
    if (username && password) mosquitto_username_pw_set(mosq, username, password);
    mosquitto_connect_callback_set(mosq, on_connect);
    mosquitto_disconnect_callback_set(mosq, on_disconnect);
    mosquitto_reconnect_delay_set(mosq, 2, 10, true);
    int rc = mosquitto_connect_async(mosq, broker, port, 30);
    if (rc != MOSQ_ERR_SUCCESS) {
        log_message("Error connecting to MQTT broker: %s", mosquitto_strerror(rc));
    }
    mosquitto_loop_start(mosq);
    return 0;
}

void mqtt_publish_device(int deviceCode, const Device *snapshot, uint8_t statusByte)
{
    char equipmentId[32];
    snprintf(equipmentId, sizeof(equipmentId), "device-%02d", deviceCode);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "c", equipmentId);

    time_t now = time(NULL);
    struct tm local_tm;
    struct tm gmt_tm;
    localtime_r(&now, &local_tm);
    gmtime_r(&now, &gmt_tm);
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
    char timestr[64];
    snprintf(timestr, sizeof(timestr), "%04d-%02d-%02dT%02d:%02d:%02d%c%02d:%02d",
             local_tm.tm_year + 1900, local_tm.tm_mon + 1, local_tm.tm_mday,
             local_tm.tm_hour, local_tm.tm_min, local_tm.tm_sec,
             sign, offset_hours, offset_minutes);
    cJSON_AddStringToObject(root, "t", timestr);

    cJSON *attrs = cJSON_CreateObject();
    // status：Running/Stopped（来自设备快照），统一为约定的两种状态
    const char *status_val = NULL;
    if (snapshot->status && (strcmp(snapshot->status, "Running") == 0)) {
        status_val = "Running";
    } else {
        // 任何非 Running 视为 Stopped
        status_val = "Stopped";
    }
    cJSON_AddStringToObject(attrs, "status", status_val);//"status"

    // result：Pass/Fail/Normal（来自设备快照），而不是根据statusByte重新计算
    const char *result_val = "Normal";
    if (snapshot->result && strlen(snapshot->result) > 0) {
        result_val = snapshot->result;
    } else {
        result_val = "Normal";
    }
    cJSON_AddStringToObject(attrs, "result", result_val);

    // 将新结构挂载到 d
    cJSON_AddItemToObject(root, "d", attrs);

    char *jsonStr = cJSON_PrintUnformatted(root);
    if (!jsonStr) {
        log_message("Failed to create JSON for device %d", deviceCode);
        cJSON_Delete(root);
        return;
    }

    //方案一：一个机器一个topic
    char topic[64];
    snprintf(topic, sizeof(topic), "R/10/device-%02d", deviceCode);
    
    //方案二：所有机器一个topic
    //char topic[64];
    // 固定主题名，无设备编号区分（所有设备都发往这个主题）
    //snprintf(topic, sizeof(topic), "R/10/all-devices-data");  // 统一主题名

    pthread_mutex_lock(&mqtt_mutex);  // 加锁
    if (mosq) {
        int mid;
        int rc = mosquitto_publish(mosq, &mid, topic, (int)strlen(jsonStr), jsonStr, 1, true);
        if (rc != MOSQ_ERR_SUCCESS) {
            log_message("Error publishing to MQTT topic %s: %s", topic, mosquitto_strerror(rc));
        } else {
            log_message("Published to %s: %s", topic, jsonStr);
        }
    } else {
        log_message("MQTT client not initialized, cannot publish");
    }
    pthread_mutex_unlock(&mqtt_mutex); // 解锁

    free(jsonStr);
    cJSON_Delete(root);
}

void mqtt_stop(void)
{
    pthread_mutex_lock(&mqtt_mutex);
    if (mosq) {
        mosquitto_loop_stop(mosq, true);
        mosquitto_destroy(mosq);
        mosq = NULL;
        mosquitto_lib_cleanup();
    }
    pthread_mutex_unlock(&mqtt_mutex);
}
