# Qt 前端对接设计

## 1. 目的

本文档只基于当前已经落地的后端能力，说明三件事：

1. 现在后端已经能做什么。
2. 现在后端可以给 Qt 前端提供什么接口和数据。
3. Qt 前端在当前阶段应该怎么设计，哪些事情前端做，哪些事情不要做。

本文档不讨论“未来理想方案”，只描述当前代码已经具备或可以直接依赖的能力。

---

## 2. 当前后端已实现的能力

当前后端是一个独立运行的本地网关进程，主要能力如下：

### 2.1 设备接入和解析

- 监听 TCP 端口接收设备数据。
- 通过客户端 IP 匹配 `device_metadata.bindIp`。
- 根据 `deviceType` 选择解析器。
- 已支持部分 JSON 测量设备和 `JX-D10` 旧帧格式。
- 解析后的业务数据会整理成 `measureData`，缓存到运行态设备信息中。

### 2.2 设备运行状态维护

- 维护设备在线/离线状态。
- 维护最近一次接收时间、最近一次样本时间。
- 维护 `inspectionNo`、`snCode`。
- 维护最新解析结果 `latestData`。
- 维护待上传数量、最后错误信息。

### 2.3 本地持久化

- 使用 SQLite 保存设备元数据。
- 保存设备事件日志。
- 保存 MES 上传记录。
- 保存上传失败后的待重试队列。
- 保存上传序号 `seq`，重启后继续递增。

### 2.4 MES 上传

- 支持通过 HTTP 上传到 MES。
- 上传内容来自“最近一次真实 TCP 解析结果”，不是前端拼装。
- 支持上传记录查询。
- 支持失败重试。
- 支持本地模拟 `/mes/deviceData` 用于联调。

### 2.5 本地 HTTP API

当前已经具备下面这些接口，Qt 可以直接使用：

- `GET /api/devices`
- `GET /api/logs`
- `POST /api/setOrder`
- `POST /api/upload`
- `GET /api/uploadRecords`
- `POST /api/retryUpload`
- `GET /api/pendingStatus`

---

## 3. 当前版本实际能实现的业务功能

基于现有代码，当前版本可以支持下面这套完整业务：

### 3.1 设备列表展示

Qt 可以展示：

- 设备编号 `deviceCode`
- 业务设备标识 `deviceId`
- 设备类型 `deviceType`
- 连接地址 `remoteAddr`
- 在线状态 `isOnline`
- 最新测量数据 `latestData`
- 工单号 `inspectionNo`
- SN 码 `snCode`
- 最近接收时间
- 最近样本时间
- 待上传数量
- 最后错误信息

### 3.2 工单和 SN 维护

Qt 可以让操作员为某台设备录入并保存：

- `inspectionNo`
- `snCode`

保存后后端会写入运行态和数据库，程序重启后仍可恢复。

### 3.3 手动触发 MES 上传

Qt 可以提供“MES 上传”按钮：

- 前端只传 `deviceId`
- 后端自动取该设备最近一次真实解析结果
- 后端自动组装 MES 报文
- 后端自动分配 `seq`
- 后端自动入上传队列并异步发送

也就是说，当前“MES 上传”按钮的合理语义是：

`手动触发一次上传`

而不是“开启该设备后续自动上传开关”。

### 3.4 上传记录查询和失败重试

Qt 可以展示：

- 每次上传的 `seq`
- 上传状态
- 上传来源 `uploadSource`
- HTTP 状态码
- MES 响应体
- 失败原因
- 重试次数
- 创建时间和更新时间

Qt 也可以对失败记录提供“重试上传”按钮。

### 3.5 日志追踪

Qt 可以查询设备事件日志，用于查看：

- 最近是否收到了 TCP 数据
- 设备状态变化
- 上传前后行为
- 异常原因

---

## 4. 当前版本不能误解的地方

这一部分前后端必须统一，否则 UI 会做偏。

### 4.1 `/api/upload` 不是前端传完整报文

前端不能自己传 `measureData`。

当前后端约束是：

- 前端只负责“触发上传”
- 后端只使用最近一次 TCP 真实解析缓存

如果设备当前没有最新测量数据，接口会直接失败。

### 4.2 保存 `inspectionNo/snCode` 不等于立即上传

`/api/setOrder` 只保存业务字段，不负责上传。

### 4.3 当前没有设备级“开启自动上传”接口

当前代码里没有正式落地下面这类接口：

- `POST /api/mesAutoUpload/start`
- `POST /api/mesAutoUpload/stop`

所以当前 Qt 按钮不应该设计成“开始自动上传/停止自动上传”。

如果要做这个能力，需要后端继续增加设备级状态开关。

### 4.4 Qt 不应该直接操作数据库或设备

Qt 当前只应通过本地 HTTP API 和后端交互，不应该：

- 直接读写 SQLite
- 直接连接 TCP 设备
- 直接请求 MES
- 自己维护上传队列

---

## 5. 后端给 Qt 前端提供什么

## 5.1 设备总览接口

接口：

```text
GET /api/devices
```

用途：

- 主设备列表
- 首页总览
- 刷新设备在线状态和最新数据

前端重点使用字段：

- `deviceCode`
- `deviceId`
- `deviceType`
- `protocolName`
- `remoteAddr`
- `latestData`
- `latestSummary`
- `hasMeasureData`
- `measureDataSource`
- `measureDataTime`
- `inspectionNo`
- `snCode`
- `lastSampleTime`
- `lastReceiveTime`
- `pendingUploadCount`
- `lastError`
- `isOnline`

前端说明：

- `latestData` 是对象，不同设备类型字段可能不同。
- 前端不要把 `latestData` 写死成固定列。
- 建议主表只显示摘要，详情区再展开 JSON 字段。

## 5.2 工单保存接口

接口：

```text
POST /api/setOrder
```

请求体：

```json
{
  "deviceId": "HT-001",
  "inspectionNo": "INSP-001",
  "snCode": "SN-001"
}
```

用途：

- 操作员保存工单号和 SN 码

前端规则：

- 设备未选中时不能提交
- 两个输入框建议都保留
- 保存成功后立即刷新设备列表

## 5.3 手动上传接口

接口：

```text
POST /api/upload
```

请求体：

```json
{
  "deviceId": "HT-001"
}
```

用途：

- 手动触发当前设备最近一次测量数据上传 MES

前端规则：

- 点击前先检查设备是否已填写 `inspectionNo` 和 `snCode`
- 点击前建议检查 `hasMeasureData=true`
- 按钮文案建议叫“上传本次数据”或“手动上传”
- 不建议叫“开启自动上传”

## 5.4 上传记录接口

接口：

```text
GET /api/uploadRecords?deviceId=HT-001&limit=100
```

用途：

- 展示 MES 上传历史
- 展示失败原因
- 定位重试状态

建议前端显示字段：

- `seq`
- `deviceId`
- `inspectionNo`
- `snCode`
- `status`
- `uploadSource`
- `retryCount`
- `httpStatus`
- `lastError`
- `createdAt`
- `updatedAt`

## 5.5 重试上传接口

接口：

```text
POST /api/retryUpload
```

请求体：

```json
{
  "seq": 1,
  "deviceId": "HT-001"
}
```

用途：

- 对某条失败上传记录重新入队

## 5.6 待上传数量接口

接口：

```text
GET /api/pendingStatus?deviceId=HT-001
```

用途：

- 查看某台设备当前待上传任务数

说明：

- 实际上 `GET /api/devices` 已经返回 `pendingUploadCount`
- 单设备详情页如果要单独刷新，也可以调用这个接口

## 5.7 日志接口

接口：

```text
GET /api/logs?deviceId=HT-001&limit=50
```

用途：

- 设备事件日志查询
- 问题排查

---

## 6. Qt 前端建议页面设计

当前阶段建议先做一个稳妥的工业工具型界面，不要一开始拆太复杂。

推荐做 4 个页面或 4 个主区域。

### 6.1 设备总览页

这是主页面，建议作为默认首页。

建议表格列：

- 在线状态
- `deviceId`
- `deviceType`
- `inspectionNo`
- `snCode`
- 最新数据摘要
- 待上传数量
- 最近接收时间
- 最后错误

建议交互：

- 点击一行，右侧显示该设备详情
- 表格 2 到 5 秒自动刷新一次
- 在线/离线状态用颜色区分
- 错误状态高亮

### 6.2 设备详情/操作区

建议放在设备总览页右侧，或者作为下方详情面板。

建议内容：

- 基础信息
  - `deviceId`
  - `deviceType`
  - `remoteAddr`
  - `isOnline`
- 工单信息编辑
  - `inspectionNo` 输入框
  - `snCode` 输入框
  - “保存”按钮
- 上传操作
  - “手动上传”按钮
  - 当前待上传数
  - 最近错误信息
- 最新测量数据
  - 用键值列表展示 `latestData`

### 6.3 上传记录页

建议提供独立页面或弹窗。

功能：

- 按设备查看上传历史
- 查看状态、失败原因、HTTP 状态、响应体
- 对失败记录执行“重试上传”

建议筛选：

- 设备
- 状态
- 时间范围

### 6.4 日志页

功能：

- 查看最近设备事件
- 查看上传异常
- 用于联调和运维排错

建议字段：

- 时间
- 设备
- 状态
- 结果
- `uploadStatus`
- `lastError`

---

## 7. Qt 前端交互流程建议

## 7.1 程序启动

Qt 启动后建议立即：

1. 调用 `GET /api/devices`
2. 渲染设备列表
3. 启动定时器，每 2 到 5 秒刷新一次

## 7.2 选择设备后

操作员点击某台设备时：

1. 在右侧展示设备详情
2. 回填当前 `inspectionNo` 和 `snCode`
3. 展示 `latestData`
4. 展示 `pendingUploadCount`
5. 展示 `lastError`

## 7.3 保存工单和 SN

流程：

1. 编辑输入框
2. 点击“保存”
3. 调用 `POST /api/setOrder`
4. 成功后刷新 `GET /api/devices`

## 7.4 手动上传

流程：

1. 选择设备
2. 确认已填写 `inspectionNo/snCode`
3. 点击“手动上传”
4. 调用 `POST /api/upload`
5. 成功后刷新：
   - `GET /api/devices`
   - `GET /api/uploadRecords`

## 7.5 失败重试

流程：

1. 在上传记录页选择失败记录
2. 点击“重试”
3. 调用 `POST /api/retryUpload`
4. 刷新上传记录列表

---

## 8. Qt 前端实现建议

### 8.1 技术选型

建议优先：

- `Qt Widgets`
- `QTableView`
- `QStandardItemModel` 或 `QAbstractTableModel`
- `QNetworkAccessManager`
- `QTimer`
- `QJsonDocument/QJsonObject/QJsonArray`

### 8.2 数据刷新策略

建议：

- 设备列表：2 到 5 秒轮询一次
- 上传记录：进入页面时加载，必要时手动刷新
- 日志页：手动刷新或 5 秒轮询

当前后端没有 WebSocket 或 SSE 推送，所以前端应采用轮询。

### 8.3 错误提示策略

建议把后端接口错误原文直接展示给操作员，例如：

- `inspectionNo and snCode must be set before upload`
- `latest measureData is not available`
- `MES uploader not ready`

这样联调效率最高。

### 8.4 `latestData` 展示方式

不要把 `latestData` 固定成一套列。

建议：

- 表格里只显示摘要或转成短字符串
- 详情区用键值对列表动态渲染

因为不同设备类型返回字段可能不同。

---

## 9. 当前阶段推荐的 Qt MVP

如果先做一个最小可用版本，建议只做下面这些：

### P0

- 设备列表页
- 设备详情区
- 保存 `inspectionNo/snCode`
- 手动上传按钮
- 上传记录页

### P1

- 日志页
- 失败重试
- 设备筛选
- 错误高亮

### P2

- 更细的统计
- 更完整的字段映射展示
- 更复杂的权限和操作日志

---

## 10. 前后端职责边界

### 后端负责

- TCP 接入
- 协议解析
- 运行态维护
- 数据库存储
- MES 报文组装
- 上传队列
- 失败重试
- 本地 API

### Qt 前端负责

- 设备状态展示
- 工单号和 SN 输入
- 手动上传触发
- 上传记录查询
- 失败重试操作
- 日志查看

### Qt 前端不负责

- 不负责解析设备协议
- 不负责拼装 MES 报文
- 不负责直接请求 MES
- 不负责直接访问 SQLite
- 不负责维护上传重试逻辑

---

## 11. 当前阶段结论

当前后端已经足够支撑一个 Qt 操作员前端 MVP，上位机前端现在可以稳定承接的核心能力是：

- 看设备
- 看最新数据
- 录工单和 SN
- 手动上传
- 查上传记录
- 失败重试
- 查日志

当前最重要的设计原则是：

- Qt 只做展示和操作
- 后端继续掌握设备接入、解析、上传和持久化
- 前后端通过本地 HTTP API 解耦

如果后续要把“MES 上传”按钮升级为“开启自动上传/停止自动上传”，那属于下一阶段后端扩展，不属于当前已实现能力。
