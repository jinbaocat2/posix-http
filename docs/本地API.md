# 本地 API

本文档说明网关本地 HTTP API。默认端口来自 `bin/config.ini` 的 `[server].api_port`，当前默认值为 `9000`。

默认 base URL：

```text
http://127.0.0.1:9000
```

## 1. 约定

- 本地 API 只面向 Qt、Apifox、调试工具，不直接暴露给设备。
- 设备数据通过 TCP 端口接入，默认 `listen_port=16669`。
- 当前 TCP 接入通过客户端纯 IP 匹配 `device_metadata.bindIp`，不再要求客户端先发送注册行。
- `deviceType` 用于选择解析规则，`deviceId` 用于标识业务设备和 MES 上传。
- MES 上传目标由 `bin/config.ini` 的 `[mes].url` 决定。
- 常规 API 返回结构为 `{"code":0,"message":"ok","data":...}` 或错误结构。
- `deviceId` 支持设备运行态 ID，也可按代码中的解析逻辑匹配 `deviceCode` 或 `deviceType`。
- 如果从仓库根目录执行 `.\bin\posix.exe`，数据库通常是 `.\bin\gateway.db`，验证时不要只修改根目录下的 `.\gateway.db`。
- P1 起，本地管理员账号固定为 `admin`。
- P1 起，以下业务接口统一要求请求头：`Authorization: Bearer <token>`。

## 2. 鉴权接口

### 2.1 GET /api/health

用途：

- 检查后端本地 HTTP API 是否存活

说明：

- 不要求登录

### 2.2 GET /api/auth/status

用途：

- 查询管理员是否已初始化
- 查询当前请求头中的 token 是否仍然有效

说明：

- 不要求登录
- 如果带上 `Authorization: Bearer <token>`，响应中的 `authenticated` 会反映该 token 是否有效

### 2.3 POST /api/auth/bootstrap

请求体：

```json
{
  "password": "your-password"
}
```

说明：

- 仅在管理员未初始化时允许
- 只初始化密码，不自动登录

### 2.4 POST /api/auth/login

请求体：

```json
{
  "password": "your-password"
}
```

成功响应数据至少包含：

```json
{
  "token": "....",
  "tokenType": "Bearer",
  "username": "admin"
}
```

说明：

- 每次成功登录都会替换旧 token
- 同一时间只保留一个有效 token

### 2.5 POST /api/auth/logout

请求头：

```text
Authorization: Bearer <token>
```

说明：

- 需要当前有效 token
- 成功后该 token 立即失效

## 3. GET /api/devices

查询当前设备运行态、最近解析数据、工单信息和待上传数量。

请求：

```http
GET /api/devices HTTP/1.1
Host: 127.0.0.1:9000
Authorization: Bearer <token>
```

curl 示例：

```powershell
curl.exe http://127.0.0.1:9000/api/devices
```

成功响应示例：

```json
{
  "code": 0,
  "message": "ok",
  "data": [
    {
      "deviceCode": 0,
      "deviceId": "HT-001",
      "deviceType": "HardnessTester",
      "protocolName": "json_measure",
      "remoteAddr": "127.0.0.1:61654",
      "latestData": {
        "MAX": 111,
        "MIN": 122,
        "result": 133,
        "AVG": 144,
        "R": 155
      },
      "latestSummary": "status=Running result=Normal product=0 lastSn=0",
      "hasMeasureData": true,
      "measureDataSource": "tcp_parser",
      "measureDataTime": "2026-05-28T14:18:29",
      "inspectionNo": "INSP-001",
      "snCode": "SN-001",
      "lastSampleTime": "2026-05-28T14:18:29",
      "lastReceiveTime": "2026-05-28T14:18:29",
      "pendingUploadCount": 0,
      "lastError": "",
      "isOnline": false,
      "source": "runtime"
    }
  ]
}
```

验收重点：

- `device_metadata.bindIp` 配置正确后，设备应出现在列表中。
- `HardnessTester` 发送 `{"data1":111,"data2":122,"data3":133,"data4":144,"data5":155}` 后，`latestData` 应映射成 `MAX/MIN/result/AVG/R`。
- 如果设备曾经接入过但当前连接已关闭，接口仍可能返回该设备，且 `isOnline=false`。

## 4. GET /api/logs

查询 `device_events` 最近记录。

请求参数：

| 参数 | 必填 | 说明 |
|---|---:|---|
| `limit` | 否 | 返回条数，默认 `100`，最大 `1000`。 |
| `deviceId` | 否 | 只查询指定设备。 |

curl 示例：

```powershell
curl.exe "http://127.0.0.1:9000/api/logs?limit=20"
curl.exe "http://127.0.0.1:9000/api/logs?deviceId=HT-001&limit=20"
```

## 5. POST /api/setOrder

设置设备工单号和 SN 码。上传 MES 前必须设置 `inspectionNo` 和 `snCode`。

请求体：

```json
{
  "deviceId": "HT-001",
  "inspectionNo": "INSP-001",
  "snCode": "SN-001"
}
```

PowerShell `curl.exe` 示例：

```powershell
curl.exe -X POST "http://127.0.0.1:9000/api/setOrder" `
  -H "Authorization: Bearer <token>" `
  -H "Content-Type: application/json" `
  --data-raw '{\"deviceId\":\"HT-001\",\"inspectionNo\":\"INSP-001\",\"snCode\":\"SN-001\"}'
```

PowerShell 原生命令示例：

```powershell
Invoke-RestMethod -Method Post `
  -Uri "http://127.0.0.1:9000/api/setOrder" `
  -Headers @{ Authorization = "Bearer <token>" } `
  -ContentType "application/json" `
  -Body '{"deviceId":"HT-001","inspectionNo":"INSP-001","snCode":"SN-001"}'
```

成功响应：

```json
{"status":"ok"}
```

常见错误：

| HTTP 状态 | 场景 |
|---:|---|
| `400` | `deviceId` 无效，或 `inspectionNo`/`snCode` 都为空。 |
| `404` | 设备不存在或尚未接入。 |

## 6. POST /api/upload

手动触发上传 MES。接口不接受外部传入 `measureData`，上传内容必须来自最新一次 TCP 解析结果。

请求体：

```json
{
  "deviceId": "HT-001"
}
```

PowerShell `curl.exe` 示例：

```powershell
curl.exe -X POST "http://127.0.0.1:9000/api/upload" `
  -H "Authorization: Bearer <token>" `
  -H "Content-Type: application/json" `
  --data-raw '{\"deviceId\":\"HT-001\"}'
```

PowerShell 原生命令示例：

```powershell
Invoke-RestMethod -Method Post `
  -Uri "http://127.0.0.1:9000/api/upload" `
  -Headers @{ Authorization = "Bearer <token>" } `
  -ContentType "application/json" `
  -Body '{"deviceId":"HT-001"}'
```

成功响应：

```json
{
  "status": "ok",
  "seq": 1
}
```

上传前置条件：

- 设备已通过 `bindIp` 成功匹配并被网关识别。
- 已通过 `/api/setOrder` 设置 `inspectionNo` 和 `snCode`。
- 设备已有最新解析数据，例如 `HardnessTester` 的 `latestData` 包含 `MAX/MIN/result/AVG/R`。
- `[mes].url` 已配置，HTTP uploader 初始化成功。

常见错误：

| HTTP 状态 | 场景 |
|---:|---|
| `400` | 未设置工单/SN、没有最新测量数据、传入了 `measureData`。 |
| `404` | 设备不存在。 |
| `503` | MES uploader 未就绪。 |
| `500` | 分配 seq 或写入上传队列失败。 |

## 7. GET /api/uploadRecords

查询 MES 上传记录、状态、响应体和失败原因。

请求参数：

| 参数 | 必填 | 说明 |
|---|---:|---|
| `limit` | 否 | 返回条数，默认 `100`，最大 `1000`。 |
| `deviceId` | 否 | 只查询指定设备或 MES 设备标识。 |

curl 示例：

```powershell
curl.exe "http://127.0.0.1:9000/api/uploadRecords?limit=20"
curl.exe "http://127.0.0.1:9000/api/uploadRecords?deviceId=HT-001&limit=20"
```

验收重点：

- `/api/upload` 成功后，应新增一条上传记录。
- 当前已验证 `deviceId=HT-001`、`uploadSource=manual`、`status=success`、`httpStatus=200`。
- MES 或网络失败时，记录应保留失败原因，便于重试。

## 8. POST /api/retryUpload

按 `deviceId + seq` 重新入队已有上传记录。

请求体：

```json
{
  "seq": 1,
  "deviceId": "HT-001"
}
```

说明：

- `deviceId` 必填。
- `seq` 必填。
- 当前实现已不再支持“只传 `seq`”的旧调用方式。
- 查询命中维度是 `deviceId + seq`，不是全局 `seq`。

curl 示例：

```powershell
curl.exe -X POST "http://127.0.0.1:9000/api/retryUpload" `
  -H "Authorization: Bearer <token>" `
  -H "Content-Type: application/json" `
  --data-raw '{\"seq\":1,\"deviceId\":\"HT-001\"}'
```

成功响应：

```json
{
  "status": "ok",
  "seq": 1,
  "requeued": true
}
```

常见错误：

| HTTP 状态 | 场景 |
|---:|---|
| `400` | 缺少 `deviceId`，或 `deviceId` 无法解析，或 `seq` 不是数字。 |
| `404` | 对应 `deviceId + seq` 的上传记录不存在。 |
| `503` | MES uploader 未就绪。 |
| `500` | 补传重新入队失败。 |

PowerShell 实测示例：

```powershell
Invoke-RestMethod -Method Post `
  -Uri "http://127.0.0.1:9000/api/retryUpload" `
  -Headers @{ Authorization = "Bearer <token>" } `
  -ContentType "application/json" `
  -Body '{"deviceId":"HT-MANUAL-220","seq":1}'
```

当前联调回归口径：

- `HT-MANUAL-220` 与 `TQ-MANUAL-221` 已验证各自自动上传从 `seq=1` 开始。
- 之后手动上传时，两台设备各自得到 `seq=2`。
- 这说明 `seq` 已按设备独立递增，不再是全局网关序号。

## 9. GET /api/pendingStatus

查询单台设备待上传队列数量。

请求参数：

| 参数 | 必填 | 说明 |
|---|---:|---|
| `deviceId` | 是 | 设备 ID、设备编号或可解析的业务标识。 |

curl 示例：

```powershell
curl.exe "http://127.0.0.1:9000/api/pendingStatus?deviceId=HT-001"
```

成功响应示例：

```json
{
  "code": 0,
  "message": "ok",
  "data": {
    "deviceId": "HT-001",
    "deviceCode": 0,
    "pendingCount": 0
  }
}
```

## 9. POST /mes/deviceData

本地模拟 MES 接收接口，用于联调网关上传报文。实际生产 MES 地址由 `[mes].url` 配置决定。

请求体：

```json
{
  "deviceId": "HT-001",
  "seq": 1,
  "inspectionNo": "INSP-001",
  "snCode": "SN-001",
  "timestamp": "2026-05-28T14:23:49+08:00",
  "measureData": {
    "MAX": 111,
    "MIN": 122,
    "result": 133,
    "AVG": 144,
    "R": 155
  }
}
```

成功响应：

```json
{
  "code": 0,
  "message": "ok",
  "data": {
    "seq": 1,
    "duplicate": false,
    "missingDetected": false,
    "missingSeqList": []
  }
}
```

测试命令：
```
$body = '{
  "deviceId":"HT-001",
  "seq":1,
  "inspectionNo":"INSP-001",
  "snCode":"SN-001",
  "timestamp":"2026-05-28T14:23:49+08:00",
  "measureData":{
    "MAX":111,
    "MIN":122,
    "result":133,
    "AVG":144,
    "R":155
  }
}'

Invoke-RestMethod -Uri 'http://127.0.0.1:9000/mes/deviceData' `
                  -Method Post `
                  -ContentType 'application/json' `
                  -Body $body
```

## 10. Apifox 验证建议

建议在 Apifox 中建立以下接口集合：

| 分组 | 接口 |
|---|---|
| 设备状态 | `GET /api/devices`、`GET /api/logs` |
| 工单管理 | `POST /api/setOrder` |
| MES 上传 | `POST /api/upload`、`GET /api/uploadRecords`、`POST /api/retryUpload`、`GET /api/pendingStatus` |
| MES 模拟 | `POST /mes/deviceData` |

基础环境变量：

| 变量 | 示例 |
|---|---|
| `baseUrl` | `http://127.0.0.1:9000` |
| `deviceId` | `HT-001` |
| `inspectionNo` | `INSP-001` |
| `snCode` | `SN-001` |

## 11. 2026-06 认证更新

以下规则优先于前文旧描述：

- Bearer token 固定有效期为 8 小时，默认由 `bin/config.ini` 中 `[auth].token_ttl_sec=28800` 控制
- token 采用固定过期时间，从登录成功时刻开始计时，不做滑动续期
- 每次 `POST /api/auth/login` 成功都会签发新 token，并覆盖旧 token
- 同一时刻只保留一个有效 token
- token 过期后，`GET /api/auth/status` 会返回 `authenticated=false`
- token 过期后，受保护接口会返回 `401`，需要重新登录

### 11.1 POST /api/auth/bootstrap

当前实现请求体需要同时带 `username` 和 `password`：

```json
{
  "username": "admin",
  "password": "admin123"
}
```

### 11.2 POST /api/auth/login

请求体：

```json
{
  "password": "admin123"
}
```

成功响应：

```json
{
  "code": 0,
  "message": "ok",
  "data": {
    "username": "admin",
    "token": "....",
    "tokenType": "Bearer"
  }
}
```

### 11.3 POST /api/auth/changePassword

请求头：

```text
Authorization: Bearer <token>
```

请求体：

```json
{
  "oldPassword": "admin123",
  "newPassword": "admin12345"
}
```

约束：

- `newPassword` 最少 6 位
- 修改成功后当前 token 会立即失效，需要重新登录

成功响应：

```json
{
  "code": 0,
  "message": "ok",
  "data": {
    "passwordChanged": true,
    "loggedOut": true
  }
}
```
