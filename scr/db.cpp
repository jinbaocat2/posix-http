#include "db.h"
#include "log.h"
#include <sqlite3.h>
#include <pthread.h>
#include <string.h>
#include <cstdint>
#include <time.h>
#include <stdlib.h>
#include <stdio.h>
#include <cjson/cJSON.h>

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

static sqlite3 *db = NULL;
static pthread_mutex_t db_mutex = PTHREAD_MUTEX_INITIALIZER;
static int auth_token_ttl_seconds = 28800;
static int device_events_retain_days = 30;
static int upload_records_retain_days = 180;
static int execute_sql(const char *sql);
static void normalize_bind_ip(const char *src, char *dst, size_t dst_len);
static int normalize_device_metadata_bind_ip(void);

static void local_time_iso(time_t when, char *out, size_t out_len)
{
    if (!out || out_len == 0) return;
    struct tm local_tm;
    struct tm gmt_tm;
    localtime_r(&when, &local_tm);
    gmtime_r(&when, &gmt_tm);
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

static void local_now_iso(char *out, size_t out_len)
{
    local_time_iso(time(NULL), out, out_len);
}

static void local_plus_seconds_iso(time_t when, int offset_seconds, char *out, size_t out_len)
{
    local_time_iso(when + offset_seconds, out, out_len);
}

static int delete_older_rows(const char *sql, const char *cutoff_iso, const char *label)
{
    if (!db || !sql || !cutoff_iso || !label) return -1;

    sqlite3_stmt *stmt = NULL;
    int deleted_rows = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        log_message("Failed to prepare %s retention cleanup: %s", label, sqlite3_errmsg(db));
        return -1;
    }

    sqlite3_bind_text(stmt, 1, cutoff_iso, -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        log_message("Failed to execute %s retention cleanup: %s", label, sqlite3_errmsg(db));
    } else {
        deleted_rows = sqlite3_changes(db);
    }
    sqlite3_finalize(stmt);
    return deleted_rows;
}

static int cleanup_table_retention_locked(const char *label, int retain_days, const char *sql)
{
    if (retain_days <= 0) {
        log_message("Retention cleanup skipped for %s: disabled", label);
        return 0;
    }

    time_t now = time(NULL);
    char cutoff_iso[64];
    local_plus_seconds_iso(now, -retain_days * 86400, cutoff_iso, sizeof(cutoff_iso));

    int deleted_rows = delete_older_rows(sql, cutoff_iso, label);
    if (deleted_rows < 0) return -1;

    log_message("Retention cleanup for %s: retain_days=%d cutoff=%s deleted=%d",
                label, retain_days, cutoff_iso, deleted_rows);
    return 0;
}

static int execute_sql(const char *sql)
{
    char *err = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &err);
    if (rc != SQLITE_OK) {
        log_message("DB execute failed: %s", err ? err : "unknown");
        if (err) sqlite3_free(err);
        return -1;
    }
    return 0;
}

static int table_has_column(const char *table, const char *column)
{
    if (!db || !table || !column) return 0;
    char sql[128];
    snprintf(sql, sizeof(sql), "PRAGMA table_info(%s);", table);
    sqlite3_stmt *stmt = NULL;
    int exists = 0;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return 0;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const char *name = (const char *)sqlite3_column_text(stmt, 1);
        if (name && strcmp(name, column) == 0) {
            exists = 1;
            break;
        }
    }
    sqlite3_finalize(stmt);
    return exists;
}

static int migrate_upload_seq_state_table(void)
{
    if (!db) return -1;
    if (!table_has_column("upload_seq_state", "gatewayId")) return 0;
    if (table_has_column("upload_seq_state", "deviceId")) return 0;

    const char *rename_sql = "ALTER TABLE upload_seq_state RENAME TO upload_seq_state_legacy;";
    const char *create_sql =
        "CREATE TABLE IF NOT EXISTS upload_seq_state ("
        "deviceId TEXT PRIMARY KEY,"
        "lastSeq INTEGER NOT NULL,"
        "updatedAt TEXT"
        ");";
    const char *drop_sql = "DROP TABLE IF EXISTS upload_seq_state_legacy;";

    if (execute_sql(rename_sql) != 0) return -1;
    if (execute_sql(create_sql) != 0) return -1;
    if (execute_sql(drop_sql) != 0) return -1;
    log_message("Migrated upload_seq_state schema from gatewayId to deviceId");
    return 0;
}

static int add_column_if_missing(const char *table, const char *column, const char *definition)
{
    if (table_has_column(table, column)) return 0;
    char sql[256];
    snprintf(sql, sizeof(sql), "ALTER TABLE %s ADD COLUMN %s %s;", table, column, definition);
    return execute_sql(sql);
}

static int migrate_schema(void)
{
    if (add_column_if_missing("device_metadata", "deviceId", "TEXT") != 0) return -1;
    if (add_column_if_missing("device_metadata", "deviceType", "TEXT") != 0) return -1;
    if (add_column_if_missing("device_metadata", "bindIp", "TEXT") != 0) return -1;
    if (add_column_if_missing("device_metadata", "enabled", "INTEGER DEFAULT 1") != 0) return -1;
    if (add_column_if_missing("device_metadata", "last_seen_at", "TEXT") != 0) return -1;
    if (add_column_if_missing("upload_records", "gatewayId", "TEXT") != 0) return -1;
    if (add_column_if_missing("upload_records", "seq", "INTEGER DEFAULT 0") != 0) return -1;
    if (add_column_if_missing("upload_records", "schemaVersion", "TEXT") != 0) return -1;
    if (add_column_if_missing("upload_records", "uploadSource", "TEXT") != 0) return -1;
    if (add_column_if_missing("auth_session", "expiresAt", "TEXT") != 0) return -1;

    if (execute_sql(
            "CREATE TABLE IF NOT EXISTS device_measure_fields ("
            "id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "deviceId TEXT NOT NULL,"
            "fieldKey TEXT NOT NULL,"
            "displayName TEXT,"
            "unit TEXT,"
            "valueType TEXT DEFAULT 'number',"
            "sortOrder INTEGER DEFAULT 0,"
            "enabled INTEGER DEFAULT 1,"
            "updated_at TEXT"
            ");") != 0) return -1;
    if (execute_sql(
            "CREATE TABLE IF NOT EXISTS auth_admin ("
            "username TEXT PRIMARY KEY,"
            "passwordHash TEXT NOT NULL,"
            "passwordSalt TEXT NOT NULL,"
            "createdAt TEXT,"
            "updatedAt TEXT"
            ");") != 0) return -1;
    if (execute_sql(
            "CREATE TABLE IF NOT EXISTS auth_session ("
            "username TEXT PRIMARY KEY,"
            "token TEXT NOT NULL,"
            "createdAt TEXT,"
            "updatedAt TEXT,"
            "expiresAt TEXT"
            ");") != 0) return -1;
    if (migrate_upload_seq_state_table() != 0) return -1;

    if (execute_sql("CREATE INDEX IF NOT EXISTS idx_device_metadata_device_id ON device_metadata(deviceId);") != 0) return -1;
    if (execute_sql("CREATE INDEX IF NOT EXISTS idx_device_metadata_bind_ip ON device_metadata(bindIp);") != 0) return -1;
    if (execute_sql("CREATE INDEX IF NOT EXISTS idx_device_measure_fields_device_id ON device_measure_fields(deviceId);") != 0) return -1;
    if (execute_sql("CREATE INDEX IF NOT EXISTS idx_device_measure_fields_sort_order ON device_measure_fields(deviceId, sortOrder);") != 0) return -1;
    if (execute_sql("CREATE INDEX IF NOT EXISTS idx_upload_records_device_id ON upload_records(deviceId);") != 0) return -1;
    if (execute_sql("CREATE INDEX IF NOT EXISTS idx_upload_records_device_seq ON upload_records(deviceId, seq);") != 0) return -1;
    if (execute_sql("CREATE INDEX IF NOT EXISTS idx_upload_records_device_code ON upload_records(deviceCode);") != 0) return -1;
    if (execute_sql("CREATE INDEX IF NOT EXISTS idx_upload_records_status ON upload_records(status);") != 0) return -1;
    if (execute_sql("CREATE INDEX IF NOT EXISTS idx_upload_records_created_at ON upload_records(createdAt);") != 0) return -1;
    if (execute_sql("DROP INDEX IF EXISTS idx_upload_records_gateway_seq;") != 0) return -1;
    if (execute_sql("CREATE INDEX IF NOT EXISTS idx_upload_queue_record_id ON upload_queue_persist(uploadRecordId);") != 0) return -1;
    if (execute_sql("CREATE INDEX IF NOT EXISTS idx_upload_seq_state_device_id ON upload_seq_state(deviceId);") != 0) return -1;
    if (execute_sql("DROP INDEX IF EXISTS idx_upload_seq_state_gateway_id;") != 0) return -1;
    if (execute_sql("CREATE UNIQUE INDEX IF NOT EXISTS idx_auth_session_token ON auth_session(token);") != 0) return -1;
    if (normalize_device_metadata_bind_ip() != 0) return -1;
    return 0;
}

static void copy_text(char *dst, size_t dst_len, const char *src)
{
    if (!dst || dst_len == 0) return;
    snprintf(dst, dst_len, "%s", src ? src : "");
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

static int normalize_device_metadata_bind_ip(void)
{
    const char *select_sql = "SELECT deviceCode, bindIp FROM device_metadata WHERE bindIp IS NOT NULL AND bindIp <> '';";
    const char *update_sql = "UPDATE device_metadata SET bindIp=?, updated_at=? WHERE deviceCode=?;";
    sqlite3_stmt *select_stmt = NULL;
    sqlite3_stmt *update_stmt = NULL;

    if (sqlite3_prepare_v2(db, select_sql, -1, &select_stmt, NULL) != SQLITE_OK) {
        log_message("Failed to prepare bindIp normalization select: %s", sqlite3_errmsg(db));
        return -1;
    }
    if (sqlite3_prepare_v2(db, update_sql, -1, &update_stmt, NULL) != SQLITE_OK) {
        log_message("Failed to prepare bindIp normalization update: %s", sqlite3_errmsg(db));
        sqlite3_finalize(select_stmt);
        return -1;
    }

    while (sqlite3_step(select_stmt) == SQLITE_ROW) {
        int device_code = sqlite3_column_int(select_stmt, 0);
        const char *bind_ip = (const char *)(sqlite3_column_text(select_stmt, 1) ? sqlite3_column_text(select_stmt, 1) : (const unsigned char *)"");
        char normalized_bind_ip[64];
        normalize_bind_ip(bind_ip, normalized_bind_ip, sizeof(normalized_bind_ip));
        if (strcmp(bind_ip, normalized_bind_ip) == 0) continue;

        char timestr[64];
        local_now_iso(timestr, sizeof(timestr));
        sqlite3_reset(update_stmt);
        sqlite3_clear_bindings(update_stmt);
        sqlite3_bind_text(update_stmt, 1, normalized_bind_ip, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(update_stmt, 2, timestr, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(update_stmt, 3, device_code);
        if (sqlite3_step(update_stmt) != SQLITE_DONE) {
            log_message("Failed to normalize bindIp for device %d: %s", device_code, sqlite3_errmsg(db));
        }
    }

    sqlite3_finalize(update_stmt);
    sqlite3_finalize(select_stmt);
    return 0;
}

static void extract_upload_metadata(const char *payload, char *deviceId, size_t deviceIdLen,
                                    char *gatewayId, size_t gatewayIdLen,
                                    long long *seq, char *schemaVersion, size_t schemaVersionLen)
{
    copy_text(deviceId, deviceIdLen, "");
    copy_text(gatewayId, gatewayIdLen, "");
    copy_text(schemaVersion, schemaVersionLen, "");
    if (seq) *seq = 0;
    if (!payload || !payload[0]) return;

    cJSON *root = cJSON_Parse(payload);
    if (!root) return;

    cJSON *device_item = cJSON_GetObjectItem(root, "deviceId");
    if (device_item && cJSON_IsString(device_item) && device_item->valuestring) {
        copy_text(deviceId, deviceIdLen, device_item->valuestring);
    }

    cJSON *gateway_item = cJSON_GetObjectItem(root, "gatewayId");
    if (gateway_item && cJSON_IsString(gateway_item) && gateway_item->valuestring) {
        copy_text(gatewayId, gatewayIdLen, gateway_item->valuestring);
    }

    cJSON *seq_item = cJSON_GetObjectItem(root, "seq");
    if (seq && seq_item && cJSON_IsNumber(seq_item)) {
        *seq = (long long)seq_item->valuedouble;
    }

    cJSON *schema_item = cJSON_GetObjectItem(root, "schemaVersion");
    if (schema_item && cJSON_IsString(schema_item) && schema_item->valuestring) {
        copy_text(schemaVersion, schemaVersionLen, schema_item->valuestring);
    }

    cJSON_Delete(root);
}

static int backfill_upload_metadata(void)
{
    const char *select_sql =
        "SELECT id, payload FROM upload_records "
        "WHERE payload <> '' AND ((gatewayId IS NULL OR gatewayId = '') OR seq = 0 OR (schemaVersion IS NULL OR schemaVersion = ''));";
    const char *update_sql =
        "UPDATE upload_records SET gatewayId=?, seq=?, schemaVersion=? WHERE id=?;";
    sqlite3_stmt *select_stmt = NULL;
    sqlite3_stmt *update_stmt = NULL;

    if (sqlite3_prepare_v2(db, select_sql, -1, &select_stmt, NULL) != SQLITE_OK) {
        log_message("Failed to prepare upload metadata backfill select: %s", sqlite3_errmsg(db));
        return -1;
    }
    if (sqlite3_prepare_v2(db, update_sql, -1, &update_stmt, NULL) != SQLITE_OK) {
        log_message("Failed to prepare upload metadata backfill update: %s", sqlite3_errmsg(db));
        sqlite3_finalize(select_stmt);
        return -1;
    }

    while (sqlite3_step(select_stmt) == SQLITE_ROW) {
        long long id = sqlite3_column_int64(select_stmt, 0);
        const char *payload = (const char *)(sqlite3_column_text(select_stmt, 1) ? sqlite3_column_text(select_stmt, 1) : (const unsigned char *)"");
        char deviceId[128];
        char gatewayId[128];
        char schemaVersion[32];
        long long seq = 0;
        extract_upload_metadata(payload, deviceId, sizeof(deviceId), gatewayId, sizeof(gatewayId),
                                &seq, schemaVersion, sizeof(schemaVersion));
        if (!gatewayId[0] && seq == 0 && !schemaVersion[0]) continue;

        sqlite3_reset(update_stmt);
        sqlite3_clear_bindings(update_stmt);
        sqlite3_bind_text(update_stmt, 1, gatewayId, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(update_stmt, 2, seq);
        sqlite3_bind_text(update_stmt, 3, schemaVersion, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(update_stmt, 4, id);
        if (sqlite3_step(update_stmt) != SQLITE_DONE) {
            log_message("Failed to backfill upload metadata: %s", sqlite3_errmsg(db));
        }
    }

    sqlite3_finalize(update_stmt);
    sqlite3_finalize(select_stmt);
    return 0;
}

int db_init(const char *path)
{
    const char *events_sql =
        "CREATE TABLE IF NOT EXISTS device_events ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "deviceCode INTEGER,"
        "inspectionNo TEXT,"
        "snCode TEXT,"
        "status TEXT,"
        "result TEXT,"
        "product INTEGER,"
        "statusByte INTEGER,"
        "timestamp TEXT,"
        "remoteAddr TEXT,"
        "rawHex TEXT,"
        "uploadStatus TEXT,"
        "retryCount INTEGER,"
        "lastError TEXT"
        ");";
    const char *metadata_sql =
        "CREATE TABLE IF NOT EXISTS device_metadata ("
        "deviceCode INTEGER PRIMARY KEY,"
        "deviceId TEXT,"
        "deviceType TEXT,"
        "bindIp TEXT,"
        "inspectionNo TEXT,"
        "snCode TEXT,"
        "enabled INTEGER DEFAULT 1,"
        "last_sn INTEGER,"
        "last_seen_at TEXT,"
        "updated_at TEXT"
        ");";
    const char *measure_fields_sql =
        "CREATE TABLE IF NOT EXISTS device_measure_fields ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "deviceId TEXT NOT NULL,"
        "fieldKey TEXT NOT NULL,"
        "displayName TEXT,"
        "unit TEXT,"
        "valueType TEXT DEFAULT 'number',"
        "sortOrder INTEGER DEFAULT 0,"
        "enabled INTEGER DEFAULT 1,"
        "updated_at TEXT"
        ");";
    const char *upload_records_sql =
        "CREATE TABLE IF NOT EXISTS upload_records ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "deviceCode INTEGER,"
        "deviceId TEXT,"
        "gatewayId TEXT,"
        "seq INTEGER DEFAULT 0,"
        "inspectionNo TEXT,"
        "snCode TEXT,"
        "payload TEXT,"
        "schemaVersion TEXT,"
        "status TEXT,"
        "uploadSource TEXT,"
        "retryCount INTEGER,"
        "httpStatus INTEGER,"
        "responseBody TEXT,"
        "lastError TEXT,"
        "createdAt TEXT,"
        "updatedAt TEXT"
        ");";
    const char *pending_queue_sql =
        "CREATE TABLE IF NOT EXISTS upload_queue_persist ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "uploadRecordId INTEGER,"
        "deviceCode INTEGER,"
        "inspectionNo TEXT,"
        "snCode TEXT,"
        "payload TEXT,"
        "retryCount INTEGER,"
        "lastSendAt TEXT,"
        "createdAt TEXT"
        ");";
    const char *upload_seq_state_sql =
        "CREATE TABLE IF NOT EXISTS upload_seq_state ("
        "deviceId TEXT PRIMARY KEY,"
        "lastSeq INTEGER NOT NULL,"
        "updatedAt TEXT"
        ");";
    const char *auth_admin_sql =
        "CREATE TABLE IF NOT EXISTS auth_admin ("
        "username TEXT PRIMARY KEY,"
        "passwordHash TEXT NOT NULL,"
        "passwordSalt TEXT NOT NULL,"
        "createdAt TEXT,"
        "updatedAt TEXT"
        ");";
    const char *auth_session_sql =
        "CREATE TABLE IF NOT EXISTS auth_session ("
        "username TEXT PRIMARY KEY,"
        "token TEXT NOT NULL,"
        "createdAt TEXT,"
        "updatedAt TEXT,"
        "expiresAt TEXT"
        ");";

    int rc = sqlite3_open(path, &db);
    if (rc != SQLITE_OK) {
        log_message("Failed to open DB %s: %s", path, sqlite3_errmsg(db));
        sqlite3_close(db);
        db = NULL;
        return -1;
    }

    sqlite3_busy_timeout(db, 5000);
    execute_sql("PRAGMA journal_mode=WAL;");
    execute_sql("PRAGMA synchronous=NORMAL;");
    execute_sql("PRAGMA foreign_keys=ON;");

    if (execute_sql(events_sql) != 0 ||
        execute_sql(metadata_sql) != 0 ||
        execute_sql(measure_fields_sql) != 0 ||
        execute_sql(upload_records_sql) != 0 ||
        execute_sql(pending_queue_sql) != 0 ||
        execute_sql(upload_seq_state_sql) != 0 ||
        execute_sql(auth_admin_sql) != 0 ||
        execute_sql(auth_session_sql) != 0) {
        sqlite3_close(db);
        db = NULL;
        return -1;
    }
    if (migrate_schema() != 0) {
        sqlite3_close(db);
        db = NULL;
        return -1;
    }
    if (backfill_upload_metadata() != 0) {
        sqlite3_close(db);
        db = NULL;
        return -1;
    }
    return 0;
}

void db_insert_event(int deviceCode, const char *inspectionNo, const char *snCode, const char *status,
                     const char *result, int product, int statusByte, const char *timestamp,
                     const char *remoteAddr, const char *rawHex, const char *uploadStatus, int retryCount,
                     const char *lastError)
{
    if (!db) return;
    const char *insert_sql =
        "INSERT INTO device_events(deviceCode,inspectionNo,snCode,status,result,product,statusByte,timestamp,remoteAddr,rawHex,uploadStatus,retryCount,lastError) "
        "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?);";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, insert_sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int(stmt, 1, deviceCode);
        sqlite3_bind_text(stmt, 2, inspectionNo ? inspectionNo : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, snCode ? snCode : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, status ? status : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, result ? result : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 6, product);
        sqlite3_bind_int(stmt, 7, statusByte);
        sqlite3_bind_text(stmt, 8, timestamp ? timestamp : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 9, remoteAddr ? remoteAddr : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 10, rawHex ? rawHex : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 11, uploadStatus ? uploadStatus : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 12, retryCount);
        sqlite3_bind_text(stmt, 13, lastError ? lastError : "", -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            log_message("DB insert failed: %s", sqlite3_errmsg(db));
        }
    } else {
        log_message("Failed to prepare insert statement: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
}

int db_update_device_metadata(int deviceCode, const char *inspectionNo, const char *snCode)
{
    if (!db) return -1;
    const char *sql =
        "INSERT INTO device_metadata(deviceCode,inspectionNo,snCode,enabled,last_sn,updated_at) VALUES(?,?,?,?,?,?) "
        "ON CONFLICT(deviceCode) DO UPDATE SET "
        "inspectionNo=excluded.inspectionNo, snCode=excluded.snCode, updated_at=excluded.updated_at;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        char timestr[64];
        local_now_iso(timestr, sizeof(timestr));
        sqlite3_bind_int(stmt, 1, deviceCode);
        sqlite3_bind_text(stmt, 2, inspectionNo ? inspectionNo : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, snCode ? snCode : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 4, 1);
        sqlite3_bind_int(stmt, 5, 0);
        sqlite3_bind_text(stmt, 6, timestr, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            log_message("DB metadata update failed: %s", sqlite3_errmsg(db));
            sqlite3_finalize(stmt);
            pthread_mutex_unlock(&db_mutex);
            return -1;
        }
    } else {
        log_message("Failed to prepare metadata statement: %s", sqlite3_errmsg(db));
        pthread_mutex_unlock(&db_mutex);
        return -1;
    }
    sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return 0;
}

int db_upsert_device_config(int deviceCode, const char *deviceId, const char *deviceType,
                            const char *bindIp, int enabled, const char *lastSeenAt)
{
    if (!db || deviceCode < 0) return -1;
    char normalized_bind_ip[64];
    normalize_bind_ip(bindIp, normalized_bind_ip, sizeof(normalized_bind_ip));
    const char *sql =
        "INSERT INTO device_metadata(deviceCode,deviceId,deviceType,bindIp,enabled,last_seen_at,last_sn,updated_at) "
        "VALUES(?,?,?,?,?,?,?,?) "
        "ON CONFLICT(deviceCode) DO UPDATE SET "
        "deviceId=CASE WHEN excluded.deviceId <> '' THEN excluded.deviceId ELSE device_metadata.deviceId END, "
        "deviceType=CASE WHEN excluded.deviceType <> '' THEN excluded.deviceType ELSE device_metadata.deviceType END, "
        "bindIp=CASE WHEN excluded.bindIp <> '' THEN excluded.bindIp ELSE device_metadata.bindIp END, "
        "enabled=excluded.enabled, "
        "last_seen_at=CASE WHEN excluded.last_seen_at <> '' THEN excluded.last_seen_at ELSE device_metadata.last_seen_at END, "
        "updated_at=excluded.updated_at;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        char timestr[64];
        local_now_iso(timestr, sizeof(timestr));
        if (deviceId && deviceId[0]) {
            sqlite3_stmt *cleanup_stmt = NULL;
            const char *cleanup_sql =
                "UPDATE device_metadata SET deviceId='', updated_at=? WHERE deviceCode<>? AND deviceId=?;";
            if (sqlite3_prepare_v2(db, cleanup_sql, -1, &cleanup_stmt, NULL) == SQLITE_OK) {
                sqlite3_bind_text(cleanup_stmt, 1, timestr, -1, SQLITE_TRANSIENT);
                sqlite3_bind_int(cleanup_stmt, 2, deviceCode);
                sqlite3_bind_text(cleanup_stmt, 3, deviceId, -1, SQLITE_TRANSIENT);
                if (sqlite3_step(cleanup_stmt) != SQLITE_DONE) {
                    log_message("DB cleanup duplicate deviceId failed: %s", sqlite3_errmsg(db));
                }
            } else {
                log_message("Failed to prepare duplicate deviceId cleanup: %s", sqlite3_errmsg(db));
            }
            if (cleanup_stmt) sqlite3_finalize(cleanup_stmt);
        }
        if (normalized_bind_ip[0]) {
            sqlite3_stmt *cleanup_stmt = NULL;
            const char *cleanup_sql =
                "UPDATE device_metadata SET bindIp='', updated_at=? WHERE deviceCode<>? AND bindIp=?;";
            if (sqlite3_prepare_v2(db, cleanup_sql, -1, &cleanup_stmt, NULL) == SQLITE_OK) {
                sqlite3_bind_text(cleanup_stmt, 1, timestr, -1, SQLITE_TRANSIENT);
                sqlite3_bind_int(cleanup_stmt, 2, deviceCode);
                sqlite3_bind_text(cleanup_stmt, 3, normalized_bind_ip, -1, SQLITE_TRANSIENT);
                if (sqlite3_step(cleanup_stmt) != SQLITE_DONE) {
                    log_message("DB cleanup duplicate bindIp failed: %s", sqlite3_errmsg(db));
                }
            } else {
                log_message("Failed to prepare duplicate bindIp cleanup: %s", sqlite3_errmsg(db));
            }
            if (cleanup_stmt) sqlite3_finalize(cleanup_stmt);
        }
        sqlite3_bind_int(stmt, 1, deviceCode);
        sqlite3_bind_text(stmt, 2, deviceId ? deviceId : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, deviceType ? deviceType : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, normalized_bind_ip, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 5, enabled ? 1 : 0);
        sqlite3_bind_text(stmt, 6, lastSeenAt ? lastSeenAt : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 7, 0);
        sqlite3_bind_text(stmt, 8, timestr, -1, SQLITE_TRANSIENT);
        rc = (sqlite3_step(stmt) == SQLITE_DONE) ? 0 : -1;
        if (rc != 0) log_message("DB upsert device config failed: %s", sqlite3_errmsg(db));
    } else {
        log_message("Failed to prepare device config upsert: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

int db_get_device_metadata(int deviceCode, DeviceMetadataRecord *out)
{
    if (!db || !out || deviceCode < 0) return -1;
    const char *sql =
        "SELECT deviceCode, deviceId, deviceType, bindIp, inspectionNo, snCode, enabled, last_sn, last_seen_at, updated_at "
        "FROM device_metadata WHERE deviceCode = ?;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int rc = -1;
    memset(out, 0, sizeof(*out));
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int(stmt, 1, deviceCode);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            out->deviceCode = sqlite3_column_int(stmt, 0);
            copy_text(out->deviceId, sizeof(out->deviceId), (const char *)sqlite3_column_text(stmt, 1));
            copy_text(out->deviceType, sizeof(out->deviceType), (const char *)sqlite3_column_text(stmt, 2));
            normalize_bind_ip((const char *)sqlite3_column_text(stmt, 3), out->bindIp, sizeof(out->bindIp));
            copy_text(out->inspectionNo, sizeof(out->inspectionNo), (const char *)sqlite3_column_text(stmt, 4));
            copy_text(out->snCode, sizeof(out->snCode), (const char *)sqlite3_column_text(stmt, 5));
            out->enabled = sqlite3_column_int(stmt, 6);
            out->lastSn = (uint32_t)sqlite3_column_int(stmt, 7);
            copy_text(out->lastSeenAt, sizeof(out->lastSeenAt), (const char *)sqlite3_column_text(stmt, 8));
            copy_text(out->updatedAt, sizeof(out->updatedAt), (const char *)sqlite3_column_text(stmt, 9));
            rc = 0;
        }
    } else {
        log_message("Failed to prepare device metadata query: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

int db_get_device_metadata_by_device_id(const char *deviceId, DeviceMetadataRecord *out)
{
    if (!db || !out || !deviceId || !deviceId[0]) return -1;
    const char *sql =
        "SELECT deviceCode, deviceId, deviceType, bindIp, inspectionNo, snCode, enabled, last_sn, last_seen_at, updated_at "
        "FROM device_metadata WHERE deviceId = ? AND enabled = 1 ORDER BY updated_at DESC, deviceCode ASC LIMIT 1;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int rc = -1;
    memset(out, 0, sizeof(*out));
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, deviceId, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            out->deviceCode = sqlite3_column_int(stmt, 0);
            copy_text(out->deviceId, sizeof(out->deviceId), (const char *)sqlite3_column_text(stmt, 1));
            copy_text(out->deviceType, sizeof(out->deviceType), (const char *)sqlite3_column_text(stmt, 2));
            normalize_bind_ip((const char *)sqlite3_column_text(stmt, 3), out->bindIp, sizeof(out->bindIp));
            copy_text(out->inspectionNo, sizeof(out->inspectionNo), (const char *)sqlite3_column_text(stmt, 4));
            copy_text(out->snCode, sizeof(out->snCode), (const char *)sqlite3_column_text(stmt, 5));
            out->enabled = sqlite3_column_int(stmt, 6);
            out->lastSn = (uint32_t)sqlite3_column_int(stmt, 7);
            copy_text(out->lastSeenAt, sizeof(out->lastSeenAt), (const char *)sqlite3_column_text(stmt, 8));
            copy_text(out->updatedAt, sizeof(out->updatedAt), (const char *)sqlite3_column_text(stmt, 9));
            rc = 0;
        }
    } else {
        log_message("Failed to prepare device metadata deviceId query: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

int db_get_device_metadata_by_bind_ip(const char *bindIp, DeviceMetadataRecord *out)
{
    if (!db || !out || !bindIp || !bindIp[0]) return -1;
    char normalized_bind_ip[64];
    normalize_bind_ip(bindIp, normalized_bind_ip, sizeof(normalized_bind_ip));
    if (!normalized_bind_ip[0]) return -1;
    const char *sql =
        "SELECT deviceCode, deviceId, deviceType, bindIp, inspectionNo, snCode, enabled, last_sn, last_seen_at, updated_at "
        "FROM device_metadata WHERE bindIp = ? AND enabled = 1 ORDER BY updated_at DESC, deviceCode ASC LIMIT 1;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int rc = -1;
    memset(out, 0, sizeof(*out));
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, normalized_bind_ip, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            out->deviceCode = sqlite3_column_int(stmt, 0);
            copy_text(out->deviceId, sizeof(out->deviceId), (const char *)sqlite3_column_text(stmt, 1));
            copy_text(out->deviceType, sizeof(out->deviceType), (const char *)sqlite3_column_text(stmt, 2));
            normalize_bind_ip((const char *)sqlite3_column_text(stmt, 3), out->bindIp, sizeof(out->bindIp));
            copy_text(out->inspectionNo, sizeof(out->inspectionNo), (const char *)sqlite3_column_text(stmt, 4));
            copy_text(out->snCode, sizeof(out->snCode), (const char *)sqlite3_column_text(stmt, 5));
            out->enabled = sqlite3_column_int(stmt, 6);
            out->lastSn = (uint32_t)sqlite3_column_int(stmt, 7);
            copy_text(out->lastSeenAt, sizeof(out->lastSeenAt), (const char *)sqlite3_column_text(stmt, 8));
            copy_text(out->updatedAt, sizeof(out->updatedAt), (const char *)sqlite3_column_text(stmt, 9));
            rc = 0;
        }
    } else {
        log_message("Failed to prepare device metadata bindIp query: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

int db_auth_is_initialized(void)
{
    if (!db) return -1;
    const char *sql = "SELECT 1 FROM auth_admin WHERE username = 'admin' LIMIT 1;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int initialized = 0;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        initialized = (sqlite3_step(stmt) == SQLITE_ROW) ? 1 : 0;
    } else {
        log_message("Failed to prepare auth_admin initialized query: %s", sqlite3_errmsg(db));
        initialized = -1;
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return initialized;
}

void db_set_auth_token_ttl_seconds(int ttlSeconds)
{
    auth_token_ttl_seconds = ttlSeconds > 0 ? ttlSeconds : 28800;
}

void db_set_retention_days(int deviceEventsRetainDays, int uploadRecordsRetainDays)
{
    device_events_retain_days = deviceEventsRetainDays > 0 ? deviceEventsRetainDays : 0;
    upload_records_retain_days = uploadRecordsRetainDays > 0 ? uploadRecordsRetainDays : 0;
}

int db_apply_retention_cleanup(void)
{
    if (!db) return -1;

    const char *device_events_sql =
        "DELETE FROM device_events "
        "WHERE timestamp IS NOT NULL AND timestamp <> '' AND julianday(timestamp) <= julianday(?);";
    const char *upload_records_sql =
        "DELETE FROM upload_records "
        "WHERE createdAt IS NOT NULL AND createdAt <> '' AND julianday(createdAt) <= julianday(?) "
        "AND id NOT IN (SELECT uploadRecordId FROM upload_queue_persist WHERE uploadRecordId IS NOT NULL);";

    pthread_mutex_lock(&db_mutex);
    int rc = 0;
    if (cleanup_table_retention_locked("device_events", device_events_retain_days, device_events_sql) != 0) {
        rc = -1;
    }
    if (cleanup_table_retention_locked("upload_records", upload_records_retain_days, upload_records_sql) != 0) {
        rc = -1;
    }
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

int db_auth_bootstrap_admin(const char *username, const char *passwordHash, const char *passwordSalt)
{
    if (!db || !username || !passwordHash || !passwordSalt) return -1;
    pthread_mutex_lock(&db_mutex);

    sqlite3_stmt *check_stmt = NULL;
    const char *check_sql = "SELECT 1 FROM auth_admin WHERE username = ? LIMIT 1;";
    int rc = -1;
    if (sqlite3_prepare_v2(db, check_sql, -1, &check_stmt, NULL) != SQLITE_OK) {
        log_message("Failed to prepare auth bootstrap check: %s", sqlite3_errmsg(db));
        pthread_mutex_unlock(&db_mutex);
        return -1;
    }
    sqlite3_bind_text(check_stmt, 1, username, -1, SQLITE_TRANSIENT);
    if (sqlite3_step(check_stmt) == SQLITE_ROW) {
        sqlite3_finalize(check_stmt);
        pthread_mutex_unlock(&db_mutex);
        return 1;
    }
    sqlite3_finalize(check_stmt);

    const char *insert_sql =
        "INSERT INTO auth_admin(username, passwordHash, passwordSalt, createdAt, updatedAt) "
        "VALUES(?,?,?,?,?);";
    sqlite3_stmt *insert_stmt = NULL;
    if (sqlite3_prepare_v2(db, insert_sql, -1, &insert_stmt, NULL) == SQLITE_OK) {
        char timestr[64];
        local_now_iso(timestr, sizeof(timestr));
        sqlite3_bind_text(insert_stmt, 1, username, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(insert_stmt, 2, passwordHash, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(insert_stmt, 3, passwordSalt, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(insert_stmt, 4, timestr, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(insert_stmt, 5, timestr, -1, SQLITE_TRANSIENT);
        rc = (sqlite3_step(insert_stmt) == SQLITE_DONE) ? 0 : -1;
        if (rc != 0) {
            log_message("Failed to insert auth admin: %s", sqlite3_errmsg(db));
        }
    } else {
        log_message("Failed to prepare auth bootstrap insert: %s", sqlite3_errmsg(db));
    }
    if (insert_stmt) sqlite3_finalize(insert_stmt);
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

int db_auth_get_admin_credentials(char *username, size_t usernameLen,
                                  char *passwordHash, size_t passwordHashLen,
                                  char *passwordSalt, size_t passwordSaltLen)
{
    if (!db || !username || !passwordHash || !passwordSalt) return -1;
    const char *sql =
        "SELECT username, passwordHash, passwordSalt "
        "FROM auth_admin WHERE username = 'admin' LIMIT 1;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            copy_text(username, usernameLen, (const char *)sqlite3_column_text(stmt, 0));
            copy_text(passwordHash, passwordHashLen, (const char *)sqlite3_column_text(stmt, 1));
            copy_text(passwordSalt, passwordSaltLen, (const char *)sqlite3_column_text(stmt, 2));
            rc = 0;
        }
    } else {
        log_message("Failed to prepare auth_admin credential query: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

int db_auth_update_admin_password(const char *username, const char *passwordHash, const char *passwordSalt)
{
    if (!db || !username || !passwordHash || !passwordSalt) return -1;
    const char *sql =
        "UPDATE auth_admin SET passwordHash = ?, passwordSalt = ?, updatedAt = ? "
        "WHERE username = ?;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        char timestr[64];
        local_now_iso(timestr, sizeof(timestr));
        sqlite3_bind_text(stmt, 1, passwordHash, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, passwordSalt, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, timestr, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, username, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) == SQLITE_DONE) {
            rc = sqlite3_changes(db) > 0 ? 0 : 1;
        } else {
            log_message("Failed to update auth admin password: %s", sqlite3_errmsg(db));
        }
    } else {
        log_message("Failed to prepare auth admin password update: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

int db_auth_replace_session(const char *username, const char *token)
{
    if (!db || !username || !token) return -1;
    pthread_mutex_lock(&db_mutex);

    if (execute_sql("DELETE FROM auth_session;") != 0) {
        pthread_mutex_unlock(&db_mutex);
        return -1;
    }

    const char *insert_sql =
        "INSERT INTO auth_session(username, token, createdAt, updatedAt, expiresAt) VALUES(?,?,?,?,?);";
    sqlite3_stmt *stmt = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(db, insert_sql, -1, &stmt, NULL) == SQLITE_OK) {
        char timestr[64];
        char expires_at[64];
        time_t now = time(NULL);
        local_now_iso(timestr, sizeof(timestr));
        local_plus_seconds_iso(now, auth_token_ttl_seconds, expires_at, sizeof(expires_at));
        sqlite3_bind_text(stmt, 1, username, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, token, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, timestr, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, timestr, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, expires_at, -1, SQLITE_TRANSIENT);
        rc = (sqlite3_step(stmt) == SQLITE_DONE) ? 0 : -1;
        if (rc != 0) {
            log_message("Failed to replace auth session: %s", sqlite3_errmsg(db));
        }
    } else {
        log_message("Failed to prepare auth session insert: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

int db_auth_get_session(char *username, size_t usernameLen, char *token, size_t tokenLen)
{
    if (!db || !username || !token) return -1;
    const char *sql = "SELECT username, token FROM auth_session LIMIT 1;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int rc = 1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            copy_text(username, usernameLen, (const char *)sqlite3_column_text(stmt, 0));
            copy_text(token, tokenLen, (const char *)sqlite3_column_text(stmt, 1));
            rc = 0;
        }
    } else {
        log_message("Failed to prepare auth session query: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

static int db_auth_delete_expired_sessions_locked(void)
{
    char now_iso[64];
    local_now_iso(now_iso, sizeof(now_iso));
    const char *sql =
        "DELETE FROM auth_session "
        "WHERE expiresAt IS NULL OR expiresAt = '' OR julianday(expiresAt) <= julianday(?);";
    sqlite3_stmt *stmt = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, now_iso, -1, SQLITE_TRANSIENT);
        rc = (sqlite3_step(stmt) == SQLITE_DONE) ? 0 : -1;
        if (rc != 0) {
            log_message("Failed to delete expired auth sessions: %s", sqlite3_errmsg(db));
        }
    } else {
        log_message("Failed to prepare expired auth session delete: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    return rc;
}

int db_auth_validate_token(const char *token)
{
    if (!db || !token || token[0] == '\0') return 0;
    const char *sql =
        "SELECT 1 FROM auth_session "
        "WHERE token = ? AND julianday(expiresAt) > julianday(?) LIMIT 1;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int valid = 0;
    char now_iso[64];
    local_now_iso(now_iso, sizeof(now_iso));
    if (db_auth_delete_expired_sessions_locked() != 0) {
        valid = -1;
    } else if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, token, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, now_iso, -1, SQLITE_TRANSIENT);
        valid = (sqlite3_step(stmt) == SQLITE_ROW) ? 1 : 0;
    } else {
        log_message("Failed to prepare auth token query: %s", sqlite3_errmsg(db));
        valid = -1;
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return valid;
}

int db_auth_delete_session(void)
{
    if (!db) return -1;
    pthread_mutex_lock(&db_mutex);
    int rc = execute_sql("DELETE FROM auth_session;");
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

int db_generate_random_hex(int numBytes, char *out, size_t outLen)
{
    if (!db || !out || outLen == 0 || numBytes <= 0) return -1;
    if (outLen <= (size_t)(numBytes * 2)) return -1;

    const char *sql = "SELECT lower(hex(randomblob(?)));";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int rc = -1;
    out[0] = '\0';
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int(stmt, 1, numBytes);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            copy_text(out, outLen, (const char *)sqlite3_column_text(stmt, 0));
            rc = 0;
        }
    } else {
        log_message("Failed to prepare random hex query: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

int db_store_last_sn(int deviceCode, uint32_t sn)
{
    if (!db) return -1;
    const char *sql =
        "INSERT INTO device_metadata(deviceCode,last_sn,updated_at) VALUES(?,?,?) "
        "ON CONFLICT(deviceCode) DO UPDATE SET last_sn=excluded.last_sn, updated_at=excluded.updated_at;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        char timestr[64];
        local_now_iso(timestr, sizeof(timestr));
        sqlite3_bind_int(stmt, 1, deviceCode);
        sqlite3_bind_int(stmt, 2, (int)sn);
        sqlite3_bind_text(stmt, 3, timestr, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            log_message("DB last_sn update failed: %s", sqlite3_errmsg(db));
            sqlite3_finalize(stmt);
            pthread_mutex_unlock(&db_mutex);
            return -1;
        }
    } else {
        log_message("Failed to prepare last_sn statement: %s", sqlite3_errmsg(db));
        pthread_mutex_unlock(&db_mutex);
        return -1;
    }
    sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return 0;
}

int db_load_last_sn(int deviceCode, uint32_t *out_sn)
{
    if (!db || !out_sn) return -1;
    const char *sql = "SELECT last_sn FROM device_metadata WHERE deviceCode = ?;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        log_message("Failed to prepare load last_sn: %s", sqlite3_errmsg(db));
        pthread_mutex_unlock(&db_mutex);
        return -1;
    }
    sqlite3_bind_int(stmt, 1, deviceCode);
    int result = sqlite3_step(stmt);
    if (result == SQLITE_ROW) {
        *out_sn = (uint32_t)sqlite3_column_int(stmt, 0);
        sqlite3_finalize(stmt);
        pthread_mutex_unlock(&db_mutex);
        return 0;
    }
    sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return -1;
}

long long db_next_upload_seq(const char *deviceId)
{
    if (!db || !deviceId || !deviceId[0]) return -1;

    const char *begin_sql = "BEGIN IMMEDIATE;";
    const char *select_sql = "SELECT lastSeq FROM upload_seq_state WHERE deviceId = ?;";
    const char *bootstrap_sql = "SELECT COALESCE(MAX(seq), 0) FROM upload_records WHERE deviceId = ?;";
    const char *insert_sql = "INSERT INTO upload_seq_state(deviceId, lastSeq, updatedAt) VALUES(?,?,?);";
    const char *update_sql = "UPDATE upload_seq_state SET lastSeq = ?, updatedAt = ? WHERE deviceId = ?;";
    const char *commit_sql = "COMMIT;";
    const char *rollback_sql = "ROLLBACK;";

    pthread_mutex_lock(&db_mutex);

    if (sqlite3_exec(db, begin_sql, NULL, NULL, NULL) != SQLITE_OK) {
        log_message("Failed to begin upload seq transaction: %s", sqlite3_errmsg(db));
        pthread_mutex_unlock(&db_mutex);
        return -1;
    }

    sqlite3_stmt *select_stmt = NULL;
    sqlite3_stmt *bootstrap_stmt = NULL;
    sqlite3_stmt *write_stmt = NULL;
    long long next_seq = 1;
    int ok = 0;
    int has_state_row = 0;

    if (sqlite3_prepare_v2(db, select_sql, -1, &select_stmt, NULL) != SQLITE_OK) {
        log_message("Failed to prepare upload seq select: %s", sqlite3_errmsg(db));
        goto done;
    }
    sqlite3_bind_text(select_stmt, 1, deviceId, -1, SQLITE_TRANSIENT);
    if (sqlite3_step(select_stmt) == SQLITE_ROW) {
        has_state_row = 1;
        next_seq = sqlite3_column_int64(select_stmt, 0) + 1;
    }
    sqlite3_finalize(select_stmt);
    select_stmt = NULL;

    if (!has_state_row) {
        if (sqlite3_prepare_v2(db, bootstrap_sql, -1, &bootstrap_stmt, NULL) != SQLITE_OK) {
            log_message("Failed to prepare upload seq bootstrap query: %s", sqlite3_errmsg(db));
            goto done;
        }
        sqlite3_bind_text(bootstrap_stmt, 1, deviceId, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(bootstrap_stmt) == SQLITE_ROW) {
            next_seq = sqlite3_column_int64(bootstrap_stmt, 0) + 1;
            if (next_seq <= 0) next_seq = 1;
        }
        sqlite3_finalize(bootstrap_stmt);
        bootstrap_stmt = NULL;
    }

    char timestr[64];
    local_now_iso(timestr, sizeof(timestr));

    if (!has_state_row) {
        if (sqlite3_prepare_v2(db, insert_sql, -1, &write_stmt, NULL) != SQLITE_OK) {
            log_message("Failed to prepare upload seq insert: %s", sqlite3_errmsg(db));
            goto done;
        }
        sqlite3_bind_text(write_stmt, 1, deviceId, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(write_stmt, 2, next_seq);
        sqlite3_bind_text(write_stmt, 3, timestr, -1, SQLITE_TRANSIENT);
    } else {
        if (sqlite3_prepare_v2(db, update_sql, -1, &write_stmt, NULL) != SQLITE_OK) {
            log_message("Failed to prepare upload seq update: %s", sqlite3_errmsg(db));
            goto done;
        }
        sqlite3_bind_int64(write_stmt, 1, next_seq);
        sqlite3_bind_text(write_stmt, 2, timestr, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(write_stmt, 3, deviceId, -1, SQLITE_TRANSIENT);
    }

    if (sqlite3_step(write_stmt) != SQLITE_DONE) {
        log_message("Failed to write upload seq state: %s", sqlite3_errmsg(db));
        goto done;
    }
    ok = 1;

done:
    if (select_stmt) sqlite3_finalize(select_stmt);
    if (bootstrap_stmt) sqlite3_finalize(bootstrap_stmt);
    if (write_stmt) sqlite3_finalize(write_stmt);
    if (ok) {
        if (sqlite3_exec(db, commit_sql, NULL, NULL, NULL) != SQLITE_OK) {
            log_message("Failed to commit upload seq transaction: %s", sqlite3_errmsg(db));
            sqlite3_exec(db, rollback_sql, NULL, NULL, NULL);
            next_seq = -1;
        }
    } else {
        sqlite3_exec(db, rollback_sql, NULL, NULL, NULL);
        next_seq = -1;
    }

    pthread_mutex_unlock(&db_mutex);
    return next_seq;
}

long long db_insert_upload_record(int deviceCode, const char *deviceId, const char *inspectionNo,
                                  const char *snCode, const char *payload, const char *status,
                                  int retryCount, const char *lastError, const char *uploadSource)
{
    if (!db) return -1;
    const char *sql =
        "INSERT INTO upload_records(deviceCode,deviceId,gatewayId,seq,inspectionNo,snCode,payload,schemaVersion,status,uploadSource,retryCount,httpStatus,responseBody,lastError,createdAt,updatedAt) "
        "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?);";
    char payloadDeviceId[128];
    char gatewayId[128];
    char schemaVersion[32];
    long long seq = 0;
    extract_upload_metadata(payload, payloadDeviceId, sizeof(payloadDeviceId),
                            gatewayId, sizeof(gatewayId), &seq, schemaVersion, sizeof(schemaVersion));
    const char *recordDeviceId = (deviceId && deviceId[0]) ? deviceId : payloadDeviceId;

    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    long long row_id = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        char timestr[64];
        local_now_iso(timestr, sizeof(timestr));
        sqlite3_bind_int(stmt, 1, deviceCode);
        sqlite3_bind_text(stmt, 2, recordDeviceId ? recordDeviceId : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, gatewayId, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 4, seq);
        sqlite3_bind_text(stmt, 5, inspectionNo ? inspectionNo : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 6, snCode ? snCode : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 7, payload ? payload : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 8, schemaVersion, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 9, status ? status : "pending", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 10, uploadSource ? uploadSource : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 11, retryCount);
        sqlite3_bind_int(stmt, 12, 0);
        sqlite3_bind_text(stmt, 13, "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 14, lastError ? lastError : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 15, timestr, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 16, timestr, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) == SQLITE_DONE) {
            row_id = (long long)sqlite3_last_insert_rowid(db);
        } else {
            log_message("DB insert upload_record failed: %s", sqlite3_errmsg(db));
        }
    } else {
        log_message("Failed to prepare upload_record insert: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return row_id;
}

int db_update_upload_record(long long recordId, const char *status, int retryCount,
                            long httpStatus, const char *responseBody, const char *lastError)
{
    if (!db || recordId <= 0) return -1;
    const char *sql =
        "UPDATE upload_records SET status=?, retryCount=?, httpStatus=?, responseBody=?, lastError=?, updatedAt=? "
        "WHERE id=?;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        char timestr[64];
        local_now_iso(timestr, sizeof(timestr));
        sqlite3_bind_text(stmt, 1, status ? status : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 2, retryCount);
        sqlite3_bind_int64(stmt, 3, httpStatus);
        sqlite3_bind_text(stmt, 4, responseBody ? responseBody : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, lastError ? lastError : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 6, timestr, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 7, recordId);
        rc = (sqlite3_step(stmt) == SQLITE_DONE) ? 0 : -1;
        if (rc != 0) log_message("DB update upload_record failed: %s", sqlite3_errmsg(db));
    } else {
        log_message("Failed to prepare upload_record update: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

int db_update_upload_record_source(long long recordId, const char *uploadSource)
{
    if (!db || recordId <= 0) return -1;
    const char *sql = "UPDATE upload_records SET uploadSource=?, updatedAt=? WHERE id=?;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        char timestr[64];
        local_now_iso(timestr, sizeof(timestr));
        sqlite3_bind_text(stmt, 1, uploadSource ? uploadSource : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, timestr, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 3, recordId);
        rc = (sqlite3_step(stmt) == SQLITE_DONE) ? 0 : -1;
        if (rc != 0) log_message("DB update upload_record source failed: %s", sqlite3_errmsg(db));
    } else {
        log_message("Failed to prepare upload_record source update: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

long long db_enqueue_pending_upload(long long uploadRecordId, int deviceCode, const char *inspectionNo,
                                    const char *snCode, const char *payload, int retryCount,
                                    const char *lastSendAt)
{
    if (!db) return -1;
    const char *sql =
        "INSERT INTO upload_queue_persist(uploadRecordId,deviceCode,inspectionNo,snCode,payload,retryCount,lastSendAt,createdAt) "
        "VALUES(?,?,?,?,?,?,?,?);";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    long long row_id = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        char timestr[64];
        local_now_iso(timestr, sizeof(timestr));
        sqlite3_bind_int64(stmt, 1, uploadRecordId);
        sqlite3_bind_int(stmt, 2, deviceCode);
        sqlite3_bind_text(stmt, 3, inspectionNo ? inspectionNo : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, snCode ? snCode : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, payload ? payload : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 6, retryCount);
        sqlite3_bind_text(stmt, 7, lastSendAt ? lastSendAt : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 8, timestr, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) == SQLITE_DONE) {
            row_id = (long long)sqlite3_last_insert_rowid(db);
        } else {
            log_message("DB enqueue pending upload failed: %s", sqlite3_errmsg(db));
        }
    } else {
        log_message("Failed to prepare pending upload insert: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return row_id;
}

int db_update_pending_upload(long long queueId, int retryCount, const char *lastSendAt)
{
    if (!db || queueId <= 0) return -1;
    const char *sql = "UPDATE upload_queue_persist SET retryCount=?, lastSendAt=? WHERE id=?;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int(stmt, 1, retryCount);
        sqlite3_bind_text(stmt, 2, lastSendAt ? lastSendAt : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 3, queueId);
        rc = (sqlite3_step(stmt) == SQLITE_DONE) ? 0 : -1;
    }
    if (rc != 0) log_message("DB update pending upload failed: %s", sqlite3_errmsg(db));
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

int db_delete_pending_upload(long long queueId)
{
    if (!db || queueId <= 0) return -1;
    const char *sql = "DELETE FROM upload_queue_persist WHERE id=?;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, queueId);
        rc = (sqlite3_step(stmt) == SQLITE_DONE) ? 0 : -1;
    }
    if (rc != 0) log_message("DB delete pending upload failed: %s", sqlite3_errmsg(db));
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

int db_load_pending_uploads(PendingUploadRecord *records, int max_records)
{
    if (!db || !records || max_records <= 0) return -1;
    const char *sql =
        "SELECT id, uploadRecordId, deviceCode, inspectionNo, snCode, payload, retryCount, lastSendAt "
        "FROM upload_queue_persist ORDER BY id ASC LIMIT ?;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int count = 0;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int(stmt, 1, max_records);
        while (sqlite3_step(stmt) == SQLITE_ROW && count < max_records) {
            PendingUploadRecord *item = &records[count++];
            memset(item, 0, sizeof(*item));
            item->queue_id = sqlite3_column_int64(stmt, 0);
            item->upload_record_id = sqlite3_column_int64(stmt, 1);
            item->deviceCode = sqlite3_column_int(stmt, 2);
            snprintf(item->inspectionNo, sizeof(item->inspectionNo), "%s", (const char *)(sqlite3_column_text(stmt, 3) ? sqlite3_column_text(stmt, 3) : (const unsigned char *)""));
            snprintf(item->snCode, sizeof(item->snCode), "%s", (const char *)(sqlite3_column_text(stmt, 4) ? sqlite3_column_text(stmt, 4) : (const unsigned char *)""));
            snprintf(item->payload, sizeof(item->payload), "%s", (const char *)(sqlite3_column_text(stmt, 5) ? sqlite3_column_text(stmt, 5) : (const unsigned char *)""));
            item->retryCount = sqlite3_column_int(stmt, 6);
            snprintf(item->lastSendAt, sizeof(item->lastSendAt), "%s", (const char *)(sqlite3_column_text(stmt, 7) ? sqlite3_column_text(stmt, 7) : (const unsigned char *)""));
        }
    } else {
        log_message("Failed to prepare pending upload load: %s", sqlite3_errmsg(db));
        count = -1;
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return count;
}

static char *query_rows_to_json(const char *sql, int limit, int deviceCode, int upload_records_query)
{
    if (!db) return NULL;
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    cJSON *array = cJSON_CreateArray();
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        log_message("Failed to prepare query json: %s", sqlite3_errmsg(db));
        cJSON_Delete(array);
        pthread_mutex_unlock(&db_mutex);
        return NULL;
    }
    sqlite3_bind_int(stmt, 1, deviceCode);
    sqlite3_bind_int(stmt, 2, deviceCode);
    sqlite3_bind_int(stmt, 3, limit);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        cJSON *row = cJSON_CreateObject();
        if (upload_records_query) {
            cJSON_AddNumberToObject(row, "id", sqlite3_column_int64(stmt, 0));
            cJSON_AddNumberToObject(row, "deviceCode", sqlite3_column_int(stmt, 1));
            cJSON_AddStringToObject(row, "deviceId", (const char *)(sqlite3_column_text(stmt, 2) ? sqlite3_column_text(stmt, 2) : (const unsigned char *)""));
            cJSON_AddStringToObject(row, "gatewayId", (const char *)(sqlite3_column_text(stmt, 3) ? sqlite3_column_text(stmt, 3) : (const unsigned char *)""));
            cJSON_AddNumberToObject(row, "seq", sqlite3_column_int64(stmt, 4));
            cJSON_AddStringToObject(row, "inspectionNo", (const char *)(sqlite3_column_text(stmt, 5) ? sqlite3_column_text(stmt, 5) : (const unsigned char *)""));
            cJSON_AddStringToObject(row, "snCode", (const char *)(sqlite3_column_text(stmt, 6) ? sqlite3_column_text(stmt, 6) : (const unsigned char *)""));
            cJSON_AddStringToObject(row, "schemaVersion", (const char *)(sqlite3_column_text(stmt, 7) ? sqlite3_column_text(stmt, 7) : (const unsigned char *)""));
            cJSON_AddStringToObject(row, "status", (const char *)(sqlite3_column_text(stmt, 8) ? sqlite3_column_text(stmt, 8) : (const unsigned char *)""));
            cJSON_AddStringToObject(row, "uploadStatus", (const char *)(sqlite3_column_text(stmt, 8) ? sqlite3_column_text(stmt, 8) : (const unsigned char *)""));
            cJSON_AddStringToObject(row, "uploadSource", (const char *)(sqlite3_column_text(stmt, 9) ? sqlite3_column_text(stmt, 9) : (const unsigned char *)""));
            cJSON_AddNumberToObject(row, "retryCount", sqlite3_column_int(stmt, 10));
            cJSON_AddNumberToObject(row, "httpStatus", sqlite3_column_int(stmt, 11));
            cJSON_AddStringToObject(row, "responseBody", (const char *)(sqlite3_column_text(stmt, 12) ? sqlite3_column_text(stmt, 12) : (const unsigned char *)""));
            cJSON_AddStringToObject(row, "lastError", (const char *)(sqlite3_column_text(stmt, 13) ? sqlite3_column_text(stmt, 13) : (const unsigned char *)""));
            cJSON_AddStringToObject(row, "errorMessage", (const char *)(sqlite3_column_text(stmt, 13) ? sqlite3_column_text(stmt, 13) : (const unsigned char *)""));
            cJSON_AddStringToObject(row, "createdAt", (const char *)(sqlite3_column_text(stmt, 14) ? sqlite3_column_text(stmt, 14) : (const unsigned char *)""));
            cJSON_AddStringToObject(row, "updatedAt", (const char *)(sqlite3_column_text(stmt, 15) ? sqlite3_column_text(stmt, 15) : (const unsigned char *)""));
            cJSON_AddStringToObject(row, "payload", (const char *)(sqlite3_column_text(stmt, 16) ? sqlite3_column_text(stmt, 16) : (const unsigned char *)""));
        } else {
            cJSON_AddNumberToObject(row, "id", sqlite3_column_int64(stmt, 0));
            cJSON_AddNumberToObject(row, "deviceCode", sqlite3_column_int(stmt, 1));
            cJSON_AddStringToObject(row, "inspectionNo", (const char *)(sqlite3_column_text(stmt, 2) ? sqlite3_column_text(stmt, 2) : (const unsigned char *)""));
            cJSON_AddStringToObject(row, "snCode", (const char *)(sqlite3_column_text(stmt, 3) ? sqlite3_column_text(stmt, 3) : (const unsigned char *)""));
            cJSON_AddStringToObject(row, "status", (const char *)(sqlite3_column_text(stmt, 4) ? sqlite3_column_text(stmt, 4) : (const unsigned char *)""));
            cJSON_AddStringToObject(row, "result", (const char *)(sqlite3_column_text(stmt, 5) ? sqlite3_column_text(stmt, 5) : (const unsigned char *)""));
            cJSON_AddNumberToObject(row, "product", sqlite3_column_int(stmt, 6));
            cJSON_AddNumberToObject(row, "statusByte", sqlite3_column_int(stmt, 7));
            cJSON_AddStringToObject(row, "timestamp", (const char *)(sqlite3_column_text(stmt, 8) ? sqlite3_column_text(stmt, 8) : (const unsigned char *)""));
            cJSON_AddStringToObject(row, "remoteAddr", (const char *)(sqlite3_column_text(stmt, 9) ? sqlite3_column_text(stmt, 9) : (const unsigned char *)""));
            cJSON_AddStringToObject(row, "rawHex", (const char *)(sqlite3_column_text(stmt, 10) ? sqlite3_column_text(stmt, 10) : (const unsigned char *)""));
            cJSON_AddStringToObject(row, "uploadStatus", (const char *)(sqlite3_column_text(stmt, 11) ? sqlite3_column_text(stmt, 11) : (const unsigned char *)""));
            cJSON_AddNumberToObject(row, "retryCount", sqlite3_column_int(stmt, 12));
            cJSON_AddStringToObject(row, "lastError", (const char *)(sqlite3_column_text(stmt, 13) ? sqlite3_column_text(stmt, 13) : (const unsigned char *)""));
        }
        cJSON_AddItemToArray(array, row);
    }
    sqlite3_finalize(stmt);
    char *json = cJSON_PrintUnformatted(array);
    cJSON_Delete(array);
    pthread_mutex_unlock(&db_mutex);
    return json;
}

static char *query_upload_records_by_device_id_to_json(int limit, const char *deviceId)
{
    if (!db) return NULL;
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    cJSON *array = cJSON_CreateArray();
    const char *sql =
        "SELECT id, deviceCode, deviceId, gatewayId, seq, inspectionNo, snCode, schemaVersion, status, uploadSource, retryCount, httpStatus, responseBody, lastError, createdAt, updatedAt, payload "
        "FROM upload_records WHERE (? = '' OR deviceId = ?) ORDER BY id DESC LIMIT ?;";
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        log_message("Failed to prepare upload_records deviceId query: %s", sqlite3_errmsg(db));
        cJSON_Delete(array);
        pthread_mutex_unlock(&db_mutex);
        return NULL;
    }
    sqlite3_bind_text(stmt, 1, deviceId ? deviceId : "", -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, deviceId ? deviceId : "", -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 3, limit);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        cJSON *row = cJSON_CreateObject();
        cJSON_AddNumberToObject(row, "id", sqlite3_column_int64(stmt, 0));
        cJSON_AddNumberToObject(row, "deviceCode", sqlite3_column_int(stmt, 1));
        cJSON_AddStringToObject(row, "deviceId", (const char *)(sqlite3_column_text(stmt, 2) ? sqlite3_column_text(stmt, 2) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "gatewayId", (const char *)(sqlite3_column_text(stmt, 3) ? sqlite3_column_text(stmt, 3) : (const unsigned char *)""));
        cJSON_AddNumberToObject(row, "seq", sqlite3_column_int64(stmt, 4));
        cJSON_AddStringToObject(row, "inspectionNo", (const char *)(sqlite3_column_text(stmt, 5) ? sqlite3_column_text(stmt, 5) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "snCode", (const char *)(sqlite3_column_text(stmt, 6) ? sqlite3_column_text(stmt, 6) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "schemaVersion", (const char *)(sqlite3_column_text(stmt, 7) ? sqlite3_column_text(stmt, 7) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "status", (const char *)(sqlite3_column_text(stmt, 8) ? sqlite3_column_text(stmt, 8) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "uploadStatus", (const char *)(sqlite3_column_text(stmt, 8) ? sqlite3_column_text(stmt, 8) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "uploadSource", (const char *)(sqlite3_column_text(stmt, 9) ? sqlite3_column_text(stmt, 9) : (const unsigned char *)""));
        cJSON_AddNumberToObject(row, "retryCount", sqlite3_column_int(stmt, 10));
        cJSON_AddNumberToObject(row, "httpStatus", sqlite3_column_int(stmt, 11));
        cJSON_AddStringToObject(row, "responseBody", (const char *)(sqlite3_column_text(stmt, 12) ? sqlite3_column_text(stmt, 12) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "lastError", (const char *)(sqlite3_column_text(stmt, 13) ? sqlite3_column_text(stmt, 13) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "errorMessage", (const char *)(sqlite3_column_text(stmt, 13) ? sqlite3_column_text(stmt, 13) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "createdAt", (const char *)(sqlite3_column_text(stmt, 14) ? sqlite3_column_text(stmt, 14) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "updatedAt", (const char *)(sqlite3_column_text(stmt, 15) ? sqlite3_column_text(stmt, 15) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "payload", (const char *)(sqlite3_column_text(stmt, 16) ? sqlite3_column_text(stmt, 16) : (const unsigned char *)""));
        cJSON_AddItemToArray(array, row);
    }
    sqlite3_finalize(stmt);
    char *json = cJSON_PrintUnformatted(array);
    cJSON_Delete(array);
    pthread_mutex_unlock(&db_mutex);
    return json;
}

static const char *json_string_value(cJSON *root, const char *key)
{
    cJSON *item = root ? cJSON_GetObjectItem(root, key) : NULL;
    return (item && cJSON_IsString(item) && item->valuestring) ? item->valuestring : "";
}

char *db_get_historical_devices_json(int limit)
{
    if (!db) return NULL;
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    cJSON *array = cJSON_CreateArray();
    const char *sql =
        "SELECT ur.deviceCode, ur.deviceId, ur.inspectionNo, ur.snCode, ur.status, "
        "ur.uploadSource, ur.retryCount, ur.httpStatus, ur.lastError, ur.createdAt, ur.updatedAt, ur.payload, "
        "ur.gatewayId, ur.seq, ur.schemaVersion "
        "FROM upload_records ur "
        "JOIN (SELECT deviceId, MAX(id) AS maxId FROM upload_records WHERE deviceId <> '' GROUP BY deviceId) latest "
        "ON ur.id = latest.maxId "
        "ORDER BY ur.id DESC LIMIT ?;";
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        log_message("Failed to prepare historical devices query: %s", sqlite3_errmsg(db));
        cJSON_Delete(array);
        pthread_mutex_unlock(&db_mutex);
        return NULL;
    }
    sqlite3_bind_int(stmt, 1, limit);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const char *payload = (const char *)(sqlite3_column_text(stmt, 11) ? sqlite3_column_text(stmt, 11) : (const unsigned char *)"");
        cJSON *payload_json = payload[0] ? cJSON_Parse(payload) : NULL;
        const char *payload_device_type = json_string_value(payload_json, "deviceType");
        const char *payload_timestamp = json_string_value(payload_json, "timestamp");

        cJSON *row = cJSON_CreateObject();
        cJSON_AddNumberToObject(row, "deviceCode", sqlite3_column_int(stmt, 0));
        cJSON_AddStringToObject(row, "deviceId", (const char *)(sqlite3_column_text(stmt, 1) ? sqlite3_column_text(stmt, 1) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "gatewayId", (const char *)(sqlite3_column_text(stmt, 12) ? sqlite3_column_text(stmt, 12) : (const unsigned char *)""));
        cJSON_AddNumberToObject(row, "seq", sqlite3_column_int64(stmt, 13));
        cJSON_AddStringToObject(row, "schemaVersion", (const char *)(sqlite3_column_text(stmt, 14) ? sqlite3_column_text(stmt, 14) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "deviceType", payload_device_type);
        cJSON_AddStringToObject(row, "protocolName", "");
        cJSON_AddStringToObject(row, "remoteAddr", (const char *)(sqlite3_column_text(stmt, 1) ? sqlite3_column_text(stmt, 1) : (const unsigned char *)""));

        cJSON *measure_data = payload_json ? cJSON_GetObjectItem(payload_json, "measureData") : NULL;
        if (measure_data && cJSON_IsObject(measure_data)) {
            cJSON_AddItemToObject(row, "latestData", cJSON_Duplicate(measure_data, 1));
        } else {
            cJSON_AddItemToObject(row, "latestData", cJSON_CreateObject());
        }

        cJSON_AddStringToObject(row, "latestSummary", (const char *)(sqlite3_column_text(stmt, 4) ? sqlite3_column_text(stmt, 4) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "inspectionNo", (const char *)(sqlite3_column_text(stmt, 2) ? sqlite3_column_text(stmt, 2) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "snCode", (const char *)(sqlite3_column_text(stmt, 3) ? sqlite3_column_text(stmt, 3) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "lastSampleTime", payload_timestamp[0] ? payload_timestamp : (const char *)(sqlite3_column_text(stmt, 9) ? sqlite3_column_text(stmt, 9) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "lastReceiveTime", (const char *)(sqlite3_column_text(stmt, 10) ? sqlite3_column_text(stmt, 10) : (const unsigned char *)""));
        cJSON_AddNumberToObject(row, "pendingUploadCount", 0);
        cJSON_AddStringToObject(row, "lastError", (const char *)(sqlite3_column_text(stmt, 8) ? sqlite3_column_text(stmt, 8) : (const unsigned char *)""));
        cJSON_AddBoolToObject(row, "isOnline", 0);
        cJSON_AddStringToObject(row, "source", "history");
        cJSON_AddStringToObject(row, "uploadStatus", (const char *)(sqlite3_column_text(stmt, 4) ? sqlite3_column_text(stmt, 4) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "uploadSource", (const char *)(sqlite3_column_text(stmt, 5) ? sqlite3_column_text(stmt, 5) : (const unsigned char *)""));
        cJSON_AddNumberToObject(row, "retryCount", sqlite3_column_int(stmt, 6));
        cJSON_AddNumberToObject(row, "httpStatus", sqlite3_column_int(stmt, 7));
        cJSON_AddItemToArray(array, row);

        if (payload_json) cJSON_Delete(payload_json);
    }
    sqlite3_finalize(stmt);
    char *json = cJSON_PrintUnformatted(array);
    cJSON_Delete(array);
    pthread_mutex_unlock(&db_mutex);
    return json;
}

char *db_get_recent_device_events_json(int limit, int deviceCode)
{
    const char *sql =
        "SELECT id, deviceCode, inspectionNo, snCode, status, result, product, statusByte, timestamp, remoteAddr, rawHex, uploadStatus, retryCount, lastError "
        "FROM device_events WHERE (? < 0 OR deviceCode = ?) ORDER BY id DESC LIMIT ?;";
    return query_rows_to_json(sql, limit, deviceCode, 0);
}

char *db_get_upload_records_json(int limit, int deviceCode)
{
    const char *sql =
        "SELECT id, deviceCode, deviceId, gatewayId, seq, inspectionNo, snCode, schemaVersion, status, uploadSource, retryCount, httpStatus, responseBody, lastError, createdAt, updatedAt, payload "
        "FROM upload_records WHERE (? < 0 OR deviceCode = ?) ORDER BY id DESC LIMIT ?;";
    return query_rows_to_json(sql, limit, deviceCode, 1);
}

char *db_get_upload_records_json_by_device_id(int limit, const char *deviceId)
{
    return query_upload_records_by_device_id_to_json(limit, deviceId);
}

char *db_get_measure_fields_json(const char *deviceId)
{
    if (!db || !deviceId || !deviceId[0]) return NULL;
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    cJSON *array = cJSON_CreateArray();
    const char *sql =
        "SELECT fieldKey, displayName, unit, valueType, sortOrder "
        "FROM device_measure_fields "
        "WHERE deviceId = ? AND enabled = 1 "
        "ORDER BY sortOrder ASC, id ASC;";
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        log_message("Failed to prepare measure fields query: %s", sqlite3_errmsg(db));
        cJSON_Delete(array);
        pthread_mutex_unlock(&db_mutex);
        return NULL;
    }
    sqlite3_bind_text(stmt, 1, deviceId, -1, SQLITE_TRANSIENT);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        cJSON *row = cJSON_CreateObject();
        cJSON_AddStringToObject(row, "fieldKey", (const char *)(sqlite3_column_text(stmt, 0) ? sqlite3_column_text(stmt, 0) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "displayName", (const char *)(sqlite3_column_text(stmt, 1) ? sqlite3_column_text(stmt, 1) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "unit", (const char *)(sqlite3_column_text(stmt, 2) ? sqlite3_column_text(stmt, 2) : (const unsigned char *)""));
        cJSON_AddStringToObject(row, "valueType", (const char *)(sqlite3_column_text(stmt, 3) ? sqlite3_column_text(stmt, 3) : (const unsigned char *)""));
        cJSON_AddNumberToObject(row, "sortOrder", sqlite3_column_int(stmt, 4));
        cJSON_AddItemToArray(array, row);
    }
    sqlite3_finalize(stmt);
    char *json = cJSON_PrintUnformatted(array);
    cJSON_Delete(array);
    pthread_mutex_unlock(&db_mutex);
    return json;
}

int db_clear_upload_records(const char *deviceId, int *deletedCount)
{
    if (!db) return -1;
    const char *sql =
        "DELETE FROM upload_records "
        "WHERE (? = '' OR deviceId = ?) "
        "AND id NOT IN (SELECT uploadRecordId FROM upload_queue_persist WHERE uploadRecordId IS NOT NULL);";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        const char *filter = deviceId ? deviceId : "";
        sqlite3_bind_text(stmt, 1, filter, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, filter, -1, SQLITE_TRANSIENT);
        rc = (sqlite3_step(stmt) == SQLITE_DONE) ? 0 : -1;
        if (rc == 0 && deletedCount) {
            *deletedCount = sqlite3_changes(db);
        }
        if (rc != 0) {
            log_message("DB clear upload_records failed: %s", sqlite3_errmsg(db));
        }
    } else {
        log_message("Failed to prepare upload_records clear: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

int db_clear_device_events(int deviceCode, int *deletedCount)
{
    if (!db) return -1;
    const char *sql = "DELETE FROM device_events WHERE (? < 0 OR deviceCode = ?);";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int(stmt, 1, deviceCode);
        sqlite3_bind_int(stmt, 2, deviceCode);
        rc = (sqlite3_step(stmt) == SQLITE_DONE) ? 0 : -1;
        if (rc == 0 && deletedCount) {
            *deletedCount = sqlite3_changes(db);
        }
        if (rc != 0) {
            log_message("DB clear device_events failed: %s", sqlite3_errmsg(db));
        }
    } else {
        log_message("Failed to prepare device_events clear: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

int db_get_upload_record_by_device_seq(const char *deviceId, long long seq,
                                       int *deviceCode, char *inspectionNo, size_t inspectionNoLen,
                                       char *snCode, size_t snCodeLen, char *payload, size_t payloadLen,
                                       long long *recordId)
{
    if (!db || !deviceId || !deviceId[0] || seq <= 0) return -1;
    const char *sql =
        "SELECT id, deviceCode, inspectionNo, snCode, payload "
        "FROM upload_records WHERE deviceId = ? AND seq = ? ORDER BY id DESC LIMIT 1;";

    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, deviceId, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 2, seq);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            if (recordId) *recordId = sqlite3_column_int64(stmt, 0);
            if (deviceCode) *deviceCode = sqlite3_column_int(stmt, 1);
            copy_text(inspectionNo, inspectionNoLen,
                      (const char *)(sqlite3_column_text(stmt, 2) ? sqlite3_column_text(stmt, 2) : (const unsigned char *)""));
            copy_text(snCode, snCodeLen,
                      (const char *)(sqlite3_column_text(stmt, 3) ? sqlite3_column_text(stmt, 3) : (const unsigned char *)""));
            copy_text(payload, payloadLen,
                      (const char *)(sqlite3_column_text(stmt, 4) ? sqlite3_column_text(stmt, 4) : (const unsigned char *)""));
            rc = 0;
        }
    } else {
        log_message("Failed to prepare upload_record deviceId+seq query: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return rc;
}

int db_has_pending_upload_for_record(long long recordId)
{
    if (!db || recordId <= 0) return 0;
    const char *sql = "SELECT 1 FROM upload_queue_persist WHERE uploadRecordId = ? LIMIT 1;";

    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int found = 0;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, recordId);
        found = (sqlite3_step(stmt) == SQLITE_ROW) ? 1 : 0;
    } else {
        log_message("Failed to prepare pending upload query: %s", sqlite3_errmsg(db));
    }
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    return found;
}

void db_close(void)
{
    pthread_mutex_lock(&db_mutex);
    if (db) {
        sqlite3_close(db);
        db = NULL;
    }
    pthread_mutex_unlock(&db_mutex);
}
