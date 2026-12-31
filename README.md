# WeCom-Reception

**无域名部署**：默认主动轮询，无须开启入站端口。测试电脑用 `WeCom-Archive.exe`；生产选 Windows x64 `WeCom-Server.exe` 或 Linux x86_64 / aarch64 发行包。见[服务器部署与测试切换指南](docs/server.md)。Linux 打包使用 `python -m archive.linux_package`（Python 3.11+，先安装 `deploy/requirements.txt`）。

**已购买会话内容存档服务版？** 直接运行独立的 Windows x64 `WeCom-Archive.exe`，使用企业自有官方 SDK，不依赖 PC 企微、原采集器或第三方组件。支持本地生成和备份密钥、事件服务器、定时增量拉取、按群筛选与加密保存。请先看[管理后台四项设置和联调](docs/archive.md)。下文旧版诊断模式不适用于此入口。

**北极熊原生回调（可选）**：在「实时消息」点「复制回调」启用本次接收，再将完整地址粘贴到同机北极熊对应授权账号的「设置 → 连接、回调与加密 → 原生回调地址」，开启并更新当前企微。请先备份原有回调配置，勿覆盖其他业务。每次启动收件箱需再次点击启用；同一 Windows 用户和端口复用凭据管理器中的地址。地址包含独立写入凭据，请勿分享或公开截图。回调只接受本机解码后的 JSON，不支持加密信封；不要降低企业要求的安全设置。只在有权处理的会话上使用。不会转发给 Java。回调和手动示例来源分开标注。

**群消息与附件**：首次打开「发送群消息」时自动填写唯一的企微本机候选端口。请与北极熊「企微管理」中的实例 HTTP 端口核对（不是收件箱的 18080，8989 只是示例）。加载群列表，按名称和群 ID 选择单个群。填写文本后核对账号、群和正文，确认才发送。接口受理并非送达；结果不明请先看群内记录，不自动重试。加载群列表或「验证并应用」成功后，本次运行的下载使用该端口；未指定时尝试唯一候选，账号不匹配时拒绝操作。多实例或端口变更时请手动填写并重新验证。

新收到的图片、视频、文件可在详情手动下载。图片、视频和部分文档使用系统默认程序查看，其他附件通过文件夹查看；仅打开可信来源的文件。位置为 Windows 下载目录下的 `WeCom-Reception`，未确认完整时保留 `.part`，未知或可执行扩展名保存为 `.bin`。下载参数仅随最近 500 条记录保留在内存，不出现在历史接口；清空列表不删除已下载文件。旧版收到的消息需重新接收。操作依赖已授权的本机北极熊实例，不依赖 Java。

**本地收件箱**：运行 `wecom-reception-collector.exe --local-only` 直接进入「实时消息」，无需 Java、绑定码或企业微信。不会连接平台、加载客户端组件或开启 IPC，不能同时指定回调。点击「插入示例」预览；本机应用可用下方接口提交授权消息。管理界面的「服务概览 → 复制令牌」提供本地 Bearer 凭据。普通启动时也可打开「实时消息」。

- `POST /api/v1/messages/receive`：仅加入本地收件箱，不发送给聊天对象或后台。必填字符串 `msg_id`、`conversation_id`、`conversation_type`（`group` / `direct`）、`sender_id`、`msg_type`，文本必填 `content`（最多 32768 UTF-8 字节）。可附 `account_id`、`conversation_name`、`sender_name`、`timestamp`（Unix 秒）。
- `GET /api/v1/messages/history`：返回 `messages` 数组，最新在前。两个接口均需 `Authorization: Bearer <令牌>`。按账号、会话、消息 ID 去重，内存仅保留最近 500 条，退出即清空。`source=sample` 为手动示例，非真实聊天。暂停只冻结显示。

```powershell
$headers=@{Authorization='Bearer '+(Get-Clipboard -Raw).Trim()}
$message=@{msg_id='test-1';conversation_type='group';conversation_id='g1';conversation_name='测试群';sender_id='u1';sender_name='小林';msg_type='text';content='这条消息只出现在本地收件箱。'}
Invoke-RestMethod http://127.0.0.1:18080/api/v1/messages/receive -Method Post -Headers $headers -ContentType 'application/json' -Body ([Text.Encoding]::UTF8.GetBytes(($message | ConvertTo-Json)))
```

**对接 wechat-message-platform**：见 [平台模式配置与测试](docs/platform.md)。显式设置 `WECOM_PLATFORM_URL` 后改用独立采集端绑定与心跳协议，仅转发由本地授权来源提交的登记群文本，不自动读取企业微信，不代发。未设置则保持原诊断模式。

企业微信消息接收器：连接本机已登录的企业微信 PC 客户端，接收私聊/群聊消息并转发给业务后台，同时提供 HTTP 接口向指定会话（包括群聊）发送消息。

定位与 WeChat-Reception 对应：采集端只负责连接客户端、收发消息和提供接口，业务逻辑（入库、AI 回复、审核）放在 Java 后台一侧。

## 当前状态（v0.1.10，开发中）

- 目标企业微信版本：**5.0.16.6016**（当前最新版，32 位客户端）。
- 已完成：采集端 exe（进程检测、DLL 注入、IPC 管道、HTTP 接口、事件回调）、注入端 helper.dll 框架（连接校验、模块枚举诊断、版本档案、指令 ack）。
- **尚未完成：5.0.16.6016 的收/发 Hook 点定位。** 当前版本注入后为诊断模式，能回传企微版本与模块清单；发送接口会明确返回 `PROFILE_HOOK_NOT_READY`，不会假装发送成功。Hook 点需在 Windows 真机上侦察定位并通过全模块回归后启用。

## 技术选型

C++17 + CMake，Win32 构建（企业微信客户端为 32 位），静态链接 CRT：单 exe + 单 dll 分发，无运行库依赖，内存占用小。Hook 库用 MinHook，JSON 用 nlohmann/json，均由 CMake 拉取，不 vendoring 第三方代码。

## 设计原则

- 只操作本机已登录、本人有权使用的企业微信账号，不破解认证、不绕过访问控制。
- 按企业微信精确版本做适配档案；未知版本直接拒绝启用 Hook，绝不猜地址硬连。
- 适配改动连带回归全部模块：连接、登录状态、接收（文本/图片/语音/视频/文件/表情/链接）、发送（文本/@/图片/文件）、联系人与群列表、发送回执。
- 采集端与后台之间用带令牌的本地 HTTP 接口，事件带消息 ID 可去重，发送带请求 ID 可对账。

## 架构

```
企业微信 PC 客户端 (WXWork.exe, 32 位)
  └─ wecom-reception-helper.dll（注入，版本档案决定 Hook 点）
        │  命名管道 IPC（令牌校验，行分隔 JSON，指令带 request_id 回 ack）
  wecom-reception-collector.exe（采集端）
        │  HTTP 127.0.0.1：状态查询 / 发送接口 / 事件回调推送
  Java 后台
```

详细设计见 `docs/architecture.md`，接口协议见 `docs/protocol.md`，实施计划见 `docs/roadmap.md`。

## 使用

1. 先启动企业微信并登录。
2. 双击单个 exe 打开原生仪表盘。默认自动检测企业微信并加载组件；仅预览界面请加 `--no-inject`。概览显示进程、本地接口和最近回调状态；运行日志支持滚轮翻阅、异常筛选、暂停和清空，最多保留 300 条。暂停仅冻结显示。
3. 在本地接口卡片点击“复制令牌”，用 `GET http://127.0.0.1:18080/api/v1/status`（带 `Authorization: Bearer <令牌>`）查状态。令牌不再打印到日志；使用 `--no-gui` 时请显式指定 `--token` 并保护启动参数。
4. 发送：`POST http://127.0.0.1:18080/api/v1/messages/send`，参数见 `docs/protocol.md`。
5. 可选参数：`--port`、`--token`、`--callback-url http://127.0.0.1:8080/wecom/event`、`--helper <dll路径>`、`--no-inject`。

## 构建

Windows + Visual Studio 2022（安装“使用 C++ 的桌面开发”和 Windows SDK）+ CMake 3.21 以上。首次配置需联网获取依赖。界面使用 Windows 自带 GDI+，无需 Node 或 WebView2：

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A Win32
cmake --build build --config Release
# 可选：只预览界面，不加载客户端组件
.\build\Release\wecom-reception-collector.exe --no-inject
```

打 `v*` 标签后 GitHub Actions 构建原 Win32 采集器、独立 x64 存档客户端、Windows Server 与 Linux 包及校验清单。构建两个 Windows 存档入口可用 `pwsh -File archive/build.ps1`，依赖 Windows x64 Python 3.13（含 Tk）。

## 许可证

MIT。MinHook 为 BSD 许可证、nlohmann/json 为 MIT 许可证，构建时由 CMake 拉取。
