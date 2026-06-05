# 软件结构优化记录

## 目标结构

后端按嵌入式网关思路分层，减少跨层调用：

```text
main
  -> config
  -> log
  -> device_manager
  -> db
  -> local_api
  -> tcp_server
        -> parser
        -> measurement_event
        -> device_manager
        -> db
        -> upload_queue
              -> http_uploader
```

## 模块边界

### TCP Server

职责：

- 管理 socket
- 管理连接生命周期
- 收包、缓存、拆帧
- 把完整帧交给 parser

不做：

- 不拼 MES JSON
- 不直接决定上传状态
- 不直接写复杂业务字段

### Parser

职责：

- 把原始字节流解析为标准测量事件
- 保留 `raw_text` 或 `raw_hex`
- 输出 `parsed_json` 和 `extra_json`

不做：

- 不访问 SQLite
- 不访问 MES
- 不操作 Qt API

### Device Manager

职责：

- 维护设备在线态
- 维护单号和 SN
- 维护最新测量摘要
- 维护最后错误

不做：

- 不直接发 HTTP 到 MES
- 不解析设备原始协议

### DB

职责：

- 建表
- 插入测量事件
- 更新设备元数据
- 记录上传结果
- 提供查询接口

不做：

- 不处理 socket
- 不拼业务规则

### Upload Queue

职责：

- 接收待上传事件
- 执行重试
- 更新上传状态

后续优化：

- 从内存队列升级为 SQLite 持久化队列
- 程序重启后恢复未完成上传任务

### HTTP Uploader

职责：

- 只负责一次 HTTP 请求
- 返回 HTTP 状态码、响应 body、错误码

不做：

- 不决定业务是否重试
- 不直接读取设备状态

### Local API

职责：

- 给 Qt 提供接口
- 返回设备列表
- 设置单号和 SN
- 触发上传
- 查询日志和历史

不做：

- 不处理 TCP 原始报文
- 不直接解析设备协议

## 推荐新增文件

第一阶段建议新增：

| 文件 | 作用 |
| --- | --- |
| `include/measurement.h` | 标准测量事件结构 |
| `scr/measurement.cpp` | 事件工具函数、摘要生成、JSON 组装 |
| `include/text_frame_parser.h` | 文本帧 parser 接口 |
| `scr/text_frame_parser.cpp` | `BEGIN/END` 文本帧解析 |

## 第一阶段最小改造

1. `parser` 支持文本帧
2. `db` 新增 `measurement_events`
3. `devices` 扩展设备字段
4. `backend_api` 返回固定 Qt 列表字段
5. `upload_queue` 入队改为基于测量事件

## 文档记录规则

每次较大改动后，在对应文档记录：

| 文档 | 记录内容 |
| --- | --- |
| `CONTEXT.md` | 当前系统短上下文 |
| `change.md` | 工业化改造总体方案 |
| `tcp发送数据设计.md` | TCP、字段、数据库、MES 格式 |
| `docs/software_structure.md` | 软件结构和模块边界 |
| `REFACTOR_PLAN.md` | 具体阶段任务和实施记录 |

## 当前优先级

优先级从高到低：

1. 数据不丢
2. 设备能识别
3. 单号和 SN 不错绑
4. MES 上传可追踪
5. Qt 界面可操作
6. 协议扩展成本低
