# Windows 部署方案

## 1. 目标

本文档只说明一件事：如何把当前项目整理成可部署到其他 Windows 工位机的发布包。

这里要明确一个原则：

- 源码结构和发布结构不是一回事

源码可以放在同一个仓库里，但发布产物必须按前端和后端分目录整理。

---

## 2. 源码结构约定

当前推荐源码结构：

```text
posix-http/
  scr/
  include/
  docs/
  bin/
  ui/
```

说明：

- `scr/`、`include/`、`bin/` 属于现有后端
- `ui/` 是新增 Qt 前端工程
- Qt 前端源码放在仓库内，不放到 `posix-http` 同级目录

---

## 3. 当前编译环境

### Qt 前端

- Qt：`6.10.1 mingw_64`
- Compiler：`mingw1310_64`
- Build：`qmake + mingw32-make`

### 后端

- 保持当前 `CMake` 构建
   
说明：

- 前端和后端可以使用不同构建系统
- 两者只要保持独立 exe，就不会因为源码在同一仓库而冲突

真正要注意的是运行时 DLL 混放问题。

---

## 4. 为什么发布时必须分目录

前后端都使用 MinGW 相关运行库时，如果把所有 DLL 堆在同一个目录，容易出现以下问题：

- Qt 前端加载到后端那套运行库
- 后端加载到 Qt 前端那套运行库
- `libstdc++`、`libgcc`、`libwinpthread` 版本不一致
- 程序启动失败或运行异常

所以发布时必须分目录：

- `release/ui/`
- `release/backend/`

这样每个 exe 优先加载自己目录下的 DLL，冲突风险最低。

---

## 5. 推荐发布结构

```text
release/
  ui/
    gateway-ui.exe
    Qt6Core.dll
    Qt6Gui.dll
    Qt6Widgets.dll
    ...
  backend/
    posix.exe
    libcurl.dll
    sqlite3.dll
    mosquitto.dll
    cjson.dll
    ...
    bin/
      config.ini
      gateway.db
      GatWayLog.txt
```

说明：

- `ui/` 放 Qt 前端程序和 Qt 相关 DLL
- `backend/` 放后端程序和后端依赖 DLL
- 后端配置、数据库、日志文件继续放在后端目录下管理

---

## 6. 构建与整理步骤

### 6.1 编译 Qt 前端

- 用 Qt Creator 打开 `ui/gateway-ui.pro`
- 选择 `Qt 6.10.1 mingw_64`
- 构建 Release 版本

### 6.2 编译后端

- 按当前后端既有方式执行 CMake 构建
- 生成 `posix.exe`

### 6.3 整理发布目录

- 创建 `release/ui/`
- 创建 `release/backend/`
- 将 `gateway-ui.exe` 和 Qt DLL 放入 `release/ui/`
- 将 `posix.exe` 和后端 DLL 放入 `release/backend/`
- 将 `bin/config.ini`、数据库、日志目录放到 `release/backend/` 下

---

## 7. 启动约定

现场运行时遵循以下约定：

- 操作员只启动前端
- 后端由前端隐藏拉起
- 不要求操作员手工启动 `posix.exe`

前端启动逻辑：

1. 先请求 `GET /api/health`
2. 若后端未启动，则优先按相对路径拉起 `release/backend/posix.exe`
3. 开发联调时也允许按仓库相对路径查找 `bin/posix.exe`
4. 健康检查通过后，再请求 `GET /api/auth/status`
5. 根据状态进入初始化管理员页、登录页或主界面

要求：

- 后端启动时不能弹出控制台窗口
- 前端本地只保存 token，不保存明文密码

---

## 8. 配置与部署步骤

把发布包部署到其他 Windows 机台时，按下面步骤执行：

1. 复制整个 `release/` 目录到目标机台
2. 根据现场修改 `release/backend/bin/config.ini`
3. 确认目标机台防火墙和端口策略不拦截本地程序运行
4. 启动 `release/ui/gateway-ui.exe`
5. 首次启动时初始化管理员密码
6. 登录后验证设备列表、上传、日志和上传记录

---

## 9. 运行约束

当前版本默认约束如下：

- 本地 API 仅监听 `127.0.0.1`
- 不作为局域网共享服务发布
- 不做 Windows Service
- 不做单进程整合

---

## 10. 部署验收点

部署完成后至少验证以下内容：

- 前端可以正常启动
- 前端可以自动拉起后端
- 启动过程中不出现后端黑窗口
- 可以完成管理员初始化或登录
- 登录后可查询设备列表
- 可保存工单和 SN
- 可手动上传
- 可查看日志和上传记录

---

## 11. 结论

当前项目最稳妥的交付方式不是把前后端硬整成一个程序，而是：

- 同一仓库维护
- 前后端分开编译
- 前后端统一打包
- 前端作为唯一入口
- 发布目录前后端分离

这条路线最符合当前环境，也最适合先做出一个一般能用的版本。
