#ifndef POSIX_UPLOAD_QUEUE_H
#define POSIX_UPLOAD_QUEUE_H

#ifdef __cplusplus
extern "C" {
#endif

int upload_queue_start(void);
int upload_queue_stop(void);
int upload_queue_enqueue(int deviceCode, const char *inspectionNo, const char *snCode, const char *json_payload);
int upload_queue_enqueue_with_source(int deviceCode, const char *inspectionNo, const char *snCode,
                                     const char *json_payload, const char *uploadSource);
int upload_queue_requeue_existing(long long uploadRecordId, int deviceCode,
                                  const char *inspectionNo, const char *snCode,
                                  const char *json_payload);
int upload_queue_pending_count(void);
int upload_queue_pending_count_for_device(int deviceCode);
int upload_queue_reload_from_db(void);

#ifdef __cplusplus
}
#endif

#endif /* POSIX_UPLOAD_QUEUE_H */
