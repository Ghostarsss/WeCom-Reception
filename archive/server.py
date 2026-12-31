"""Headless audit puller. No public listener, callbacks or GUI dependencies."""
import argparse
import getpass
import json
import os
import signal
import sys
import tempfile
import threading
import time
from pathlib import Path

from cryptography.hazmat.primitives import serialization as ser
from cryptography.hazmat.primitives.asymmetric import rsa

from archive.finance import Finance
from archive.settings import DEFAULT_DLL, check, private_bytes
from archive.store import Store
from archive.sync import pull, sdk_file, summary


def report(text):
    print(time.strftime('%Y-%m-%d %H:%M:%S'), text, flush=True)


def configure(store, args):
    c = store.load()
    if not sys.stdin.isatty():
        raise ValueError('请使用交互终端配置，勿在命令行传递密码')
    if not c.get('corp'):
        c['corp'] = input('企业 CorpID: ').strip()
    if not c['corp']:
        raise ValueError('缺少企业 ID')
    secret = getpass.getpass('存档 Secret（留空沿用）: ').strip()
    if secret:
        c['secret'] = secret
    if not c.get('secret'):
        raise ValueError('缺少存档 Secret')
    keys = c.setdefault('keys', {})
    if args.pem:
        if args.version in keys:
            raise ValueError('该版本已存在，不覆盖原密钥')
        raw = args.pem.read_bytes()
        pwd = getpass.getpass('PEM 私钥口令（未加密时留空）: ')
        try:
            key = ser.load_pem_private_key(raw, pwd.encode() if pwd else None)
        except Exception:
            raise ValueError('私钥格式或口令错误') from None
        if not isinstance(key, rsa.RSAPrivateKey) or key.key_size != 2048:
            raise ValueError('需要与后台对应的 RSA 2048 私钥')
        keys[args.version] = private_bytes(key).decode()
    if not keys:
        raise ValueError('首次配置请用 --pem 导入桌面端备份的对应私钥')
    c['interval'] = str(args.interval or c.get('interval', 30))
    c['rooms'] = args.rooms if args.rooms is not None else c.get('rooms', '')
    c.setdefault('ip', '')
    c.setdefault('dll', '')
    c.setdefault('inbox_token', '')
    check(c, 'sync')
    store.save(c)
    report(f"已保存，密钥版本 {', '.join(keys)}；轮询间隔 {c['interval']} 秒")


def service(store, cfg, once, stop):
    # Recreate the native context after errors. Never log the raw SDK response.
    with store.exclusive():
        while not stop.is_set():
            try:
                with Finance(sdk_file(cfg['dll']), cfg['corp'], cfg['secret']) as client:
                    while not stop.is_set():
                        count, _ = pull(client, store, cfg, stop, report)
                        if stop.is_set():
                            return 0
                        report(f"同步成功：新增 {count} 条，断点 {store.seq(cfg['corp'])}")
                        if once or stop.wait(int(cfg['interval'])):
                            return 0
            except RuntimeError as exc:
                report(f'同步失败：{exc}，保留断点')
                if once:
                    return 1
                stop.wait(int(cfg['interval']))
    return 0


def main():
    if not sys.stdout.isatty():
        sys.stdout.reconfigure(encoding='utf-8')
    base = (Path(os.environ['LOCALAPPDATA']) / 'WeCom-Reception' / 'Archive'
            if os.name == 'nt' else Path.home() / '.local/share/wecom-archive')
    parser = argparse.ArgumentParser(description='企业微信服务版 · 无入站端口的群消息同步')
    parser.add_argument('--data', type=Path, default=base, help='数据目录')
    parser.add_argument('--key-file', type=Path, help='Linux 本地加密密钥路径（与 RSA 私钥不同）')
    actions = parser.add_subparsers(dest='command', required=True)
    config = actions.add_parser('configure', help='交互配置企业及凭证')
    config.add_argument('--pem', type=Path, help='从桌面端导出的私钥备份')
    config.add_argument('--version', default='1', help='本次导入的密钥版本号')
    config.add_argument('--interval', type=int, help='轮询秒数 15–3600')
    config.add_argument('--rooms', help='逗号分隔的群 ID，空字符串表示所有授权群')
    actions.add_parser('self-test', help='离线检查 SDK 和存储')
    actions.add_parser('status', help='只显示本地数量及断点')
    actions.add_parser('once', help='拉取到当前进度并退出')
    actions.add_parser('run', help='持续增量拉取')
    recent = actions.add_parser('recent', help='在终端查看最近的群聊内容，勿用于服务日志')
    recent.add_argument('--limit', type=int, default=10)
    args = parser.parse_args()
    if os.name != 'nt':
        os.umask(0o077)
    elif args.key_file:
        parser.error('Windows 固定使用当前账号的 DPAPI')
    if args.command == 'self-test':
        with tempfile.TemporaryDirectory() as tmp:
            s = Store(Path(tmp))
            with Finance(sdk_file(DEFAULT_DLL), 'offline-test', 'dummy'):
                s.save({'ok': True})
                if Store(Path(tmp)).load() != {'ok': True}:
                    return 1
        report('离线自检成功：SDK 初始化、加密配置读写正常。未验证线上凭证')
        return 0
    if args.command != 'configure' and not (args.data / 'archive.sqlite3').is_file():
        raise ValueError('没有找到配置，请确认数据目录或先执行 configure')
    store = Store(args.data, args.key_file)
    if args.command == 'configure':
        if not args.version.isdecimal() or not 0 < int(args.version) <= 2147483647:
            parser.error('版本号须为正整数')
        args.version = str(int(args.version))
        if args.interval is not None and not 15 <= args.interval <= 3600:
            parser.error('间隔应为 15–3600 秒')
        with store.exclusive():
            configure(store, args)
        return 0
    cfg = store.load()
    if not cfg.get('corp'):
        raise ValueError('请先执行 configure')
    corp = cfg['corp']
    if args.command == 'status':
        report(f'本地已存 {store.count(corp)} 条，断点 {store.seq(corp)}，不代表服务在线')
        return 0
    if args.command == 'recent':
        if not sys.stdout.isatty() or not 1 <= args.limit <= 500:
            parser.error('请在交互终端中查看 1–500 条消息')
        for m in store.recent(corp, args.limit):
            print(json.dumps([m.get('msgtime'), m['roomid'], m.get('from'), *summary(m)], ensure_ascii=False))
        return 0
    cfg['dll'] = cfg.get('dll') or str(DEFAULT_DLL)
    cfg['inbox_token'] = ''  # no desktop forwarding in service mode
    check(cfg, 'sync')
    stop = threading.Event()
    for sig in (signal.SIGINT, signal.SIGTERM):
        signal.signal(sig, lambda *_: stop.set())
    return service(store, cfg, args.command == 'once', stop)


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (ValueError, RuntimeError) as error:
        report(str(error))
        sys.exit(2)
    except KeyboardInterrupt:
        sys.exit(130)
    except Exception:
        report('启动或同步失败：检查服务用户、数据目录、密钥权限、SDK 与存储空间。未输出敏感数据')
        sys.exit(2)
