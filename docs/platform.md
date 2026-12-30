# 接入 wechat-message-platform

对照 [后台 5fc6a49 的 IngestController](https://github.com/Ghostarsss/wechat-message-platform/blob/5fc6a4937bd6ecc6b591f184bd4a7e97e33e196e/backend/src/main/java/com/wxplatform/api/IngestController.java)。使用跨机器采集端协议，不是旧版 callback，也不是 WeRC 直连或 WebSocket。只需 EXE 出站访问后台。本地仅监听 127.0.0.1。

## 首次启动（PowerShell）

1. 在后台“采集状态”新建**独立测试账号与来源实例**，关闭发送权限，生成一次性绑定码。不要重绑正在用的 WeRC 采集器。纯推送部署可设 `WERC_ENABLED=false`，混合部署不要停已有服务。
2. 在同一账号下登记测试群 `wecom_demo@chatroom` 并开启采集。后台只接收已启用群；该 ID 是测试别名，不代表真实微信会话。生产映射需管理员确认，勿复用已有微信群或开启发送。私聊、微信客服、附件和发送任务未接入。
3. 在项目根目录运行（先完成 Release 构建）：

```powershell
$env:WECOM_PLATFORM_URL='http://127.0.0.1:8080'
$env:WECOM_GROUP_MAP='{"demo-group":"wecom_demo@chatroom"}'
$env:WECOM_BIND_CODE=Read-Host '一次性绑定码'
try { Start-Process .\build\Release\wecom-reception-collector.exe } finally { Remove-Item Env:WECOM_BIND_CODE }
```

仅填站点根地址，不含 `/api/ingest`。局域网、云端使用系统信任的 HTTPS；明文仅允许 localhost 或 127.0.0.1。不跟随重定向。绑定成功后独立凭据保存在当前用户 Windows 凭据管理器的 `WeComReception/站点地址`，每站点每用户一个绑定。重启时仍需设置地址、映射，但不再传绑定码。绑定失败检查平台地址和绑定码，必要时重新生成。每 20 秒同步配置和心跳；心跳在线不等于企业微信收到消息。

## 本地授权消息源 → EXE → Java

点击界面“复制令牌”，用下列模拟消息检查测试群入库。将账号替换为后台登记值。此测试会实际提交一条消息，请使用隔离测试环境。

```powershell
$headers=@{Authorization='Bearer '+(Get-Clipboard -Raw).Trim()}
$event=@{account_id='demo';conversation_type='group';conversation_id='demo-group';msg_type='text';content='联调测试';sender_id='user1';msg_id='demo-1';position=1;timestamp=[DateTimeOffset]::UtcNow.ToUnixTimeSeconds()}
$body=[Text.Encoding]::UTF8.GetBytes(($event | ConvertTo-Json -Compress))
Invoke-RestMethod http://127.0.0.1:18080/api/v1/platform/messages -Method Post -Headers $headers -ContentType 'application/json' -Body $body
```

`position` 必须由授权来源按账号和实例持久化分配，正整数、单调递增、跨群唯一。时间戳为 Unix 秒。重试必须使用相同位置和原始内容，包括时间戳。配置映射后只允许映射中的来源群；不配置时要求群 ID 与平台登记值完全一致。两种情况都校验平台允许列表。不发送本地令牌、组件事件或非消息字段。

同步返回 `STORED`、`DUPLICATE`、`SKIPPED` 或 `QUARANTINED`；后两者不代表成功入库，请检查原因或后台隔离区。401 检查本地令牌，400 检查字段，403 检查账号、群映射和采集范围，502 结果未确认，503 未同步或配置过期。调用方负责保存进度和失败重试；仪表盘的心跳进度只表示本次启动的最大已确认位置。无可用发送通道时不领取后台 outbox，避免占用真实任务。

离线协议测试：`python tests/platform_smoke.py build/Release/wecom-reception-collector.exe`（Windows，启动临时模拟服务并清理测试凭据）。
