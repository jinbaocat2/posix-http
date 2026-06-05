#include "log.h"
#include "devices.h"
#include "mqtt.h"
#include "http_uploader.h"
#include "db.h"
#include "server.h"
#include "app.h"  // 引入配置模块
#include "backend_api.h"
#include "upload_queue.h"
#include <stdio.h>
#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#define GETCWD _getcwd
#else
#include <signal.h>
#include <unistd.h>
#define GETCWD getcwd
#endif

static void request_process_shutdown(void)
{
    stop_tcp_server();
}

#ifdef _WIN32
static BOOL WINAPI console_ctrl_handler(DWORD ctrl_type)
{
    switch (ctrl_type) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        request_process_shutdown();
        return TRUE;
    default:
        return FALSE;
    }
}
#else
static void signal_handler(int signo)
{
    if (signo == SIGINT || signo == SIGTERM) {
        request_process_shutdown();
    }
}
#endif

int posix_main(int argc, char **argv)
{
    (void)argc; (void)argv;      
    printf("Copyright (c) 2025 China Telecom All Right Reserved\n");//(c)=© 版权声明

#ifdef _WIN32
    // 防止系统进入睡眠；Away Mode 允许系统外观休眠但后台继续运行
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_AWAYMODE_REQUIRED);
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
#else
    struct sigaction sa = {};
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
#endif

    // 加载配置：支持 build 目录和工作目录两种运行方式
    const char *config_paths[] = {
        "./bin/config.ini",
        "../bin/config.ini",
        "./config.ini",
        "../config.ini"
    };
    const char *selected_config = config_paths[0];
    FILE *fp = NULL;
    for (size_t i = 0; i < sizeof(config_paths)/sizeof(config_paths[0]); ++i) {
        fp = fopen(config_paths[i], "r");
        if (fp) {
            fclose(fp);
            selected_config = config_paths[i];
            break;
        }
    }
    char cwd[512] = {0};
    if (GETCWD(cwd, sizeof(cwd))) {
        printf("Current working directory: %s\n", cwd);
    }
    printf("Loading config: %s\n", selected_config);
    AppConfig cfg = app_load_config(selected_config);
    db_set_auth_token_ttl_seconds(cfg.auth_token_ttl_sec);
    db_set_retention_days(cfg.device_events_retain_days, cfg.upload_records_retain_days);

    // 初始化日志模块（使用配置的日志路径）
    if (log_init(cfg.log_file_path) != 0) {
        fprintf(stderr, "Failed to initialize log\n");
    } else {
        printf("Log File: %s\n", cfg.log_file_path);
    }

    devices_init();

    // 初始化 MQTT 模块（使用配置的 MQTT 参数）
    if (mqtt_start(cfg.mqtt_broker, cfg.mqtt_port, cfg.mqtt_username, cfg.mqtt_password) != 0) {
        log_message("Warning: mqtt init failed");
    }

    // 初始化 HTTP 上传（如果配置了 MES URL）
    if (cfg.mes_url) {
        if (http_uploader_init(cfg.mes_url, cfg.mes_api_key) != 0) {
            log_message("Warning: http_uploader init failed");
        } else {
            http_uploader_set_mode(cfg.upload_mode);
            log_message("HTTP uploader initialized for MES: %s (mode=%d)", cfg.mes_url, cfg.upload_mode);
        }
    }

    // 初始化数据库（使用配置的数据库路径）
    if (db_init(cfg.db_path) != 0) {
        log_message("Warning: database initialization failed; continuing without DB persistence");
    } else {
        log_message("Database initialized: %s", cfg.db_path);
        log_message("Auth token TTL configured: %d seconds", cfg.auth_token_ttl_sec);
        log_message("DB retention configured: device_events=%d days upload_records=%d days",
                    cfg.device_events_retain_days, cfg.upload_records_retain_days);
        if (db_apply_retention_cleanup() != 0) {
            log_message("Warning: DB retention cleanup failed");
        }
    }

    /* start upload queue worker after DB init so persisted jobs can be restored */
    if (upload_queue_start() != 0) {
        log_message("Warning: upload_queue failed to start");
    } else {
        log_message("Upload queue started");
    }
 

    // 启动本地 HTTP API 服务
    if (backend_api_start(cfg.http_api_port) != 0) {
        log_message("Warning: failed to start local backend API on port %d", cfg.http_api_port);
    } else {
        log_message("Local backend HTTP API started on port %d", cfg.http_api_port);
    }

    devices_reset_start();

    // 启动 TCP 服务器（使用配置的监听端口）
    start_tcp_server(cfg.listen_port);

    /* 资源清理 */
    backend_api_stop();
    upload_queue_stop();
    mqtt_stop();
    http_uploader_cleanup();
    //db_close();
    log_close();
    return 0;
}

int main(int argc, char **argv)
{
    return posix_main(argc, argv);
}
