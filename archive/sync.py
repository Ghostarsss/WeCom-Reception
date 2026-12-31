"""One enterprise cursor. Notifications only wake up this single consumer."""
import hashlib
import json
import platform
import sys
import threading
from http.client import HTTPConnection
from pathlib import Path

from archive.finance import Finance

DLL_SHA = '20e85b03a82059afae90d4597f2f7fcd1e9f55997155ef3be3811f512d31f579'
LINUX_LIBS = {
    'x86_64': ('sdk_x86_v4_20261022.113b0111.tgz', 'd6738cc1c0182d7c89ddad8fd492fac1a6fac111a8efb32d65f9778917501cc2'),
    'aarch64': ('sdk_arm_v4_20261022.4ce4e9d4.tgz', '30f2a637d6bc0e47a81ec49d6f5d15dbe009ac5682a3c3a44d68024665f74655'),
}


def sdk_file(path):
    dll = Path(path)
    if not dll.is_absolute() or not dll.is_file():
        raise ValueError('未找到本机对应的官方 SDK v4')
    with dll.open('rb') as stream:
        digest = hashlib.file_digest(stream, 'sha256').hexdigest()
    expected = DLL_SHA if sys.platform == 'win32' else LINUX_LIBS.get(platform.machine(), ('', ''))[1]
    if digest != expected:
        raise ValueError('SDK 文件与已核对的官方 v4 版本不一致，请重新下载')
    return str(dll)


def summary(msg):
    kind = msg.get('msgtype') or msg.get('action', 'unknown')
    body = msg.get(kind) or {}
    if not isinstance(body, dict):
        body = {}
    return kind, str(body.get('content') or body.get('filename') or body.get('title') or f'[{kind}]')


def mirror(port, token, corp, msg):
    # Only the same machine's process-local inbox; no proxy or HTTP redirects.
    kind, content = summary(msg)
    data = dict(account_id=corp, msg_id=msg['msgid'], conversation_id=msg['roomid'],
                conversation_type='group', sender_id=msg.get('from') or 'system',
                msg_type=kind, content=content.encode()[:32768].decode(errors='ignore'),
                timestamp=int(msg['msgtime']) // 1000)
    con = HTTPConnection('127.0.0.1', int(port), timeout=2)
    try:
        con.request('POST', '/api/v1/messages/receive', json.dumps(data).encode(),
                    {'Authorization': 'Bearer ' + token, 'Content-Type': 'application/json'})
        return con.getresponse().status == 200
    finally:
        con.close()


def pull(client, store, cfg, stop, report):
    corp = cfg['corp']
    allowed = set(cfg.get('rooms', '').replace(',', ' ').split())
    start = cursor = store.seq(corp)
    added = 0
    failed = False
    while not stop.is_set():
        batch = client.fetch(cursor, 100)
        if not batch:
            break
        for row in sorted(batch, key=lambda item: int(item['seq'])):
            if stop.is_set():
                break
            seq = int(row['seq'])
            if seq <= cursor:
                raise RuntimeError('SDK 返回非递增序号，已停止本批')
            version = str(row['publickey_ver'])
            pem = cfg['keys'].get(version)
            if not pem:
                raise RuntimeError(f'缺少版本 {int(version)} 的私钥，请导入后重试。断点已保留')
            msg = client.decrypt(row, pem.encode('ascii'))
            room = msg.get('roomid')
            keep = bool(room and (not allowed or room in allowed))
            if keep and not msg.get('msgid'):
                msg['msgid'] = row.get('msgid') or f'seq:{seq}'
            new = store.commit(corp, seq, msg if keep else None)
            cursor = seq
            if keep and new:
                added += 1
                if cfg.get('inbox_token') and not failed:
                    try:
                        failed = not mirror(cfg['inbox_port'], cfg['inbox_token'], corp, msg)
                    except Exception:
                        failed = True
                    if failed:
                        report('本机收件箱转发失败，本批仅保留加密存档。请核对端口和令牌')
        if len(batch) < 100 or stop.wait(.3):
            break
    return added, cursor != start


class Worker(threading.Thread):
    def __init__(self, cfg, store, report, once=False):
        super().__init__(daemon=True)
        self.cfg, self.store, self.report, self.once = cfg, store, report, once
        self.done = threading.Event()
        self.wake = threading.Event()

    def stop(self):
        self.done.set()
        self.wake.set()

    def run(self):
        c = self.cfg
        try:
            with self.store.exclusive(), Finance(sdk_file(c['dll']), c['corp'], c['secret']) as client:
                while not self.done.is_set():
                    self.wake.clear()
                    try:
                        added, changed = pull(client, self.store, c, self.done, self.report)
                        if not self.done.is_set():
                            self.report(f'拉取成功 · 新增 {added} 条群记录' if changed else '拉取成功 · 暂无新增记录')
                    except RuntimeError as e:
                        self.report('同步失败：' + str(e))
                    if self.once or self.done.wait(1):
                        break
                    self.wake.wait(int(c['interval']) - 1)
        except RuntimeError as e:
            self.report('同步停止：' + str(e))
        except Exception:
            self.report('同步停止：请检查 SDK、密钥、消息格式或本机存储。未跳过失败记录')
