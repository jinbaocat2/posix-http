# 网关与 MES HTTP 对接接口说明


## 1. 文档说明

本文档用于说明网关与 MES 系统之间的 HTTP 数据对接方式。

网关负责接收检测设备 TCP 数据，解析后将检测结果上传至 MES。MES 负责接收数据、入库，并在响应中返回上传结果、幂等结果和漏传检查结果。

## 2. 接口概览

| 接口名称 | 方法 | 路径 | 方向 | 说明 |
| --- | --- | --- | --- | --- |
| 设备检测数据上传 | `POST` | `/mes/deviceData` | 网关 -> MES | 上传设备检测数据 |

## 3. 通用约定

| 项目 | 说明 |
| --- | --- |
| 协议 | HTTP |
| 数据格式 | JSON |
| 编码 | UTF-8 |
| 时间格式 | ISO-8601，例如 `2026-05-22T14:30:00+08:00` |
| 幂等键 | `deviceId + seq` |

### 3.1 请求头

| Header | 必填 | 示例 | 说明 |
| --- | --- | --- | --- |
| `Content-Type` | 是 | `application/json` | 请求体格式 |
| `Accept` | 建议 | `application/json` | 响应体格式 |
| `X-API-Key` | 按现场配置 | `mes-token-xxx` | 鉴权字段，如不需要可关闭 |

## 4. 设备检测数据上传

### 4.1 请求地址

```text
POST /mes/deviceData
```

实际地址由 MES 方提供，例如：

```text
http://mes-server/mes/deviceData
```

本机联调时，如果需要把网关上传目标临时指向本机模拟 MES 接口，可在 `bin/config.ini` 中配置：

```ini
[mes]
url=http://127.0.0.1:9000/mes/deviceData
```

### 4.2 请求示例

```json
{
  "deviceId": "HardnessTester",
  "seq": 101,
  "inspectionNo": "INSP-20260522-001",
  "snCode": "SN12345678",
  "timestamp": "2026-05-22T14:30:00+08:00",
  "measureData": {
    "data1": "120.5",
    "data2": "118.9",
    "data3": "119.6",
    "data4": "120.5"
  }
}
```

说明：`measureData` 内的 `data1` ~ `data4` 为通用示例字段名，当前不预设业务语义，实际字段名和数量以设备采集协议与 MES 约定为准。
网关本地的 `/api/upload` 不接受前端传入 `measureData`，上传时只会使用最近一次设备 TCP 真实解析缓存。

### 4.3 请求字段

`measureData` 字段主要根据采集数据需求确定。

| 字段 | 类型 | 必填 | 说明 |
| --- | --- | --- | --- |
| `deviceId` | string | 是 | 设备唯一标识。当前明确规定“本网关内每种类型只有一台设备”，因此可直接使用设备类型标识。 |
| `seq` | integer | 是 | 网关自增序号，用于幂等和漏传检查。 |
| `inspectionNo` | string | 是 | 检验单号。 |
| `snCode` | string | 是 | SN 码。 |
| `timestamp` | string | 是 | 数据时间。 |
| `measureData` | object | 是 | 解析后的测量数据，来源于设备 TCP 报文的真实解析缓存。 |

### 4.4 measureData 子字段说明（示例）

| 字段 | 类型 | 必填 | 说明 |
| --- | --- | --- | --- |
| `data1` | string | 建议 | 测量字段 1（通用占位字段）。 |
| `data2` | string | 建议 | 测量字段 2（通用占位字段）。 |
| `data3` | string | 建议 | 测量字段 3（通用占位字段）。 |
| `data4` | string | 可选 | 测量字段 4（通用占位字段，可按设备扩展）。 |

约定：
- `measureData` 建议仅包含对业务有意义的测量项。
- 在语义未统一前，使用 `data1`/`data2`/`data3`/`data4` 这类通用字段名。
- 后续如需语义化字段名，由 MES 与设备协议共同约定后再固定。

### 4.5 按 deviceId 的解析与映射（推荐展示方式）

实际现场中，测量值来自 TCP 客户端发送的固定格式报文。网关应先按客户端 IP 识别设备，再通过数据库中的设备绑定关系确定 `deviceId`，最后按该 `deviceId` 的固定解析规则转换为 `measureData`。

推荐在文档中维护“设备映射表”，明确每种 `deviceId` 的报文格式和字段映射关系：

| `deviceId` | TCP 原始格式（示例） | 解析后 `measureData`（示例） | 说明 |
| --- | --- | --- | --- |
| `HardnessTester` | `A:120.5;B:118.9;C:119.6` | `{"data1":"120.5","data2":"118.9","data3":"119.6"}` | 通用映射示例 |
| `TorqueTester` | `X:10.2;Y:2.1;Z:6.3` | `{"data1":"10.2","data2":"2.1","data3":"6.3"}` | 通用映射示例 |

实现约定：
- 当前阶段 `measureData` 使用通用字段名（如 `data1`/`data2`/`data3`）。
- 同一 `deviceId` 的映射规则应固定并版本化管理，避免前后端解释不一致。
- 新增设备类型时，先补充该表，再上线解析逻辑。
- 设备绑定使用纯客户端 IP，不使用 `IP:port` 作为绑定键。

## 5. MES 响应格式

### 5.1 正常成功

```json
{
  "code": 0,
  "message": "ok",
  "data": {
    "seq": 101,
    "duplicate": false,
    "missingDetected": false,
    "missingSeqList": []
  }
}
```

### 5.2 发现漏传

```json
{
  "code": 0,
  "message": "ok",
  "data": {
    "seq": 104,
    "duplicate": false,
    "missingDetected": true,
    "missingSeqList": [103]
  }
}
```

### 5.3 重复数据

```json
{
  "code": 0,
  "message": "duplicate ignored",
  "data": {
    "seq": 104,
    "duplicate": true,
    "missingDetected": false,
    "missingSeqList": []
  }
}
```

### 5.4 响应字段

| 字段 | 类型 | 必填 | 说明 |
| --- | --- | --- | --- |
| `code` | integer | 是 | `0` 表示成功，非 `0` 表示失败。 |
| `message` | string | 是 | 响应说明。 |
| `data.seq` | integer | 是 | 当前处理的序号。 |
| `data.duplicate` | boolean | 是 | 是否重复数据。 |
| `data.missingDetected` | boolean | 是 | 是否发现漏传。 |
| `data.missingSeqList` | array | 是 | 缺失的 `seq` 列表。 |

## 6. 设备唯一性约束

当前明确规定：

- 本网关内每个 `deviceId` 只有一个设备。
- 本网关内每个客户端 IP 只绑定一个设备。
- 设备绑定应使用纯 IP，例如 `192.168.1.105`，不使用 `192.168.1.105:54321` 这类 `IP:port`。

因此当前可通过“客户端 IP -> `deviceId`”的绑定关系，确定最终使用哪个 `deviceId` 和哪套 `measureData` 解析规则。

## 7. 漏传与重传说明

MES 以 `deviceId + seq` 判断数据是否连续。

如果 MES 发现缺失序号，应在当前上传响应中返回：

```json
{
  "missingDetected": true,
  "missingSeqList": [103]
}
```

网关收到后会从本地上传记录中查找对应 `seq` 的原始报文并重新上传，重传时保持原始 `seq` 不变。

## 8. 幂等要求

MES 需对 `deviceId + seq` 建立唯一约束。

如果收到重复数据，MES 不应重复入库，应返回成功并设置：

```json
{
  "duplicate": true
}
```

## 9. 设备类型示例

后续设备类型可能增加、删除或调整，以下仅为当前示例。

| 设备 | `deviceId` |
| --- | --- |
| 数显洛氏硬度计 | `HardnessTester` |
| 扭力试验机 | `TorqueTester` |
| 电子秤 | `ElectronicScale` |
| 粗糙度仪 | `RoughnessTester` |
| 水分测定仪 | `MoistureMeter` |
| 透光泽检测仪 | `TransmittanceMeter` |
