#include "upload_queue.h"
#include "http_uploader.h"
#include "db.h"
#include "devices.h"
#include "log.h"
#include <cjson/cJSON.h>
#include <pthread.h>
#include <deque>
#include <string>
#include <vector>
#include <time.h>
#include <stdlib.h>
#include <stdio.h>

#if defined(_WIN32) && !defined(localtime_r)
static inline struct tm *localtime_r(const time_t *timep, struct tm *result) {
    if (!result) return NULL;
    localtime_s(result, timep);
    return result;
}
#endif

struct QueueItem {
    long long queueId;
    long long uploadRecordId;
    int deviceCode;
    std::string inspectionNo;
    std::string snCode;
    std::string payload;
    int retries;
    time_t lastSendEpoch;
};

static std::deque<QueueItem> g_queue;
static pthread_mutex_t g_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;
static pthread_t g_thread;
static int g_running = 0;
static int g_thread_created = 0;

static const int UPLOAD_TIMEOUT = 10;
static const int MAX_RETRIES = 3;

enum UploadDecision {
    UPLOAD_DECISION_SUCCESS,
    UPLOAD_DECISION_RETRY,
    UPLOAD_DECISION_FAILED
};

static void local_now_iso(char *out, size_t out_len)
{
    if (!out || out_len == 0) return;
    time_t now = time(NULL);
    struct tm local_tm;
    struct tm gmt_tm;
#if defined(_WIN32) && !defined(gmtime_r)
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

static void refresh_device_pending_count_locked(int deviceCode)
{
    int count = 0;
    for (const auto &item : g_queue) {
        if (item.deviceCode == deviceCode) count += 1;
    }
    devices_set_pending_upload_count(deviceCode, count);
}

static void load_pending_from_db_locked(void)
{
    std::vector<PendingUploadRecord> records(256);
    int loaded = db_load_pending_uploads(records.data(), (int)records.size());
    if (loaded <= 0) return;
    for (int i = 0; i < loaded; i++) {
        QueueItem item;
        item.queueId = records[i].queue_id;
        item.uploadRecordId = records[i].upload_record_id;
        item.deviceCode = records[i].deviceCode;
        item.inspectionNo = records[i].inspectionNo;
        item.snCode = records[i].snCode;
        item.payload = records[i].payload;
        item.retries = records[i].retryCount;
        item.lastSendEpoch = 0;
        g_queue.push_back(item);
    }
    for (int i = 0; i < MAX_DEVICES; i++) refresh_device_pending_count_locked(i);
}

static UploadDecision classify_upload_result(int uploader_rc, const HttpUploaderResult *result,
                                             char *lastError, size_t lastErrorLen)
{
    if (lastError && lastErrorLen > 0) lastError[0] = '\0';

    if (uploader_rc != HTTP_UPLOADER_OK) {
        const char *message = (result && result->error_message[0]) ?
                              result->error_message : http_uploader_error_string(uploader_rc);
        if (lastError && lastErrorLen > 0) {
            snprintf(lastError, lastErrorLen, "%s", message ? message : "upload failed");
        }
        if (uploader_rc == HTTP_UPLOADER_ERR_TRANSPORT ||
            uploader_rc == HTTP_UPLOADER_ERR_TIMEOUT ||
            uploader_rc == HTTP_UPLOADER_ERR_HTTP_SERVER ||
            uploader_rc == HTTP_UPLOADER_ERR_NOT_READY) {
            return UPLOAD_DECISION_RETRY;
        }
        return UPLOAD_DECISION_FAILED;
    }

    const char *body = result ? result->response_body : "";
    if (!body || body[0] == '\0') {
        return UPLOAD_DECISION_SUCCESS;
    }

    cJSON *root = cJSON_Parse(body);
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        if (lastError && lastErrorLen > 0) {
            snprintf(lastError, lastErrorLen, "invalid MES response body");
        }
        return UPLOAD_DECISION_FAILED;
    }

    cJSON *code = cJSON_GetObjectItem(root, "code");
    cJSON *message = cJSON_GetObjectItem(root, "message");
    int business_code = (code && cJSON_IsNumber(code)) ? code->valueint : 0;
    const char *business_message = (message && cJSON_IsString(message) && message->valuestring) ?
                                   message->valuestring : "";
    if (business_code != 0) {
        if (lastError && lastErrorLen > 0) {
            snprintf(lastError, lastErrorLen, "MES business code %d%s%s",
                     business_code, business_message[0] ? ": " : "", business_message);
        }
        cJSON_Delete(root);
        return UPLOAD_DECISION_FAILED;
    }

    cJSON *data = cJSON_GetObjectItem(root, "data");
    cJSON *missing = data ? cJSON_GetObjectItem(data, "missingDetected") : NULL;
    if (missing && cJSON_IsBool(missing) && cJSON_IsTrue(missing)) {
        if (lastError && lastErrorLen > 0) {
            snprintf(lastError, lastErrorLen, "MES reported missing sequence");
        }
        cJSON_Delete(root);
        return UPLOAD_DECISION_FAILED;
    }

    cJSON_Delete(root);
    return UPLOAD_DECISION_SUCCESS;
}

static void *worker_thread(void *arg)
{
    (void)arg;
    while (1) {
        pthread_mutex_lock(&g_mutex);
        while (g_running && g_queue.empty()) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += 1;
            pthread_cond_timedwait(&g_cond, &g_mutex, &ts);
        }
        if (!g_running) {
            pthread_mutex_unlock(&g_mutex);
            break;
        }

        time_t now = time(NULL);
        for (auto it = g_queue.begin(); it != g_queue.end();) {
            bool try_send = (it->lastSendEpoch == 0) || (difftime(now, it->lastSendEpoch) >= UPLOAD_TIMEOUT);
            if (!try_send) {
                ++it;
                continue;
            }

            HttpUploaderResult result;
            db_update_upload_record(it->uploadRecordId, "sending", it->retries, 0, "", "");
            int res = http_uploader_send_ex(it->payload.c_str(), &result);
            it->lastSendEpoch = now;
            char send_time[64];
            local_now_iso(send_time, sizeof(send_time));
            char last_error[256];
            UploadDecision decision = classify_upload_result(res, &result, last_error, sizeof(last_error));

            if (decision == UPLOAD_DECISION_SUCCESS) {
                db_update_upload_record(it->uploadRecordId, "success", it->retries,
                                        result.http_status, result.response_body, "");
                db_delete_pending_upload(it->queueId);
                log_message("upload_queue: upload success for device %d", it->deviceCode);
                int deviceCode = it->deviceCode;
                it = g_queue.erase(it);
                refresh_device_pending_count_locked(deviceCode);
            } else {
                it->retries += 1;
                db_update_pending_upload(it->queueId, it->retries, send_time);
                log_message("upload_queue: upload failed for device %d retry=%d status=%ld error=%s",
                            it->deviceCode, it->retries, result.http_status,
                            last_error[0] ? last_error : result.error_message);
                if (decision == UPLOAD_DECISION_FAILED || it->retries >= MAX_RETRIES) {
                    db_update_upload_record(it->uploadRecordId, "failed", it->retries,
                                            result.http_status, result.response_body,
                                            last_error[0] ? last_error : result.error_message);
                    db_delete_pending_upload(it->queueId);
                    devices_set_last_error(it->deviceCode, last_error[0] ? last_error : result.error_message);
                    int deviceCode = it->deviceCode;
                    it = g_queue.erase(it);
                    refresh_device_pending_count_locked(deviceCode);
                } else {
                    db_update_upload_record(it->uploadRecordId, "retrying", it->retries,
                                            result.http_status, result.response_body,
                                            last_error[0] ? last_error : result.error_message);
                    ++it;
                }
            }
        }
        pthread_mutex_unlock(&g_mutex);
        struct timespec sleepTs = {1, 0};
        nanosleep(&sleepTs, NULL);
    }
    return NULL;
}

int upload_queue_reload_from_db(void)
{
    pthread_mutex_lock(&g_mutex);
    g_queue.clear();
    load_pending_from_db_locked();
    pthread_mutex_unlock(&g_mutex);
    return 0;
}

int upload_queue_start(void)
{
    pthread_mutex_lock(&g_mutex);
    if (g_running) {
        pthread_mutex_unlock(&g_mutex);
        return 0;
    }
    g_queue.clear();
    load_pending_from_db_locked();
    g_running = 1;
    if (pthread_create(&g_thread, NULL, worker_thread, NULL) != 0) {
        g_running = 0;
        pthread_mutex_unlock(&g_mutex);
        return -1;
    }
    g_thread_created = 1;
    pthread_mutex_unlock(&g_mutex);
    return 0;
}

int upload_queue_stop(void)
{
    pthread_t thread_to_join;
    int should_join = 0;

    pthread_mutex_lock(&g_mutex);
    if (!g_running) {
        pthread_mutex_unlock(&g_mutex);
        return 0;
    }
    g_running = 0;
    thread_to_join = g_thread;
    should_join = g_thread_created;
    g_thread_created = 0;
    pthread_cond_signal(&g_cond);
    pthread_mutex_unlock(&g_mutex);

    if (should_join) {
        pthread_join(thread_to_join, NULL);
    }
    return 0;
}

int upload_queue_enqueue(int deviceCode, const char *inspectionNo, const char *snCode, const char *json_payload)
{
    return upload_queue_enqueue_with_source(deviceCode, inspectionNo, snCode, json_payload, "auto");
}

int upload_queue_enqueue_with_source(int deviceCode, const char *inspectionNo, const char *snCode,
                                     const char *json_payload, const char *uploadSource)
{
    if (!json_payload) return -1;
    long long recordId = db_insert_upload_record(deviceCode, "", inspectionNo, snCode,
                                                 json_payload, "pending", 0, "",
                                                 uploadSource ? uploadSource : "auto");
    if (recordId <= 0) return -1;

    long long queueId = db_enqueue_pending_upload(recordId, deviceCode, inspectionNo, snCode,
                                                  json_payload, 0, "");
    if (queueId <= 0) {
        db_update_upload_record(recordId, "failed", 0, 0, "", "failed to persist queue");
        return -1;
    }

    pthread_mutex_lock(&g_mutex);
    QueueItem it;
    it.queueId = queueId;
    it.uploadRecordId = recordId;
    it.deviceCode = deviceCode;
    it.inspectionNo = inspectionNo ? inspectionNo : "";
    it.snCode = snCode ? snCode : "";
    it.payload = json_payload;
    it.retries = 0;
    it.lastSendEpoch = 0;
    g_queue.push_back(std::move(it));
    refresh_device_pending_count_locked(deviceCode);
    pthread_cond_signal(&g_cond);
    pthread_mutex_unlock(&g_mutex);
    return 0;
}

int upload_queue_requeue_existing(long long uploadRecordId, int deviceCode,
                                  const char *inspectionNo, const char *snCode,
                                  const char *json_payload)
{
    if (uploadRecordId <= 0 || !json_payload) return -1;
    if (db_has_pending_upload_for_record(uploadRecordId)) {
        return 1;
    }

    pthread_mutex_lock(&g_mutex);
    for (const auto &item : g_queue) {
        if (item.uploadRecordId == uploadRecordId) {
            pthread_mutex_unlock(&g_mutex);
            return 1;
        }
    }
    pthread_mutex_unlock(&g_mutex);

    if (db_update_upload_record(uploadRecordId, "retrying", 0, 0, "", "") != 0) {
        return -1;
    }
    db_update_upload_record_source(uploadRecordId, "retry");

    long long queueId = db_enqueue_pending_upload(uploadRecordId, deviceCode, inspectionNo, snCode,
                                                  json_payload, 0, "");
    if (queueId <= 0) {
        return -1;
    }

    pthread_mutex_lock(&g_mutex);
    QueueItem it;
    it.queueId = queueId;
    it.uploadRecordId = uploadRecordId;
    it.deviceCode = deviceCode;
    it.inspectionNo = inspectionNo ? inspectionNo : "";
    it.snCode = snCode ? snCode : "";
    it.payload = json_payload;
    it.retries = 0;
    it.lastSendEpoch = 0;
    g_queue.push_back(std::move(it));
    refresh_device_pending_count_locked(deviceCode);
    pthread_cond_signal(&g_cond);
    pthread_mutex_unlock(&g_mutex);
    return 0;
}

int upload_queue_pending_count(void)
{
    pthread_mutex_lock(&g_mutex);
    int c = (int)g_queue.size();
    pthread_mutex_unlock(&g_mutex);
    return c;
}

int upload_queue_pending_count_for_device(int deviceCode)
{
    pthread_mutex_lock(&g_mutex);
    int count = 0;
    for (const auto &item : g_queue) {
        if (item.deviceCode == deviceCode) count += 1;
    }
    pthread_mutex_unlock(&g_mutex);
    return count;
}
