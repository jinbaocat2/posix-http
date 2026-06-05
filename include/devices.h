#ifndef POSIX_DEVICES_H
#define POSIX_DEVICES_H

#include <stdint.h>
#include <stddef.h>

#define MAX_DEVICES 256

typedef struct {
    char device_id[64];
    char device_type[32];
    char bind_ip[64];
    char protocol_name[32];
    char remote_addr[64];
    char status[32];
    char result[32];
    char latest_summary[128];
    char measure_data_json[512];
    char measure_data_source[32];
    char measure_data_time[32];
    int has_measure_data;
    int product;
    char inspection_no[64];
    char sn_code[64];
    char last_error[128];
    char last_sample_time[32];
    char last_receive_time[32];
    int enabled;
    int is_online;
    int pending_upload_count;
    uint32_t last_sn;
} Device;

void devices_init(void);
void devices_update(int deviceCode, uint8_t modelCode, uint8_t statusByte);
void devices_get_snapshot(int deviceCode, Device *out);
int devices_sync_from_metadata(int deviceCode);
int devices_sync_all_from_metadata(void);
int devices_get_code_by_bind_ip(const char *bindIp);
int devices_touch_bind_ip(int deviceCode, const char *bindIp, const char *lastSeenAt);
int devices_persist_runtime_config(int deviceCode);
int devices_set_order(int deviceCode, const char *inspectionNo, const char *snCode);
int devices_has_order(int deviceCode);
int devices_get_order(int deviceCode, char *inspectionNo, size_t insp_len, char *snCode, size_t sn_len);
int devices_is_known(int deviceCode);
void devices_set_last_sn(int deviceCode, uint32_t sn);
int devices_get_code_by_id(const char *deviceId);
int devices_allocate_by_id(const char *deviceId);
int devices_get_id(int deviceCode, char *deviceId, size_t id_len);
int devices_set_runtime_fields(int deviceCode, const char *deviceType, const char *protocolName,
                               const char *remoteAddr, const char *latestSummary,
                               const char *lastError, const char *lastSampleTime,
                               const char *lastReceiveTime, int isOnline, int pendingUploadCount);
int devices_mark_connected(int deviceCode, const char *remoteAddr);
int devices_mark_disconnected(int deviceCode, const char *lastError);
int devices_set_pending_upload_count(int deviceCode, int pendingUploadCount);
int devices_set_latest_summary(int deviceCode, const char *latestSummary);
int devices_set_protocol_info(int deviceCode, const char *deviceType, const char *protocolName);
int devices_set_last_error(int deviceCode, const char *lastError);
int devices_clear_last_error(int deviceCode);
int devices_set_measure_data_json(int deviceCode, const char *measureDataJson, const char *source);
void devices_reset_start(void); /* spawns daily reset thread */

#endif /* POSIX_DEVICES_H */
