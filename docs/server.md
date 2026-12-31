# 无域名部署：测试电脑 → Windows Server 或 Linux

三种环境使用相同的企业微信会话内容存档服务版授权与官方 SDK v4，默认只主动向企业微信 HTTPS 出站，不用自备域名、TLS 证书、公网入站端口或事件服务器。需保留系统根证书、DNS 和外网访问。管理端须开通相应成员，完成告知同意，登记同步机器实际公网出口 IP 和 RSA 公钥。如果企业后台强制事件 URL，客户端不能绕过该开通要求。官方文档：https://developer.work.weixin.qq.com/document/path/91774 。

## 本地验证和切换

1. Windows 电脑双击 WeCom-Archive.exe，在「企业与范围」填正确的 CorpID 和存档专用 Secret。用「消息密钥」生成 RSA 2048 密钥并备份口令加密的 PEM，将完整公钥上传至企微，核对版本。已有公钥时导入对应私钥，不要重置。无域名跳过事件页。点「同步一次」再点「开始持续同步」，用已知情的其他群员发送编号文本，核查群 ID、发送人和数量。若测试电脑出口不被企微允许，直接在已获准的服务器运行 once。
2. 上线前先添加生产服务器的**实际出口 IP**，安全传输加密 PEM，口令另行保管。**沿用已登记的私钥，不要重新生成**。按实际版本导入全部仍在使用的私钥。停掉测试端，启用一个生产实例。不要同时部署两个主动采集器；跨机器没有共享锁或自动故障转移。
3. 新机器从 seq 0 拉取官方仍保留的数据，去重只在本机生效，不会迁移原数据库或超出官方窗口的历史。保留原机器和备份，切换时用相同测试消息核对两端后再下线。官方可拉取窗口有限，不要长期停机。切换完撤销测试出口权限。
4. 不设白名单会保留整个授权范围内能取到的群记录；只保留指定群时在首次同步前加 `--rooms 'roomid1,roomid2'`。过滤掉的私聊和未选群不落库，断点仍推进。命令行不对外转发、不自动下载附件、不监听事件。`status` 是本地断点，不是网络连通测试；`once` 真实连接并写库；`recent --limit 10` 仅在交互终端查看最近群消息，避免记录终端内容。`run` 默认 30 秒轮询，网络或 SDK 错误保留断点并重试，需监控持续失败。10009 查出口，10011 查系统时间和根证书，RSA/10007 查私钥版本。

## Windows Server x64

使用专用普通用户，在该用户下运行。若已在同一台服务器、同一个 Windows 用户下用图形版配好，可关闭图形版，直接执行 `once`，无须再导入。否则在有终端的 PowerShell 中执行：

```powershell
.\WeCom-Server.exe self-test
.\WeCom-Server.exe configure --pem C:\Secure\archive-v1.pem --version 1 --interval 30
.\WeCom-Server.exe once
.\WeCom-Server.exe status
.\WeCom-Server.exe recent --limit 10
.\WeCom-Server.exe run
```

`configure` 交互输入企业 ID、Secret、PEM 口令。后续再运行 `configure --interval 60` 留空 Secret 可沿用原配置。默认目录 `%LOCALAPPDATA%\WeCom-Reception\Archive`，配置与正文由当前用户 DPAPI 加密。可用 `--data D:\ArchiveData` 放在子命令前，每次一致。不要用 SYSTEM 运行其他用户的数据。

生产建议用 Windows **任务计划程序**：以配置时同一用户创建任务，选择「不管用户是否登录都要运行」、开机触发、程序填可信安装目录中 WeCom-Server.exe 的绝对路径、参数 `run`。禁用默认的运行时长限制，设置失败重启、禁止重叠实例；先停止手动 run。它是控制台任务，不是直接用 sc.exe 注册的服务。运行后检查状态与日志，需审计时在受限目录自行重定向运行日志并管理轮换。

## Linux x86_64 / aarch64（systemd）

用 `uname -m` 选择压缩包。以下以 Debian 12 x86_64、Python 3.11+、glibc 为例，非 Alpine。安装命令由管理员执行，首次安装 Python 依赖需联网。确认目标路径是专用新目录，避免覆盖旧安装。切换到压缩包所在目录：

```bash
sudo apt-get update && sudo apt-get install -y python3-venv ca-certificates
sudo useradd --system --user-group --home-dir /var/lib/wecom-archive --shell /usr/sbin/nologin wecom-archive
sudo install -d -m 755 /opt/wecom-archive
sudo install -d -m 700 -o wecom-archive -g wecom-archive /var/lib/wecom-archive /etc/wecom-archive
sudo tar --no-same-owner -xzf "WeCom-Linux-$(uname -m).tar.gz" -C /opt/wecom-archive
sudo install -m 600 -o wecom-archive -g wecom-archive ./archive-v1.pem /etc/wecom-archive/import.pem
cd /opt/wecom-archive
sudo python3 -m venv .venv
sudo .venv/bin/python -m pip install --only-binary=:all: -r deploy/requirements.txt
wcarchive() { sudo -u wecom-archive .venv/bin/python -B -m archive.server --data /var/lib/wecom-archive --key-file /etc/wecom-archive/storage.key "$@"; }
wcarchive self-test
wcarchive configure --pem /etc/wecom-archive/import.pem --version 1 --interval 30
wcarchive once
wcarchive status
wcarchive recent --limit 10
```

确认拉取正常后再启用开机启动：

```bash
sudo install -m 644 deploy/wecom-archive.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now wecom-archive
sudo systemctl status wecom-archive
sudo journalctl -u wecom-archive -n 30 --no-pager
```

轮换时先 `sudo systemctl stop wecom-archive`，使用上面的函数 `wcarchive configure --pem /安全路径/新版.pem --version 2`，再 `sudo systemctl start wecom-archive`。多次配置保留旧版；同版本拒绝覆盖。`--key-file` 是 Linux 本机 AES-GCM 存储密钥，不是 RSA 私钥。首次自动生成，限服务账户、权限 0600，丢失不可恢复。备份时停服务，将数据库与存储密钥分开加密保管。配置、私钥与正文加密；企业 ID、消息 ID、断点等索引不是密文。务必落实磁盘保护、账户权限与数据留存清理。原 PEM 备份请离线保存，导入后妥善处置服务器上的临时副本。
