# 项目上下文总览

## 1. 项目定位

这是一个本地设备网关项目：

- 后端使用现有 C/C++ 程序
- 前端使用 Qt Widgets
- 前端只消费本地 HTTP API
- 设备接入、SQLite、鉴权、上传队列都在后端

当前后端继续监听：

- TCP: `127.0.0.1` 对应配置端口，默认 `16669`
- HTTP API: `127.0.0.1` 对应配置端口，默认 `9000`

## 2. 当前主链路

### 2.1 TCP 接入

```text
TCP 设备
  -> scr/server.cpp 接收连接
  -> 先按 peerEndpoint=ip:port 匹配 device_metadata.bindIp
  -> 查不到再按 peerIp=ip 匹配 device_metadata.bindIp
  -> scr/parser.cpp 按 deviceType 解析
  -> scr/devices.cpp 更新运行态
  -> scr/db.cpp 写 device_events
  -> scr/backend_api.cpp 暴露 /api/devices
```

`device_metadata.bindIp` 现在支持两种格式：

- `IP`
- `IP:port`

兼容策略固定为：

1. endpoint 优先
2. IP 回退

这保证：

- 现场原有纯 IP 绑定继续可用
- 本机可以用不同源端口同时模拟多台设备

### 2.2 鉴权

后端已完成最小单管理员鉴权：

- 固定管理员账号 `admin`
- `bootstrap` 提交 `username + password`，`login` 只提交密码
- token 存在 SQLite 的 `auth_session`
- 始终只有一个有效 token

主要接口：

- `GET /api/health`
- `GET /api/auth/status`
- `POST /api/auth/bootstrap`
- `POST /api/auth/login`
- `POST /api/auth/logout`

受保护接口必须带：

```text
Authorization: Bearer <token>
```

### 2.3 Qt 前端

当前 `ui/` 已是独立 Qt Widgets 工程，入口是：

```text
ui/gateway-ui.pro
```

前端程序名固定：

```text
gateway-ui.exe
```

前端启动逻辑：

1. 启动页先请求 `/api/health`
2. 后端不可达时尝试拉起 `posix.exe`
3. 再请求 `/api/auth/status`
4. 根据是否初始化、token 是否有效进入初始化页、登录页或主界面

前端本地只保存 token，不保存明文密码。

## 3. 当前核心模块

| 模块 | 文件 | 责任 |
| --- | --- | --- |
    

## 4. 当前解析口径

当前已支持的设备类型：

- `HardnessTester`
- `TorqueTester`
- `ElectronicScale`
- `RoughnessTester`
- `MoistureMeter`
- `TransmittanceMeter`
- `JX-D10`

当前 `latestData` / `measureData` 映射：

| deviceType | 映射 |
| --- | --- |
| `HardnessTester` | `MAX/MIN/result/AVG/R` |
| `TorqueTester` | `SMD/result` |
| `ElectronicScale` | `result` |
| `RoughnessTester` | `λc/λs` |
| `MoistureMeter` | `result` |
| `TransmittanceMeter` | `result` |
| `JX-D10` | `data1..data6` |

## 5. 本机 TCP 联调约定

当前仓库提供两个入口：

- `pytest/tcp_json_client.py`
- `pytest/test_tcp_ingest.py`

### 5.1 手工脚本

`pytest/tcp_json_client.py` 支持：

- `--preset`
- `--payload`
- `--payload-hex`
- `--source-ip`
- `--source-port`

本机多设备联调时，必须固定不同源端口。

### 5.2 自动化测试

`pytest/test_tcp_ingest.py` 当前覆盖三类场景：

1. 纯 IP 回归
2. endpoint 优先于纯 IP
3. 多设备并发 endpoint

自动化约定：

- 默认要求你手工启动 `.\bin\posix.exe`
- 直接操作 `.\bin\gateway.db`
- 会禁用当前所有 `127.0.0.1` / `127.0.0.1:*` 绑定设备
- 会重写测试范围内的 `device_metadata`
- 会新增 `device_events`
- 会替换当前 `auth_session` token
- 会先向 OS 预留全新的本地源端口，再把这个真实端口同步写入 `bindIp`，避免 Windows `TIME_WAIT` 导致的端口复用失败

## 6. 当前重要边界

- 不新增 `bindEndpoint` 数据库列
- 继续复用 `device_metadata.bindIp`
- 现场设备可以继续只配纯 IP
- 本机多设备测试通过固定源端口实现
- 不把 Qt 前端直接接入 SQLite、TCP 或 MES
- 不改变后端 CMake 构建链路
## 认证补充（2026-06）

- Bearer token 现在是固定 8 小时有效，不再永久有效
- 有效期由 `bin/config.ini` 中 `[auth].token_ttl_sec` 控制，默认 `28800`
- 每次成功登录都会覆盖当前唯一有效 token
- 已过期 token 在校验时会被视为无效
- 新增 `POST /api/auth/changePassword`
- 修改密码成功后当前 token 会立即注销，必须重新登录

## 前端修正与清空接口补充（2026-06）

- `/api/devices` 需要随设备返回 `measureFields`，来源于 `device_measure_fields` 中当前 `deviceId` 且 `enabled=1` 的字段定义。
- Qt 设备总览按 `measureFields.sortOrder` 展示所有非空测量字段；无字段定义时回退展示 `latestData` 全部非空字段。
- 设备总览测量时间优先使用 `measureDataTime`，再回退 `lastSampleTime` / `lastReceiveTime`。
- 设备详情支持多设备同时展开；选中设备的工单号和序列号在 3 秒刷新时不被后端数据覆盖。
- 设备总览工单号/序列号草稿按 `deviceId` 保存；多台设备详情同时展开时，各设备未保存输入互不覆盖。
- 上传记录页和设备日志页默认显示全部设备，并通过 `/api/devices` 中非空 `deviceId` 提供筛选项。
- 上传记录页新增 `POST /api/uploadRecords/clear`，按当前筛选范围删除 `upload_records`，但保留 `upload_queue_persist` 中仍待上传或重试的记录。
- 上传记录页在“全部设备”筛选下重试上传时，使用当前选中行内的 `deviceId`，不依赖设备总览当前选中设备。
- 上传记录页通过“详情”弹窗展示 `upload_records.payload`、`responseBody`、`httpStatus`、`status`、`lastError`，用于确认实际发送给 MES 的报文和响应；完整报文不默认写入 `GatWayLog.txt`。
- 设备日志页新增 `POST /api/logs/clear`，按当前筛选范围删除 `device_events`；单设备清空时通过 `device_metadata.deviceId` 映射到 `deviceCode`。
- `POST /api/logs/clear` 的单设备范围不再走运行态设备别名解析，必须能在 `device_metadata.deviceId` 中查到对应设备。
- TCP 原始 `rawHex` 不在前端展示；未命中设备或解析失败的数据仍通过后端日志排查。

## 时间格式统一（2026-06）

- 后端新生成的数据库时间、设备事件时间、设备运行态时间、MES/MQTT payload 时间统一使用本机北京时间 ISO8601，例如 `2026-06-01T14:31:17+08:00`。
- 历史数据库中已有的 `*.000Z` UTC 时间不迁移；从本次修改后的新写入数据开始统一。
- Qt 前端不做时区转换，继续原样展示后端返回的时间字符串。

## 设备总览卡片布局补充（2026-06）

- Qt 设备总览双列模式不再使用共享行高的 `QGridLayout` 排列设备卡片。
- 设备卡片改为左右两个独立竖向列；展开左列设备详情不会撑高或影响右列同位置卡片。
- 展开状态仍按 `deviceId` 独立保存，选中状态仍保持单选，仅作为当前编辑和联动目标。
- 设备详情中的工单号/序列号输入框获得焦点时，Qt 设备总览会暂存轮询返回的最新设备数据，不立即重建卡片；输入框失焦后再应用最后一次暂存刷新，避免编辑期间被 3 秒轮询打断。
