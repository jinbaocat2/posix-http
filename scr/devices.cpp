#include "devices.h"
#include "db.h"
#include "log.h"
#include "mqtt.h"
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <unordered_map>

#if defined(_WIN32) && !defined(gmtime_r)
static inline struct tm *gmtime_r(const time_t *timep, struct tm *result) {
    if (!result) return NULL;
    gmtime_s(result, timep);
    return result;
}
#endif

#if defined(_WIN32) && !defined(localtime_r)
static inline struct tm *localtime_r(const time_t *timep, struct tm *result) {
    if (!result) return NULL;
    localtime_s(result, timep);
    return result;
}
#endif

static Device devices[MAX_DEVICES];
static pthread_mutex_t devices_mutex = PTHREAD_MUTEX_INITIALIZER;
static time_t last_activity[MAX_DEVICES];
static uint8_t last_status_byte[MAX_DEVICES];
static time_t last_stopped_publish[MAX_DEVICES];
static std::unordered_map<std::string, int> device_id_to_code;

static void copy_text(char *dst, size_t dst_len, const char *src)
{
    if (!dst || dst_len == 0) return;
    if (!src) src = "";
    strncpy(dst, src, dst_len - 1);
    dst[dst_len - 1] = '\0';
}

static void normalize_bind_ip(const char *src, char *dst, size_t dst_len)
{
    if (!dst || dst_len == 0) return;
    dst[0] = '\0';
    if (!src) return;

    while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') src++;
    if (*src == '\0') return;

    const char *end = src + strlen(src);
    while (end > src && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) end--;
    if (end <= src) return;
    size_t len = (size_t)(end - src);
    if (len >= dst_len) len = dst_len - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void format_local_time_now(char *out, size_t out_len)
{
    if (!out || out_len == 0) return;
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
    snprintf(out, out_len, "%04d-%02d-%02dT%02d:%02d:%02d%c%02d:%02d",
             local_tm.tm_year + 1900, local_tm.tm_mon + 1, local_tm.tm_mday,
             local_tm.tm_hour, local_tm.tm_min, local_tm.tm_sec,
             sign, offset_hours, offset_minutes);
}

static void ensure_defaults(Device *d)
{
    if (!d) return;
    if (d->status[0] == '\0') copy_text(d->status, sizeof(d->status), "Running");
    if (d->result[0] == '\0') copy_text(d->result, sizeof(d->result), "Normal");
    if (d->enabled == 0 &&
        d->device_id[0] == '\0' &&
        d->bind_ip[0] == '\0' &&
        d->inspection_no[0] == '\0' &&
        d->sn_code[0] == '\0' &&
        d->product == 0 &&
        d->last_sn == 0) {
        d->enabled = 1;
    }
}

void devices_init(void)
{
    memset(devices, 0, sizeof(devices));
    memset(last_activity, 0, sizeof(last_activity));
    memset(last_status_byte, 0, sizeof(last_status_byte));
    memset(last_stopped_publish, 0, sizeof(last_stopped_publish));
    device_id_to_code.clear();
}

static int apply_metadata_to_runtime_locked(const DeviceMetadataRecord *meta)
{
    if (!meta) return -1;
    if (meta->deviceCode < 0 || meta->deviceCode >= MAX_DEVICES) return -1;

    Device *d = &devices[meta->deviceCode];
    char normalized_bind_ip[64];
    normalize_bind_ip(meta->bindIp, normalized_bind_ip, sizeof(normalized_bind_ip));

    for (int i = 0; i < MAX_DEVICES; ++i) {
        if (i == meta->deviceCode) continue;
        if (meta->deviceId[0] && devices[i].device_id[0] &&
            strcmp(devices[i].device_id, meta->deviceId) == 0) {
            device_id_to_code.erase(devices[i].device_id);
            devices[i].device_id[0] = '\0';
        }
        if (normalized_bind_ip[0] && devices[i].bind_ip[0]) {
            char other_bind_ip[64];
            normalize_bind_ip(devices[i].bind_ip, other_bind_ip, sizeof(other_bind_ip));
            if (other_bind_ip[0] && strcmp(other_bind_ip, normalized_bind_ip) == 0) {
                devices[i].bind_ip[0] = '\0';
            }
        }
    }

    if (d->device_id[0] && strcmp(d->device_id, meta->deviceId) != 0) {
        device_id_to_code.erase(d->device_id);
    }
    copy_text(d->device_id, sizeof(d->device_id), meta->deviceId);
    if (d->device_id[0]) {
        device_id_to_code[d->device_id] = meta->deviceCode;
    }
    copy_text(d->device_type, sizeof(d->device_type), meta->deviceType);
    copy_text(d->bind_ip, sizeof(d->bind_ip), normalized_bind_ip);
    if (meta->inspectionNo[0]) copy_text(d->inspection_no, sizeof(d->inspection_no), meta->inspectionNo);
    if (meta->snCode[0]) copy_text(d->sn_code, sizeof(d->sn_code), meta->snCode);
    if (meta->lastSeenAt[0]) {
        copy_text(d->last_receive_time, sizeof(d->last_receive_time), meta->lastSeenAt);
    }
    d->enabled = meta->enabled ? 1 : 0;
    if (meta->lastSn > 0 && d->last_sn == 0) d->last_sn = meta->lastSn;
    ensure_defaults(d);
    return 0;
}

static int load_metadata_by_device_id_locked(const char *deviceId, DeviceMetadataRecord *out)
{
    if (!deviceId || deviceId[0] == '\0') return -1;
    if (db_get_device_metadata_by_device_id(deviceId, out) != 0) return -1;
    return apply_metadata_to_runtime_locked(out);
}

int devices_sync_from_metadata(int deviceCode)
{
    DeviceMetadataRecord meta;
    if (db_get_device_metadata(deviceCode, &meta) != 0) return -1;
    pthread_mutex_lock(&devices_mutex);
    int rc = apply_metadata_to_runtime_locked(&meta);
    pthread_mutex_unlock(&devices_mutex);
    return rc;
}

int devices_sync_all_from_metadata(void)
{
    int synced = 0;
    for (int i = 0; i < MAX_DEVICES; ++i) {
        if (devices_sync_from_metadata(i) == 0) synced++;
    }
    return synced;
}

void devices_get_snapshot(int deviceCode, Device *out)
{
    if (!out) return;
    if (deviceCode < 0 || deviceCode >= MAX_DEVICES) return;
    pthread_mutex_lock(&devices_mutex);
    *out = devices[deviceCode];
    ensure_defaults(out);
    pthread_mutex_unlock(&devices_mutex);
}

int devices_get_code_by_id(const char *deviceId)
{
    if (!deviceId || deviceId[0] == '\0') return -1;
    pthread_mutex_lock(&devices_mutex);
    auto it = device_id_to_code.find(deviceId);
    int code = (it != device_id_to_code.end()) ? it->second : -1;
    if (code < 0) {
        DeviceMetadataRecord meta;
        if (load_metadata_by_device_id_locked(deviceId, &meta) == 0) {
            code = meta.deviceCode;
        }
    }
    pthread_mutex_unlock(&devices_mutex);
    return code;
}

int devices_get_code_by_bind_ip(const char *bindIp)
{
    if (!bindIp || bindIp[0] == '\0') return -1;
    char normalized_bind_ip[64];
    normalize_bind_ip(bindIp, normalized_bind_ip, sizeof(normalized_bind_ip));
    if (!normalized_bind_ip[0]) return -1;

    DeviceMetadataRecord meta;
    if (db_get_device_metadata_by_bind_ip(normalized_bind_ip, &meta) == 0) {
        pthread_mutex_lock(&devices_mutex);
        apply_metadata_to_runtime_locked(&meta);
        pthread_mutex_unlock(&devices_mutex);
        return meta.deviceCode;
    }

    pthread_mutex_lock(&devices_mutex);
    for (int i = 0; i < MAX_DEVICES; i++) {
        if (!devices[i].enabled || devices[i].bind_ip[0] == '\0') continue;
        char runtime_bind_ip[64];
        normalize_bind_ip(devices[i].bind_ip, runtime_bind_ip, sizeof(runtime_bind_ip));
        if (runtime_bind_ip[0] && strcmp(runtime_bind_ip, normalized_bind_ip) == 0) {
            pthread_mutex_unlock(&devices_mutex);
            return i;
        }
    }
    pthread_mutex_unlock(&devices_mutex);
    return -1;
}

int devices_allocate_by_id(const char *deviceId)
{
    if (!deviceId || deviceId[0] == '\0') return -1;
    pthread_mutex_lock(&devices_mutex);
    auto it = device_id_to_code.find(deviceId);
    if (it != device_id_to_code.end()) {
        int code = it->second;
        pthread_mutex_unlock(&devices_mutex);
        return code;
    }

    DeviceMetadataRecord meta;
    if (load_metadata_by_device_id_locked(deviceId, &meta) == 0) {
        int code = meta.deviceCode;
        pthread_mutex_unlock(&devices_mutex);
        return code;
    }

    int freeIndex = -1;
    for (int i = 0; i < MAX_DEVICES; i++) {
        if (devices[i].device_id[0] == '\0') {
            freeIndex = i;
            break;
        }
    }
    if (freeIndex < 0) {
        pthread_mutex_unlock(&devices_mutex);
        return -1;
    }

    Device *d = &devices[freeIndex];
    memset(d, 0, sizeof(*d));
    copy_text(d->device_id, sizeof(d->device_id), deviceId);
    copy_text(d->status, sizeof(d->status), "Running");
    copy_text(d->result, sizeof(d->result), "Normal");
    d->enabled = 1;
    format_local_time_now(d->last_receive_time, sizeof(d->last_receive_time));
    device_id_to_code[deviceId] = freeIndex;
    pthread_mutex_unlock(&devices_mutex);
    return freeIndex;
}

int devices_get_id(int deviceCode, char *deviceId, size_t id_len)
{
    if (deviceCode < 0 || deviceCode >= MAX_DEVICES) return -1;
    if (!deviceId || id_len == 0) return -1;
    pthread_mutex_lock(&devices_mutex);
    copy_text(deviceId, id_len, devices[deviceCode].device_id);
    pthread_mutex_unlock(&devices_mutex);
    return 0;
}

int devices_set_order(int deviceCode, const char *inspectionNo, const char *snCode)
{
    if (deviceCode < 0 || deviceCode >= MAX_DEVICES) return -1;
    pthread_mutex_lock(&devices_mutex);
    if (inspectionNo) copy_text(devices[deviceCode].inspection_no, sizeof(devices[deviceCode].inspection_no), inspectionNo);
    if (snCode) copy_text(devices[deviceCode].sn_code, sizeof(devices[deviceCode].sn_code), snCode);
    pthread_mutex_unlock(&devices_mutex);
    return 0;
}

int devices_touch_bind_ip(int deviceCode, const char *bindIp, const char *lastSeenAt)
{
    if (deviceCode < 0 || deviceCode >= MAX_DEVICES) return -1;
    char normalized_bind_ip[64];
    normalize_bind_ip(bindIp, normalized_bind_ip, sizeof(normalized_bind_ip));
    char device_id[128];
    char device_type[64];
    char seen_at[64];
    pthread_mutex_lock(&devices_mutex);
    if (normalized_bind_ip[0]) {
        for (int i = 0; i < MAX_DEVICES; ++i) {
            if (i == deviceCode || devices[i].bind_ip[0] == '\0') continue;
            char other_bind_ip[64];
            normalize_bind_ip(devices[i].bind_ip, other_bind_ip, sizeof(other_bind_ip));
            if (other_bind_ip[0] && strcmp(other_bind_ip, normalized_bind_ip) == 0) {
                devices[i].bind_ip[0] = '\0';
            }
        }
        copy_text(devices[deviceCode].bind_ip, sizeof(devices[deviceCode].bind_ip), normalized_bind_ip);
    }
    if (lastSeenAt && lastSeenAt[0]) {
        copy_text(devices[deviceCode].last_receive_time, sizeof(devices[deviceCode].last_receive_time), lastSeenAt);
    }
    devices[deviceCode].enabled = 1;
    copy_text(device_id, sizeof(device_id), devices[deviceCode].device_id);
    copy_text(device_type, sizeof(device_type), devices[deviceCode].device_type);
    copy_text(seen_at, sizeof(seen_at), devices[deviceCode].last_receive_time);
    pthread_mutex_unlock(&devices_mutex);
    return db_upsert_device_config(deviceCode, device_id, device_type, normalized_bind_ip, 1, seen_at);
}

int devices_has_order(int deviceCode)
{
    if (deviceCode < 0 || deviceCode >= MAX_DEVICES) return 0;
    pthread_mutex_lock(&devices_mutex);
    int has = (devices[deviceCode].inspection_no[0] != '\0' && devices[deviceCode].sn_code[0] != '\0');
    pthread_mutex_unlock(&devices_mutex);
    return has;
}

int devices_get_order(int deviceCode, char *inspectionNo, size_t insp_len, char *snCode, size_t sn_len)
{
    if (deviceCode < 0 || deviceCode >= MAX_DEVICES) return -1;
    if (!inspectionNo || !snCode) return -1;
    pthread_mutex_lock(&devices_mutex);
    copy_text(inspectionNo, insp_len, devices[deviceCode].inspection_no);
    copy_text(snCode, sn_len, devices[deviceCode].sn_code);
    pthread_mutex_unlock(&devices_mutex);
    return 0;
}

int devices_is_known(int deviceCode)
{
    if (deviceCode < 0 || deviceCode >= MAX_DEVICES) return 0;
    pthread_mutex_lock(&devices_mutex);
    int known = (devices[deviceCode].status[0] != '\0'
                 || devices[deviceCode].inspection_no[0] != '\0'
                 || devices[deviceCode].sn_code[0] != '\0'
                 || devices[deviceCode].device_id[0] != '\0'
                 || devices[deviceCode].bind_ip[0] != '\0'
                 || devices[deviceCode].product != 0
                 || devices[deviceCode].last_sn != 0);
    pthread_mutex_unlock(&devices_mutex);
    return known;
}

void devices_set_last_sn(int deviceCode, uint32_t sn)
{
    if (deviceCode < 0 || deviceCode >= MAX_DEVICES) return;
    pthread_mutex_lock(&devices_mutex);
    devices[deviceCode].last_sn = sn;
    pthread_mutex_unlock(&devices_mutex);
}

int devices_set_runtime_fields(int deviceCode, const char *deviceType, const char *protocolName,
                               const char *remoteAddr, const char *latestSummary,
                               const char *lastError, const char *lastSampleTime,
                               const char *lastReceiveTime, int isOnline, int pendingUploadCount)
{
    if (deviceCode < 0 || deviceCode >= MAX_DEVICES) return -1;
    pthread_mutex_lock(&devices_mutex);
    Device *d = &devices[deviceCode];
    if (deviceType) copy_text(d->device_type, sizeof(d->device_type), deviceType);
    if (protocolName) copy_text(d->protocol_name, sizeof(d->protocol_name), protocolName);
    if (remoteAddr) copy_text(d->remote_addr, sizeof(d->remote_addr), remoteAddr);
    if (latestSummary) copy_text(d->latest_summary, sizeof(d->latest_summary), latestSummary);
    if (lastError) copy_text(d->last_error, sizeof(d->last_error), lastError);
    if (lastSampleTime) copy_text(d->last_sample_time, sizeof(d->last_sample_time), lastSampleTime);
    if (lastReceiveTime) copy_text(d->last_receive_time, sizeof(d->last_receive_time), lastReceiveTime);
    if (isOnline >= 0) d->is_online = isOnline;
    d->enabled = 1;
    if (pendingUploadCount >= 0) d->pending_upload_count = pendingUploadCount;
    pthread_mutex_unlock(&devices_mutex);
    return 0;
}

int devices_mark_connected(int deviceCode, const char *remoteAddr)
{
    char nowbuf[32];
    format_local_time_now(nowbuf, sizeof(nowbuf));
    return devices_set_runtime_fields(deviceCode, NULL, NULL, remoteAddr, NULL, "",
                                      NULL, nowbuf, 1, -1);
}

int devices_mark_disconnected(int deviceCode, const char *lastError)
{
    char nowbuf[32];
    format_local_time_now(nowbuf, sizeof(nowbuf));
    return devices_set_runtime_fields(deviceCode, NULL, NULL, NULL, NULL, lastError,
                                      NULL, nowbuf, 0, -1);
}

int devices_set_pending_upload_count(int deviceCode, int pendingUploadCount)
{
    return devices_set_runtime_fields(deviceCode, NULL, NULL, NULL, NULL, NULL, NULL, NULL, -1, pendingUploadCount);
}

int devices_set_latest_summary(int deviceCode, const char *latestSummary)
{
    return devices_set_runtime_fields(deviceCode, NULL, NULL, NULL, latestSummary, NULL, NULL, NULL, -1, -1);
}

int devices_set_protocol_info(int deviceCode, const char *deviceType, const char *protocolName)
{
    return devices_set_runtime_fields(deviceCode, deviceType, protocolName, NULL, NULL, NULL, NULL, NULL, -1, -1);
}

int devices_set_last_error(int deviceCode, const char *lastError)
{
    return devices_set_runtime_fields(deviceCode, NULL, NULL, NULL, NULL, lastError, NULL, NULL, -1, -1);
}

int devices_clear_last_error(int deviceCode)
{
    return devices_set_runtime_fields(deviceCode, NULL, NULL, NULL, NULL, "", NULL, NULL, -1, -1);
}

int devices_set_measure_data_json(int deviceCode, const char *measureDataJson, const char *source)
{
    if (deviceCode < 0 || deviceCode >= MAX_DEVICES) return -1;
    char nowbuf[32];
    format_local_time_now(nowbuf, sizeof(nowbuf));
    pthread_mutex_lock(&devices_mutex);
    copy_text(devices[deviceCode].measure_data_json, sizeof(devices[deviceCode].measure_data_json),
              measureDataJson ? measureDataJson : "");
    copy_text(devices[deviceCode].measure_data_source, sizeof(devices[deviceCode].measure_data_source),
              source ? source : "");
    copy_text(devices[deviceCode].measure_data_time, sizeof(devices[deviceCode].measure_data_time), nowbuf);
    devices[deviceCode].has_measure_data = (measureDataJson && measureDataJson[0]) ? 1 : 0;
    pthread_mutex_unlock(&devices_mutex);
    return 0;
}

void devices_update(int deviceCode, uint8_t funcCode, uint8_t statusByte)
{
    if (deviceCode < 0 || deviceCode >= MAX_DEVICES) return;

    pthread_mutex_lock(&devices_mutex);
    Device *d = &devices[deviceCode];
    bool firstUpdate = (d->status[0] == '\0');
    const bool isDO = (funcCode == 0x45);
    const bool isDI = (funcCode == 0x42);
    char nowbuf[32];
    format_local_time_now(nowbuf, sizeof(nowbuf));

    if (firstUpdate) {
        copy_text(d->status, sizeof(d->status), "Running");
        copy_text(d->result, sizeof(d->result), "Normal");
        d->product = 0;
    }

    d->is_online = 1;
    copy_text(d->last_receive_time, sizeof(d->last_receive_time), nowbuf);
    copy_text(d->last_sample_time, sizeof(d->last_sample_time), nowbuf);

    if (isDO) {
        copy_text(d->status, sizeof(d->status), "Running");
        copy_text(d->result, sizeof(d->result), "normal");
        last_activity[deviceCode] = time(NULL);
        last_status_byte[deviceCode] = statusByte;
        pthread_mutex_unlock(&devices_mutex);
        return;
    }

    if (isDI) {
        bool pass = (statusByte == 0x01);
        bool fail = (statusByte == 0x02);
        bool changed = (statusByte != last_status_byte[deviceCode]);
        bool heartbeat_running = (((statusByte & 0x08) != 0) || statusByte == 0x0F || changed || pass || fail);

        if (fail) copy_text(d->result, sizeof(d->result), "fail");
        else if (pass) copy_text(d->result, sizeof(d->result), "pass");
        else copy_text(d->result, sizeof(d->result), "normal");

        if (heartbeat_running) copy_text(d->status, sizeof(d->status), "Running");

        if (changed || pass || fail) {
            last_activity[deviceCode] = time(NULL);
            last_status_byte[deviceCode] = statusByte;
        }

        if (pass) d->product += 1;
    }

    pthread_mutex_unlock(&devices_mutex);
}

static void *daily_reset_thread(void *arg)
{
    (void)arg;
    while (1) {
        time_t now = time(NULL);
        struct tm tmnow;
        localtime_r(&now, &tmnow);
        tmnow.tm_hour = 0;
        tmnow.tm_min = 0;
        tmnow.tm_sec = 0;
        tmnow.tm_mday += 1;
        time_t nextMid = mktime(&tmnow);
        if (nextMid == (time_t)-1) nextMid = now + 24 * 3600;
        double seconds = difftime(nextMid, now);
        if (seconds > 0) sleep((unsigned int)seconds);
        pthread_mutex_lock(&devices_mutex);
        for (int i = 0; i < MAX_DEVICES; i++) devices[i].product = 0;
        pthread_mutex_unlock(&devices_mutex);
        log_message("Daily production count reset completed at %ld", time(NULL));
    }
    return NULL;
}

static void *heartbeat_monitor_thread(void *arg)
{
    (void)arg;
    while (1) {
        time_t now = time(NULL);
        pthread_mutex_lock(&devices_mutex);
        for (int i = 0; i < MAX_DEVICES; i++) {
            if (last_activity[i] > 0) {
                double diff = difftime(now, last_activity[i]);
                if (diff > 90.0) {
                    copy_text(devices[i].status, sizeof(devices[i].status), "Stopped");
                    copy_text(devices[i].result, sizeof(devices[i].result), "Normal");
                    devices[i].is_online = 0;
                    Device snap = devices[i];
                    pthread_mutex_unlock(&devices_mutex);
                    mqtt_publish_device(i, &snap, last_status_byte[i]);
                    pthread_mutex_lock(&devices_mutex);
                    last_stopped_publish[i] = now;
                    last_activity[i] = 0;
                }
            }
        }
        pthread_mutex_unlock(&devices_mutex);
        struct timespec ts = {5, 0};
        nanosleep(&ts, NULL);
    }
    return NULL;
}

void devices_reset_start(void)
{
    pthread_t tid;
    if (pthread_create(&tid, NULL, daily_reset_thread, NULL) == 0) {
        pthread_detach(tid);
    } else {
        log_message("Failed to create daily reset thread");
    }

    pthread_t hb;
    if (pthread_create(&hb, NULL, heartbeat_monitor_thread, NULL) == 0) {
        pthread_detach(hb);
    } else {
        log_message("Failed to create heartbeat monitor thread");
    }
}
