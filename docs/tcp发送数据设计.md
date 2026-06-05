# TCP 发送数据设计

本文档说明当前网关如何按 `device_metadata.bindIp` 识别 TCP 设备，以及如何在本机同时模拟多台设备。

## 1. 设备绑定规则

`device_metadata.bindIp` 现在支持两种格式：

- `127.0.0.1`
- `127.0.0.1:50001`

服务端匹配顺序固定为：

1. 先拿客户端实际对端地址 `IP:port` 匹配 `bindIp`
2. 如果没命中，再回退到纯 `IP`

这意味着：

- 现场原有按纯 IP 绑定的设备不需要改配置
- 本机联调时，可以通过固定不同源端口同时模拟多台设备

## 2. 数据链路

当前链路如下：

```text
TCP 客户端发包
  -> scr/server.cpp 接受连接
  -> 先按 peerEndpoint=ip:port 查 device_metadata.bindIp
  -> 查不到再按 peerIp=ip 查 device_metadata.bindIp
  -> 根据 deviceType 选择 scr/parser.cpp 里的解析器
  -> scr/devices.cpp 更新运行态
  -> scr/db.cpp 写入 device_events
  -> /api/devices 对前端暴露最新状态
```

服务端日志会明确写出本次是按哪种方式命中：

- `Connected bindIp '127.0.0.1:50001' matched by endpoint ...`
- `Connected bindIp '127.0.0.1' matched by ip ...`

未命中时会同时打印 endpoint 和 ip，便于排查：

```text
No enabled device_metadata bindIp matched client endpoint=127.0.0.1:50001 ip=127.0.0.1
```

## 3. 当前支持的设备解析

当前解析器支持 6 类 JSON 设备和 1 类固定帧设备：

| 设备 | deviceType | TCP 示例 | latestData / measureData 映射 |
| --- | --- | --- | --- |
| 硬度计 | `HardnessTester` | `{"data1":111,"data2":122,"data3":133,"data4":144,"data5":155}` | `MAX/MIN/result/AVG/R` |
| 扭力试验机 | `TorqueTester` | `{"data1":211,"data2":222}` | `SMD/result` |
| 电子秤 | `ElectronicScale` | `{"data1":"+90.87  GS"}` | `result` |
| 粗糙度仪 | `RoughnessTester` | `{"data1":411,"data2":422}` | `λc/λs` |
| 水分测定仪 | `MoistureMeter` | `{"data1":511}` | `result` |
| 透光率检测仪 | `TransmittanceMeter` | `{"data1":611}` | `result` |
| 基迅设备 | `JX-D10` | 10 字节 CRC 帧 | `data1..data6` |

### 3.1 device_measure_fields 应如何定义

`device_measure_fields` 里应填写“解析后的最终键名”，不要再写原始 `data1/data2/...`，除非该设备最终输出本来就是 `data1..dataN`。

推荐定义如下：

| deviceType | fieldKey | displayName | valueType | 说明 |
| --- | --- | --- | --- | --- |
| `HardnessTester` | `MAX` | 最大值 | `number` | 原始 `data1` |
| `HardnessTester` | `MIN` | 最小值 | `number` | 原始 `data2` |
| `HardnessTester` | `result` | 测量结果 | `number` | 原始 `data3` |
| `HardnessTester` | `AVG` | 平均值 | `number` | 原始 `data4` |
| `HardnessTester` | `R` | 极差 | `number` | 原始 `data5` |
| `TorqueTester` | `SMD` | 扭矩值 | `number` | 原始 `data1` |
| `TorqueTester` | `result` | 判定结果 | `number` | 原始 `data2` |
| `ElectronicScale` | `result` | 称重结果 | `string` | 原始 `data1`，字符串保留原样 |
| `RoughnessTester` | `λc` | 截止波长 λc | `number` | 原始 `data1` |
| `RoughnessTester` | `λs` | 截止波长 λs | `number` | 原始 `data2` |
| `MoistureMeter` | `result` | 水分值 | `number` | 原始 `data1` |
| `TransmittanceMeter` | `result` | 透光率 | `number` | 原始 `data1` |
| `JX-D10` | `data1` | 数据1 | `number` | 固定帧解析结果 |
| `JX-D10` | `data2` | 数据2 | `number` | 固定帧解析结果 |
| `JX-D10` | `data3` | 数据3 | `number` | 固定帧解析结果 |
| `JX-D10` | `data4` | 数据4 | `number` | 固定帧解析结果 |
| `JX-D10` | `data5` | 数据5 | `number` | 固定帧解析结果 |
| `JX-D10` | `data6` | 状态字节 | `number` | 固定帧第 8 字节 |

## 4. 手工发包脚本

仓库提供手工脚本：

```powershell
python .\pytest\tcp_json_client.py --preset hardness
```

脚本支持：

- `--preset`
- `--payload`
- `--payload-hex`
- `--source-ip`
- `--source-port`

### 4.1 纯 IP 回归

数据库把设备配置成：

```text
bindIp=127.0.0.1
```

直接发包即可：

```powershell
python .\pytest\tcp_json_client.py --preset hardness
```

### 4.2 单设备 `IP:port` 命中

数据库把设备配置成：

```text
bindIp=127.0.0.1:50001
```

客户端必须绑定相同本地源端口：

```powershell
python .\pytest\tcp_json_client.py --preset hardness --source-ip 127.0.0.1 --source-port 50001
```

如果 PowerShell 返回 `WinError 10048`，说明这个本地源端口当前不可用。直接换一个没占用的端口，并把数据库里的 `bindIp` 改成同一个端口即可。

### 4.3 本机多设备并发模拟

推荐约定：

- 设备 A: `127.0.0.1:50001`
- 设备 B: `127.0.0.1:50002`
- 设备 C: `127.0.0.1:50003`

示例：

```powershell
python .\pytest\tcp_json_client.py --preset hardness --source-ip 127.0.0.1 --source-port 50001
python .\pytest\tcp_json_client.py --preset scale --source-ip 127.0.0.1 --source-port 50002
python .\pytest\tcp_json_client.py --preset jx_d10 --source-ip 127.0.0.1 --source-port 50003
```

说明：

- JSON 设备只要源端口和 `bindIp` 配置一致即可
- `JX-D10` 除了 endpoint 匹配，还会读取帧内第 1 字节作为 `deviceCode`
- 如果要手工测试特定 `deviceCode` 的 `JX-D10`，请用 `--payload-hex` 自己传完整 10 字节帧
- 示例里的 `50001/50002/50003` 只是推荐端口，不是强制值；如果本机端口被占用，可以换成任意其他空闲端口

## 5. 推荐的数据库配置方式

示例：把硬度计绑定到本机 50001 端口

```sql
INSERT INTO device_metadata(deviceCode, deviceId, deviceType, bindIp, enabled, updated_at)
VALUES(240, 'HT-AUTO-240', 'HardnessTester', '127.0.0.1:50001', 1, datetime('now'))
ON CONFLICT(deviceCode) DO UPDATE SET
  deviceId='HT-AUTO-240',
  deviceType='HardnessTester',
  bindIp='127.0.0.1:50001',
  enabled=1,
  updated_at=datetime('now');
```

如果要保留纯 IP 回退设备，也可以同时配一条：

```sql
INSERT INTO device_metadata(deviceCode, deviceId, deviceType, bindIp, enabled, updated_at)
VALUES(220, 'HT-IP-220', 'HardnessTester', '127.0.0.1', 1, datetime('now'))
ON CONFLICT(deviceCode) DO UPDATE SET
  deviceId='HT-IP-220',
  deviceType='HardnessTester',
  bindIp='127.0.0.1',
  enabled=1,
  updated_at=datetime('now');
```

这时同一来源 `127.0.0.1:50001` 会优先命中 endpoint 行，不会落到纯 IP 回退行。

### 5.1 device_measure_fields 推荐初始化

如果你要把测试设备的字段字典一并补齐，可以直接执行下面这组 SQL：

```sql
DELETE FROM device_measure_fields
WHERE deviceId IN (
  'HT-AUTO-240',
  'TQ-AUTO-241',
  'SC-AUTO-242',
  'RF-AUTO-243',
  'MS-AUTO-244',
  'TM-AUTO-245',
  'JX-AUTO-246'
);

INSERT INTO device_measure_fields(deviceId, fieldKey, displayName, unit, valueType, sortOrder, enabled, updated_at) VALUES
('HT-AUTO-240', 'MAX',    '最大值',      '', 'number', 10, 1, datetime('now')),
('HT-AUTO-240', 'MIN',    '最小值',      '', 'number', 20, 1, datetime('now')),
('HT-AUTO-240', 'result', '测量结果',    '', 'number', 30, 1, datetime('now')),
('HT-AUTO-240', 'AVG',    '平均值',      '', 'number', 40, 1, datetime('now')),
('HT-AUTO-240', 'R',      '极差',        '', 'number', 50, 1, datetime('now')),

('TQ-AUTO-241', 'SMD',    '扭矩值',      '', 'number', 10, 1, datetime('now')),
('TQ-AUTO-241', 'result', '判定结果',    '', 'number', 20, 1, datetime('now')),

('SC-AUTO-242', 'result', '称重结果',    '', 'string', 10, 1, datetime('now')),

('RF-AUTO-243', 'λc',     '截止波长 λc', '', 'number', 10, 1, datetime('now')),
('RF-AUTO-243', 'λs',     '截止波长 λs', '', 'number', 20, 1, datetime('now')),

('MS-AUTO-244', 'result', '水分值',      '', 'number', 10, 1, datetime('now')),

('TM-AUTO-245', 'result', '透光率',      '', 'number', 10, 1, datetime('now')),

('JX-AUTO-246', 'data1',  '数据1',       '', 'number', 10, 1, datetime('now')),
('JX-AUTO-246', 'data2',  '数据2',       '', 'number', 20, 1, datetime('now')),
('JX-AUTO-246', 'data3',  '数据3',       '', 'number', 30, 1, datetime('now')),
('JX-AUTO-246', 'data4',  '数据4',       '', 'number', 40, 1, datetime('now')),
('JX-AUTO-246', 'data5',  '数据5',       '', 'number', 50, 1, datetime('now')),
('JX-AUTO-246', 'data6',  '状态字节',    '', 'number', 60, 1, datetime('now'));
```

验证命令：

```sql
SELECT deviceId, fieldKey, displayName, valueType, sortOrder, enabled
FROM device_measure_fields
WHERE deviceId IN (
  'HT-AUTO-240',
  'TQ-AUTO-241',
  'SC-AUTO-242',
  'RF-AUTO-243',
  'MS-AUTO-244',
  'TM-AUTO-245',
  'JX-AUTO-246'
)
ORDER BY deviceId, sortOrder, id;
```

## 6. 联调核对项

发包后优先看三层：

1. `/api/devices`
2. `.\bin\GatWayLog.txt`
3. `.\bin\gateway.db` 里的 `device_events`

建议检查：

- `latestData` 是否符合当前解析器映射
- 日志是否显示 `matched by endpoint` 或 `matched by ip`
- `device_events.remoteAddr` 是否保留了实际 `IP:port`
- `device_events.rawHex` 是否可用于回溯原始报文
