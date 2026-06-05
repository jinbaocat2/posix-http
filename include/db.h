#ifndef POSIX_DB_H
#define POSIX_DB_H

#include <cstdint>
#include <cstddef>

typedef struct {
    long long queue_id;
    long long upload_record_id;
    int deviceCode;
    char inspectionNo[64];
    char snCode[64];
    char payload[8192];
    int retryCount;
    char lastSendAt[64];
} PendingUploadRecord;

typedef struct {
    int deviceCode;
    char deviceId[64];
    char deviceType[32];
    char bindIp[64];
    char inspectionNo[64];
    char snCode[64];
    int enabled;
    uint32_t lastSn;
    char lastSeenAt[32];
    char updatedAt[64];
} DeviceMetadataRecord;

int db_init(const char *path);
void db_insert_event(int deviceCode, const char *inspectionNo, const char *snCode, const char *status,
                     const char *result, int product, int statusByte, const char *timestamp,
                     const char *remoteAddr, const char *rawHex, const char *uploadStatus, int retryCount,
                     const char *lastError);
int db_update_device_metadata(int deviceCode, const char *inspectionNo, const char *snCode);
int db_upsert_device_config(int deviceCode, const char *deviceId, const char *deviceType,
                            const char *bindIp, int enabled, const char *lastSeenAt);
int db_get_device_metadata(int deviceCode, DeviceMetadataRecord *out);
int db_get_device_metadata_by_device_id(const char *deviceId, DeviceMetadataRecord *out);
int db_get_device_metadata_by_bind_ip(const char *bindIp, DeviceMetadataRecord *out);
int db_store_last_sn(int deviceCode, uint32_t sn);
int db_load_last_sn(int deviceCode, uint32_t *out_sn);
long long db_next_upload_seq(const char *deviceId);
long long db_insert_upload_record(int deviceCode, const char *deviceId, const char *inspectionNo,
                                  const char *snCode, const char *payload, const char *status,
                                  int retryCount, const char *lastError, const char *uploadSource);
int db_update_upload_record(long long recordId, const char *status, int retryCount,
                            long httpStatus, const char *responseBody, const char *lastError);
int db_update_upload_record_source(long long recordId, const char *uploadSource);
long long db_enqueue_pending_upload(long long uploadRecordId, int deviceCode, const char *inspectionNo,
                                    const char *snCode, const char *payload, int retryCount,
                                    const char *lastSendAt);
int db_update_pending_upload(long long queueId, int retryCount, const char *lastSendAt);
int db_delete_pending_upload(long long queueId);
int db_load_pending_uploads(PendingUploadRecord *records, int max_records);
char *db_get_recent_device_events_json(int limit, int deviceCode);
char *db_get_upload_records_json(int limit, int deviceCode);
char *db_get_upload_records_json_by_device_id(int limit, const char *deviceId);
char *db_get_historical_devices_json(int limit);
char *db_get_measure_fields_json(const char *deviceId);
int db_clear_upload_records(const char *deviceId, int *deletedCount);
int db_clear_device_events(int deviceCode, int *deletedCount);
int db_get_upload_record_by_device_seq(const char *deviceId, long long seq,
                                       int *deviceCode, char *inspectionNo, size_t inspectionNoLen,
                                       char *snCode, size_t snCodeLen, char *payload, size_t payloadLen,
                                       long long *recordId);
int db_has_pending_upload_for_record(long long recordId);
void db_set_auth_token_ttl_seconds(int ttlSeconds);
void db_set_retention_days(int deviceEventsRetainDays, int uploadRecordsRetainDays);
int db_apply_retention_cleanup(void);
int db_auth_is_initialized(void);
int db_auth_bootstrap_admin(const char *username, const char *passwordHash, const char *passwordSalt);
int db_auth_get_admin_credentials(char *username, size_t usernameLen,
                                  char *passwordHash, size_t passwordHashLen,
                                  char *passwordSalt, size_t passwordSaltLen);
int db_auth_replace_session(const char *username, const char *token);
int db_auth_get_session(char *username, size_t usernameLen, char *token, size_t tokenLen);
int db_auth_validate_token(const char *token);
int db_auth_update_admin_password(const char *username, const char *passwordHash, const char *passwordSalt);
int db_auth_delete_session(void);
int db_generate_random_hex(int numBytes, char *out, size_t outLen);
void db_close(void);

#endif /* POSIX_DB_H */
