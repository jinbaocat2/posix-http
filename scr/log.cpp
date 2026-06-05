#include "log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>
#include <sys/stat.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>

/* Provide localtime_r compatibility on Windows/MSYS2 (uses localtime_s internally) */
#if defined(_WIN32) && !defined(localtime_r)
static inline struct tm *localtime_r(const time_t *timep, struct tm *result) {
    if (!result) return NULL;
    localtime_s(result, timep);
    return result;
}
#endif

#define LOG_ROTATE_SIZE (100 * 1024 * 1024)

static FILE *log_file = NULL;
static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;// 日志互斥锁
static char log_path[512];

//“自动日志清零（轮转）”功能：当日志文件超过100MB时会用“w”重新创建，从而清空原文件
static void safe_log_rotate_if_needed()
{
    struct stat st;
    if (stat(log_path, &st) == 0) {
        if ((off_t)st.st_size > LOG_ROTATE_SIZE) {
            fclose(log_file);
            log_file = fopen(log_path, "w");
            if (!log_file) {
                fprintf(stderr, "Failed to recreate log file: %s\n", strerror(errno));
            }
        }
    }
}

int log_init(const char *path)
{
    if (!path) return -1;
    strncpy(log_path, path, sizeof(log_path)-1);
    log_path[sizeof(log_path)-1] = '\0';
    pthread_mutex_lock(&log_mutex);
    log_file = fopen(log_path, "a");
    if (!log_file) {
        fprintf(stderr, "Failed to open log file %s: %s\n", log_path, strerror(errno));
        pthread_mutex_unlock(&log_mutex);
        return -1;
    }
    pthread_mutex_unlock(&log_mutex);
    return 0;
}

void log_message(const char *fmt, ...)
{
    pthread_mutex_lock(&log_mutex); // 加锁
    if (log_path[0] == '\0') {
        va_list ap;
        va_start(ap, fmt);
        vfprintf(stderr, fmt, ap);
        fprintf(stderr, "\n");
        va_end(ap);
        pthread_mutex_unlock(&log_mutex);
        return;
    }
    if (!log_file) {
        log_file = fopen(log_path, "a");
        if (!log_file) {
            fprintf(stderr, "Failed to open log file: %s\n", strerror(errno));
            pthread_mutex_unlock(&log_mutex);
            return;
        }
    }
    safe_log_rotate_if_needed();

    time_t now = time(NULL);
    struct tm tmnow;
    localtime_r(&now, &tmnow);
    char timestr[64];
    strftime(timestr, sizeof(timestr), "%Y-%m-%d %H:%M:%S", &tmnow);

    va_list ap;
    va_start(ap, fmt);
    fprintf(log_file, "[%s] ", timestr);
    vfprintf(log_file, fmt, ap);
    fprintf(log_file, "\n");
    fflush(log_file);
    va_end(ap);

    pthread_mutex_unlock(&log_mutex); // 加锁
}

void log_close(void)
{
    pthread_mutex_lock(&log_mutex);
    if (log_file) {
        fclose(log_file);
        log_file = NULL;
    }
    pthread_mutex_unlock(&log_mutex);
}

/* ----------------- add: simple self-test helpers ----------------- */

/* configurable messages per thread for self-test */
static int g_log_selftest_msgs = 100;

static void *log_test_thread(void *arg)
{
    int id = (int)(intptr_t)arg;
    for (int i = 0; i < g_log_selftest_msgs; i++) {
        log_message("selftest: thread %d message %d", id, i);
        struct timespec ts = {0, 1000000}; /* 1ms */
        nanosleep(&ts, NULL);
    }
    return NULL;
}

/* Run a concurrent logging self-test.
   threads: number of threads to spawn (default when <=0 -> 4)
   msgs_per_thread: messages per thread (default when <=0 -> 100)
   Returns 0 on success, -1 on allocation failure.
*/
int log_selftest(int threads, int msgs_per_thread)
{
    if (threads <= 0) threads = 4;
    if (msgs_per_thread <= 0) msgs_per_thread = 100;
    g_log_selftest_msgs = msgs_per_thread;

    pthread_t *t = (pthread_t*)malloc(sizeof(pthread_t) * threads);
    if (!t) return -1;
    for (int i = 0; i < threads; i++) {
        if (pthread_create(&t[i], NULL, log_test_thread, (void *)(intptr_t)i) != 0) {
            /* best-effort: join created threads then return error */
            for (int j = 0; j < i; j++) pthread_join(t[j], NULL);
            free(t);
            return -1;
        }
    }
    for (int i = 0; i < threads; i++) pthread_join(t[i], NULL);
    free(t);
    return 0;
}

/* Optional standalone test program:
   Compile with: gcc posix/log.c -o logtest -DLOG_SELFTEST_MAIN -lpthread
   Produces GatWayLog_test.txt with concurrent messages.
*/
#ifdef LOG_SELFTEST_MAIN
#include <stdio.h>

int main(void)
{
    if (log_init("GatWayLog_test.txt") != 0) {
        fprintf(stderr, "log_init failed\n");
        return 1;
    }
    log_message("Starting log self-test");
    log_selftest(4, 200);
    log_message("Log self-test completed");
    log_close();
    return 0;
}
#endif
