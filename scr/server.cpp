#include "server.h"
#include "log.h"
#include "devices.h"
#include "mqtt.h"
#include "http_uploader.h"
#include "parser.h"
#include "upload_queue.h"
#include <cjson/cJSON.h>
#include "db.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>
#include <algorithm>
#include <vector>  // 支持动态缓冲区
#include <string>
#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>  // 新增：用于FormatMessageA
#define CLOSE_SOCKET closesocket
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/in.h>
#define CLOSE_SOCKET close
#endif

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

#define READ_BUF_SIZE 1024
static uint32_t last_sn[MAX_DEVICES]; /* 0 means unknown/not set */
static volatile int g_server_running = 0;
static int g_listen_fd = -1;
static int g_listen_port = 0;
static pthread_mutex_t g_connections_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_connections_cond = PTHREAD_COND_INITIALIZER;
static std::vector<int> g_client_fds;
static int g_active_connections = 0;

static void shutdown_socket_both(int fd)
{
    if (fd < 0) return;
#if defined(_WIN32)
    shutdown(fd, SD_BOTH);
#else
    shutdown(fd, SHUT_RDWR);
#endif
}

static int get_last_socket_error_code(void)
{
#if defined(_WIN32)
    return WSAGetLastError();
#else
    return errno;
#endif
}

static int is_socket_retry_error(int error_code)
{
#if defined(_WIN32)
    return error_code == WSAEWOULDBLOCK || error_code == WSAETIMEDOUT;
#else
    return error_code == EWOULDBLOCK || error_code == EAGAIN;
#endif
}

static void track_client_connection(int clientfd)
{
    pthread_mutex_lock(&g_connections_mutex);
    g_client_fds.push_back(clientfd);
    ++g_active_connections;
    pthread_mutex_unlock(&g_connections_mutex);
}

static void untrack_client_connection(int clientfd)
{
    pthread_mutex_lock(&g_connections_mutex);
    std::vector<int>::iterator it = std::remove(g_client_fds.begin(), g_client_fds.end(), clientfd);
    if (it != g_client_fds.end()) {
        g_client_fds.erase(it, g_client_fds.end());
    }
    if (g_active_connections > 0) {
        --g_active_connections;
    }
    if (g_active_connections == 0) {
        pthread_cond_broadcast(&g_connections_cond);
    }
    pthread_mutex_unlock(&g_connections_mutex);
}

static void shutdown_all_client_connections(void)
{
    std::vector<int> sockets;
    pthread_mutex_lock(&g_connections_mutex);
    sockets = g_client_fds;
    pthread_mutex_unlock(&g_connections_mutex);

    for (size_t i = 0; i < sockets.size(); ++i) {
        shutdown_socket_both(sockets[i]);
    }
}

static void wait_for_client_connections_to_exit(void)
{
    pthread_mutex_lock(&g_connections_mutex);
    while (g_active_connections > 0) {
        pthread_cond_wait(&g_connections_cond, &g_connections_mutex);
    }
    pthread_mutex_unlock(&g_connections_mutex);
}

static void make_device_summary(const Device *snapshot, char *out, size_t out_len)
{
    if (!out || out_len == 0) return;
    if (!snapshot) {
        out[0] = '\0';
        return;
    }
    snprintf(out, out_len, "status=%s result=%s product=%d lastSn=%u",
             snapshot->status, snapshot->result, snapshot->product, snapshot->last_sn);
}

static void send_retransmit(int clientfd, uint32_t sn)
{
    if (clientfd < 0) return;
    char cmd[64];
    int n = snprintf(cmd, sizeof(cmd), "RETRANS:%u\n", sn);
    if (n > 0) {
        send(clientfd, cmd, n, 0);
        log_message("Sent retransmit request for sn=%u to fd=%d", sn, clientfd);
    }
}

static void format_local_iso8601(char *out, size_t out_len, time_t now)
{
    if (!out || out_len == 0) return;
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

static cJSON *build_runtime_measure_data(const Device *snapshot, const ParseResult *pr)
{
    (void)snapshot;
    cJSON *measure = NULL;
    if (pr && pr->measure_data_json[0]) {
        measure = cJSON_Parse(pr->measure_data_json);
    }
    if (!measure || !cJSON_IsObject(measure)) {
        if (measure) cJSON_Delete(measure);
        return NULL;
    }
    if (pr && pr->has_sn) {
        cJSON_AddNumberToObject(measure, "frameSn", pr->sn);
    }
    return measure;
}

static int enqueue_mes_upload_from_runtime(int deviceCode, const Device *snapshot, const ParseResult *pr)
{
    if (!snapshot) return -1;
    if (!http_uploader_is_ready()) return -1;
    if (!devices_has_order(deviceCode)) return -1;
    if (!snapshot->device_id[0]) return -1;

    char inspectionNo[64] = {0};
    char snCode[64] = {0};
    devices_get_order(deviceCode, inspectionNo, sizeof(inspectionNo), snCode, sizeof(snCode));
    if (!inspectionNo[0] || !snCode[0]) return -1;

    long long seq = db_next_upload_seq(snapshot->device_id);
    if (seq <= 0) return -1;

    time_t now = time(NULL);
    char timestr[64];
    format_local_iso8601(timestr, sizeof(timestr), now);

    cJSON *root = cJSON_CreateObject();
    if (!root) return -1;
    cJSON_AddStringToObject(root, "deviceId", snapshot->device_id);
    cJSON_AddNumberToObject(root, "seq", seq);
    cJSON_AddStringToObject(root, "inspectionNo", inspectionNo);
    cJSON_AddStringToObject(root, "snCode", snCode);
    cJSON_AddStringToObject(root, "timestamp", timestr);
    cJSON *measure = build_runtime_measure_data(snapshot, pr);
    if (!measure) {
        cJSON_Delete(root);
        return -1;
    }
    cJSON_AddItemToObject(root, "measureData", measure);

    char *json_payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json_payload) return -1;

    int rc = upload_queue_enqueue(deviceCode, inspectionNo, snCode, json_payload);
    free(json_payload);
    return rc;
}

static void process_parsed_result(const ParseResult *pr, const uint8_t *rawbuf, const char *remoteAddr, int clientfd)
{
    if (!pr) return;
    int deviceCode = pr->device_code;
    uint8_t funcCode = pr->func_code;
    uint8_t statusByte = pr->status_byte;

    // SN 检查
    if (pr->has_sn) {
        uint32_t currentSn = pr->sn;
        uint32_t lastSn = last_sn[deviceCode];
        if (lastSn == 0) {
            // first seen
            last_sn[deviceCode] = currentSn;
            log_message("Device %d initial sn=%u", deviceCode, currentSn);
        } else if (currentSn == lastSn + 1) {
            last_sn[deviceCode] = currentSn; // 正常
        } else if (currentSn > lastSn + 1) {
            // 漏传
            log_message("Detected missing SN for device %d: last=%u, current=%u", deviceCode, lastSn, currentSn);
            // 发送重传请求，要求重传 lastSn+1
            send_retransmit(clientfd, lastSn + 1);
            // still continue processing current frame optionally
            last_sn[deviceCode] = currentSn;
        } else {
            // 重复或回退的 SN，记录并跳过更新
            log_message("Received out-of-order SN for device %d: last=%u, current=%u", deviceCode, lastSn, currentSn);
            // keep last_sn unchanged
        }
        db_store_last_sn(deviceCode, currentSn);
    }

    // 处理设备状态与持久化逻辑
    devices_update(deviceCode, pr->has_status ? funcCode : 0, pr->has_status ? statusByte : 0);
    if (pr->measure_data_json[0]) {
        devices_set_measure_data_json(deviceCode, pr->measure_data_json, "tcp_parser");
    }
    Device snapshot;
    devices_get_snapshot(deviceCode, &snapshot);
    char summary[128];
    make_device_summary(&snapshot, summary, sizeof(summary));
    devices_set_runtime_fields(deviceCode, NULL, pr->parser_name, remoteAddr, summary, "",
                               NULL, NULL, 1, -1);

    // 上报：根据 http_uploader 模式选择
    int mode = http_uploader_get_mode(); // 0=auto,1=http_only,2=mqtt_only
    if (mode == 2) {
        mqtt_publish_device(deviceCode, &snapshot, statusByte);
    } else {
        int enqueue_result = enqueue_mes_upload_from_runtime(deviceCode, &snapshot, pr);
        if (enqueue_result != 0) {
        log_message("MES upload not queued for device %d (ready=%d order=%d deviceId=%d measureData=%d)",
                        deviceCode, http_uploader_is_ready(), devices_has_order(deviceCode),
                        snapshot.device_id[0] ? 1 : 0,
                        pr->measure_data_json[0] ? 1 : 0);
        }
        if (mode == 0) {
            mqtt_publish_device(deviceCode, &snapshot, statusByte);
        }
    }

    // timestamp + db insert
    time_t now = time(NULL);
    char timestr[64];
    format_local_iso8601(timestr, sizeof(timestr), now);
    char hexbuf[256*2 + 1];
    size_t limit = pr->consumed < 256 ? pr->consumed : 256;
    for (size_t i = 0; i < limit; i++) sprintf(&hexbuf[i*2], "%02X", rawbuf[i]);
    hexbuf[limit*2] = '\0';
    char inspectionNo[64] = {0};
    char snCode[64] = {0};
    devices_get_order(deviceCode, inspectionNo, sizeof(inspectionNo), snCode, sizeof(snCode));
    db_insert_event(deviceCode, inspectionNo, snCode, snapshot.status, snapshot.result,
                    snapshot.product, (int)statusByte, timestr, remoteAddr, hexbuf,
                    "PERSISTED", 0, "");
}
uint16_t crc16_MOD(uint8_t *data, uint16_t length)
{
    uint8_t i,j;
    uint16_t crc = 0xffff;        // Initial value
    for (i = 0; i < length; i++)
    {
        crc ^= (uint16_t)(data[i]);            // crc ^= *data; data++;
        for (j = 0; j < 8; j++)
        {
            if (crc & 1)
            {
                crc = (crc >> 1);
                crc = crc ^ 0xA001;        // 0xA001 
            }                
            else
            {
                crc = (crc >> 1);
            }
                
        }
    }
    return crc;                // crc^Xorout
}

static void *connection_thread(void *arg)
{
    int clientfd = *(int *)arg;
    free(arg);
    int deviceCode = -1;

    struct sockaddr_in peeraddr;
    socklen_t peerlen = sizeof(peeraddr);
    char addrbuf[64] = "<unknown>";
    char peerIp[64] = "";
    char matchedBindKey[64] = "";
    const char *matchedMode = NULL;
    if (getpeername(clientfd, (struct sockaddr *)&peeraddr, &peerlen) != -1) {
        const char *ip = inet_ntoa(peeraddr.sin_addr);
        snprintf(peerIp, sizeof(peerIp), "%s", ip ? ip : "");
        snprintf(addrbuf, sizeof(addrbuf), "%s:%d", peerIp, ntohs(peeraddr.sin_port));
    }

    log_message("Client connected from %s", addrbuf);

    struct timeval tv = { .tv_sec = 5, .tv_usec = 0 };
    setsockopt(clientfd, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof tv);

    deviceCode = devices_get_code_by_bind_ip(addrbuf);
    if (deviceCode >= 0) {
        snprintf(matchedBindKey, sizeof(matchedBindKey), "%s", addrbuf);
        matchedMode = "endpoint";
    } else {
        deviceCode = devices_get_code_by_bind_ip(peerIp);
        if (deviceCode >= 0) {
            snprintf(matchedBindKey, sizeof(matchedBindKey), "%s", peerIp);
            matchedMode = "ip";
        }
    }
    if (deviceCode < 0) {
        log_message("No enabled device_metadata bindIp matched client endpoint=%s ip=%s",
                    addrbuf, peerIp[0] ? peerIp : "<unknown>");
        shutdown_socket_both(clientfd);
        CLOSE_SOCKET(clientfd);
        untrack_client_connection(clientfd);
        log_message("Connection closed from %s", addrbuf);
        return NULL;
    }
    devices_mark_connected(deviceCode, addrbuf);
    devices_clear_last_error(deviceCode);
    Device connectionSnapshot;
    devices_get_snapshot(deviceCode, &connectionSnapshot);
    if (!connectionSnapshot.device_type[0]) {
        log_message("Device %d matched by %s has empty deviceType", deviceCode, peerIp);
        shutdown_socket_both(clientfd);
        CLOSE_SOCKET(clientfd);
        untrack_client_connection(clientfd);
        log_message("Connection closed from %s", addrbuf);
        return NULL;
    }
    devices_set_runtime_fields(deviceCode, NULL, connectionSnapshot.device_type, NULL, NULL, "",
                               NULL, NULL, 1, -1);
    char connectionDeviceType[32] = {0};
    snprintf(connectionDeviceType, sizeof(connectionDeviceType), "%s", connectionSnapshot.device_type);
    log_message("Connected bindIp '%s' matched by %s mapped to deviceCode %d deviceId='%s' deviceType='%s'",
                matchedBindKey[0] ? matchedBindKey : peerIp, matchedMode ? matchedMode : "unknown",
                deviceCode, connectionSnapshot.device_id, connectionDeviceType);

    tv.tv_sec = 600;
    tv.tv_usec = 0;
    setsockopt(clientfd, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof tv);

    // 使用vector缓冲区处理粘包问题
    std::vector<uint8_t> buffer;  // 动态缓冲区，存储接收到的数据

    while (g_server_running) {
        uint8_t temp_buf[READ_BUF_SIZE];  // 临时接收缓冲区
        ssize_t n = recv(clientfd, (char*)temp_buf, (int)sizeof(temp_buf), 0);  // 接收数据到临时缓冲区

        // 跨平台获取错误码
        int error_code = 0;
        if (n < 0) error_code = get_last_socket_error_code();

        if (n > 0) {
            // 1. 数据追加：将新接收的数据追加到缓冲区
            buffer.insert(buffer.end(), temp_buf, temp_buf + n);
            
            // 2-8. 循环处理缓冲区中的完整帧，使用可插拔解析器
            while (!buffer.empty()) {
                ParseResult pr;
                memset(&pr, 0, sizeof(pr));
                int matched = parser_try_parse_by_type(connectionDeviceType, buffer.data(), buffer.size(), &pr);
                if (matched == 1) {
                    pr.device_code = deviceCode;
                    // 调用处理函数
                    process_parsed_result(&pr, buffer.data(), addrbuf, clientfd);
                    // 移除已消费字节
                    if (pr.consumed > 0 && pr.consumed <= buffer.size()) {
                        buffer.erase(buffer.begin(), buffer.begin() + pr.consumed);
                    } else {
                        // 防御性处理，避免无限循环
                        buffer.erase(buffer.begin());
                    }
                } else {
                    // 没有解析器匹配：如果缓冲区过大，先丢弃一个字节尝试重同步，否则等待更多数据
                    if (buffer.size() > 1024) buffer.erase(buffer.begin()); else break;
                }
            }
        } else if (n == 0) {
            // 对端关闭
            break;
        } else { // n < 0
            // 区分可重试错误（超时）和致命错误
            if (is_socket_retry_error(error_code)) {
                continue;  // 超时重试，继续等待数据
            } else {
                // 致命错误，打印日志并断开
                if (g_server_running) {
#if defined(_WIN32)
                    log_message("Error reading from %s: WSA error %d", addrbuf, error_code);
                    if (deviceCode >= 0) devices_mark_disconnected(deviceCode, "socket read error");
#else
                    log_message("Error reading from %s: %s", addrbuf, strerror(error_code));
                    if (deviceCode >= 0) devices_mark_disconnected(deviceCode, strerror(error_code));
#endif
                }
                break;
            }
        }
    }

    shutdown_socket_both(clientfd);
    CLOSE_SOCKET(clientfd);
    if (deviceCode >= 0) {
        devices_mark_disconnected(deviceCode, "");
    }
    untrack_client_connection(clientfd);
    log_message("Connection closed from %s", addrbuf);
    return NULL;
}

void stop_tcp_server(void)
{
    g_server_running = 0;
    shutdown_all_client_connections();
    if (g_listen_port > 0) {
        int wake_fd = socket(AF_INET, SOCK_STREAM, 0);
        if (wake_fd >= 0) {
            struct sockaddr_in wake_addr;
            memset(&wake_addr, 0, sizeof(wake_addr));
            wake_addr.sin_family = AF_INET;
            wake_addr.sin_addr.s_addr = inet_addr("127.0.0.1");
            wake_addr.sin_port = htons((unsigned short)g_listen_port);
            connect(wake_fd, (struct sockaddr *)&wake_addr, sizeof(wake_addr));
            CLOSE_SOCKET(wake_fd);
        }
    }
    if (g_listen_fd >= 0) {
        shutdown_socket_both(g_listen_fd);
    }
}

void start_tcp_server(int port)
{
#if defined(_WIN32)
    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2,2), &wsaData) != 0) {
        log_message("WSAStartup failed");
        return;
    }
#endif
    g_server_running = 1;
    g_listen_port = port;
    g_listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (g_listen_fd < 0) {
        perror("socket");
#if defined(_WIN32)
        WSACleanup();
#endif
        g_server_running = 0;
        return;
    }

    int opt = 1;
    setsockopt(g_listen_fd, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));

    struct sockaddr_in servaddr;
    memset(&servaddr, 0, sizeof(servaddr));
    servaddr.sin_family = AF_INET;
    servaddr.sin_addr.s_addr = INADDR_ANY;  // 绑定到所有可用网络接口
    servaddr.sin_port = htons(port);

    if (bind(g_listen_fd, (struct sockaddr *)&servaddr, sizeof(servaddr)) < 0) {
        perror("bind");
        CLOSE_SOCKET(g_listen_fd);
        g_listen_fd = -1;
#if defined(_WIN32)
        WSACleanup();
#endif
        g_server_running = 0;
        return;
    }

    if (listen(g_listen_fd, 128) < 0) {
        perror("listen");
        CLOSE_SOCKET(g_listen_fd);
        g_listen_fd = -1;
#if defined(_WIN32)
        WSACleanup();
#endif
        g_server_running = 0;
        return;
    }

    log_message("TCP server started, waiting for connections...");
    printf("TCP server started, waiting for connections on port %d...\n", port);

    while (g_server_running) {
        struct sockaddr_in cliaddr;
        socklen_t clilen = sizeof(cliaddr);
        int *connfd = (int*)malloc(sizeof(int));
        if (!connfd) { log_message("malloc failed"); continue; }
        *connfd = accept(g_listen_fd, (struct sockaddr *)&cliaddr, &clilen);
        if (*connfd < 0) { 
            free(connfd);
            if (!g_server_running) {
                break;
            }
            log_message("Error accepting connection: %s", 
#if defined(_WIN32)
                strerror(WSAGetLastError())
#else
                strerror(errno)
#endif
            ); 
            continue; 
        }
        if (!g_server_running) {
            CLOSE_SOCKET(*connfd);
            free(connfd);
            break;
        }

        track_client_connection(*connfd);
        pthread_t tid;
        if (pthread_create(&tid, NULL, connection_thread, connfd) != 0) {
            log_message("Failed to create thread for connection");
            untrack_client_connection(*connfd);
            CLOSE_SOCKET(*connfd);
            free(connfd);
            continue;
        }
        pthread_detach(tid);
    }

    if (g_listen_fd >= 0) {
        CLOSE_SOCKET(g_listen_fd);
        g_listen_fd = -1;
    }
    wait_for_client_connections_to_exit();
    g_listen_port = 0;
    g_server_running = 0;
#if defined(_WIN32)
    WSACleanup();
#endif
}

