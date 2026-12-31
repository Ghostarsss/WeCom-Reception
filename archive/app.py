"""Windows x64 GUI for the enterprise's own WeCom audit SDK."""
import base64
import ctypes
import os
import queue
import secrets
import sys
import tempfile
import time
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox, simpledialog, ttk

from cryptography.hazmat.primitives import serialization as ser
from cryptography.hazmat.primitives.asymmetric import rsa

from archive.events import Receiver
from archive.finance import Finance
from archive.store import Store
from archive.sync import Worker, sdk_file, summary
from archive.settings import DEFAULT_DLL, check, port, private_bytes, public_text

BLUE = '#2855c5'
INK = '#182d50'
MUTED = '#47627d'
ROOT = Path(os.environ['LOCALAPPDATA']) / 'WeCom-Reception' / 'Archive'


class App:
    def __init__(self, root, store):
        self.root, self.store = root, store
        self.worker = self.receiver = None
        self.events = queue.SimpleQueue()
        self.fields = {}
        self.saved = store.load()
        self.keys = self.saved.get('keys', {}).copy()
        self.last = None
        self.messages = []
        root.title('WeCom Reception   /   企业会话存档 · 服务版')
        root.geometry('960x700')
        root.minsize(820, 610)
        root.tk.call('tk', 'scaling', min(1.4, root.winfo_screenheight() / 560))
        root.configure(bg='#edf2fa')
        root.option_add('*Font', '{Microsoft YaHei UI} 10')
        st = ttk.Style(root)
        st.theme_use('clam')
        st.configure('.', font=('Microsoft YaHei UI', 10), background='white', foreground=INK)
        st.configure('TButton', padding=(12, 6), borderwidth=0, background='#e9f0ff', foreground=BLUE)
        st.map('TButton', background=[('active', '#cfddff')])
        st.configure('Go.TButton', background=BLUE, foreground='white')
        st.map('Go.TButton', background=[('active', '#1743aa')])
        st.configure('TNotebook', borderwidth=0, background='#edf2fa')
        st.configure('TNotebook.Tab', padding=(17, 9), background='#edf2fa', foreground=MUTED)
        st.map('TNotebook.Tab', background=[('selected', 'white')], foreground=[('selected', BLUE)])
        st.configure('Treeview', rowheight=30, fieldbackground='white')
        st.configure('Treeview.Heading', background='#edf3fe', padding=6)
        st.configure('TEntry', padding=5)
        header = tk.Frame(root, bg=INK, padx=24, pady=16)
        header.pack(fill='x')
        tk.Label(header, text='WeCom   /   群聊存档', fg='white', bg=INK,
                 font=('Microsoft YaHei UI', 16, 'bold')).pack(side='left')
        self.state = tk.Label(header, bg=INK, fg='#a9ece9')
        self.state.pack(side='right')
        self.note = tk.Label(root, anchor='w', bg='#edf2fa', fg=MUTED, padx=22, pady=8,
                             text='先在企微管理后台设置开启范围，并核对可信出口 IP。配置只保存在本机。')
        self.note.pack(side='bottom', fill='x')
        controls = tk.Frame(root, bg='#edf2fa', padx=20)
        controls.pack(side='bottom', fill='x')
        self.buttons(controls, [('保存配置', self.save), ('同步一次', lambda: self.start(True)),
                                ('开始持续同步', self.start), ('停止全部', self.stop)])
        tabs = ttk.Notebook(root)
        tabs.pack(fill='both', expand=True, padx=20, pady=12)
        self.tabs = tabs
        account, keys, callback, inbox, logs = [self.page(s) for s in
            ('01   企业与范围', '02   消息密钥', '事件服务器（可选）', '群聊记录', '同步日志')]
        self.title(account, '服务版   /   默认主动拉取，无需域名、入站端口或自备证书')
        self.row(account, '企业 ID  ·  CorpID', 'corp')
        self.row(account, '存档 Secret', 'secret', hidden=True)
        self.row(account, '开启范围备注', 'scope')
        self.row(account, '可信公网 IP 备注', 'ip')
        self.hint(account, '以上两项备注不改变授权。请在企微管理端选择存档成员，并添加此电脑或服务器的公网出口 IP。')
        self.row(account, '同步间隔（秒）', 'interval', '30')
        self.row(account, '群 ID 白名单', 'rooms')
        self.hint(account, '留空保存授权范围内所有可取的群聊；多个 roomid 用逗号分隔。私聊和未选群不保存，断点仍会前进。')
        self.row(account, '官方 v4 DLL（可选）', 'dll', action=('选择', self.pick_dll))
        self.hint(account, '留空使用内置 Windows x64 SDK。企业 ID 绑定本地密钥；切换企业请使用独立 Windows 用户。')
        self.title(keys, '消息加密公钥   /   RSA 2048')
        self.row(keys, '公钥版本号', 'version', '1', action=('查看已存公钥', self.show_key))
        self.fields['version'].trace_add('write', self.clear_public)
        self.key_info = ttk.Label(keys, foreground=MUTED)
        self.key_info.pack(anchor='w', pady=5)
        self.buttons(keys, [('生成新密钥', self.generate), ('导入 PEM 私钥', self.import_key),
                            ('复制公钥', self.copy_public), ('备份加密私钥', self.backup)])
        self.pub = tk.Text(keys, height=10, wrap='char', relief='flat', background='#f2f6fd', fg=INK,
                           font=('Consolas', 10), padx=12, pady=8, state='disabled')
        self.pub.pack(fill='both', expand=True, pady=10)
        self.hint(keys, '先备份，再把完整公钥（含首尾行）粘贴到管理后台。按实际版本匹配，切勿上传私钥。换钥须保留旧版本。')
        self.title(callback, '接收事件   /   msgaudit_notify')
        self.row(callback, '公网 HTTPS 地址', 'url', action=('复制地址', lambda: self.copy('url')))
        self.row(callback, '本机监听端口', 'port', '18081')
        self.row(callback, 'Token', 'token', hidden=True, action=('复制', lambda: self.copy('token')))
        self.row(callback, 'EncodingAESKey', 'aes', hidden=True, action=('复制', lambda: self.copy('aes')))
        self.buttons(callback, [('生成回调参数', self.random_event), ('启动事件服务', self.listen), ('关闭事件服务', self.unlisten)])
        self.hint(callback, '用自己的域名配置 HTTPS 反向代理，仅转发 /wecom/audit 到 127.0.0.1 的上述端口。先启动服务再到企微验证。\n事件不含聊天正文，最短间隔 15 秒。只有启动持续同步后，事件才会唤醒拉取。')
        self.title(callback, '可选   /   转发新消息到原版本机收件箱')
        self.row(callback, '本机收件箱端口', 'inbox_port', '18080')
        self.row(callback, '本机 Bearer 令牌', 'inbox_token', hidden=True)
        self.hint(callback, '留空不转发。只向 127.0.0.1 发送新增群消息摘要，与企微回调 Token 不同。')
        self.title(inbox, '最近 500 条群聊记录   /   双击查看正文与 ID')
        self.stats = ttk.Label(inbox, foreground=MUTED)
        self.stats.pack(anchor='w', pady=8)
        self.table = ttk.Treeview(inbox, columns=('date', 'room', 'sender', 'kind', 'text'), show='headings')
        for name, label, width in zip(self.table['columns'], ['时间', '群 ID', '发送者 ID', '类型', '消息摘要'], [125, 155, 130, 65, 270]):
            self.table.heading(name, text=label)
            self.table.column(name, width=width, minwidth=50)
        bar = ttk.Scrollbar(inbox, command=self.table.yview)
        self.table.configure(yscrollcommand=bar.set)
        bar.pack(side='right', fill='y')
        self.table.pack(fill='both', expand=True)
        self.table.bind('<Double-1>', self.detail)
        self.title(logs, '运行记录   /   本次启动')
        self.log = tk.Listbox(logs, relief='flat', fg=INK, selectbackground=BLUE)
        self.log.pack(fill='both', expand=True)
        self.show_key()
        self.tick()
        root.protocol('WM_DELETE_WINDOW', self.close)

    def page(self, label):
        pane = ttk.Frame(self.tabs, padding=(20, 12))
        self.tabs.add(pane, text=label)
        return pane

    def title(self, pane, label):
        ttk.Label(pane, text=label, font=('Microsoft YaHei UI', 12, 'bold')).pack(anchor='w', pady=(3, 8))

    def hint(self, pane, label):
        ttk.Label(pane, text=label, foreground=MUTED, wraplength=745).pack(anchor='w', pady=6)

    def row(self, pane, label, name, default='', hidden=False, action=None):
        line = ttk.Frame(pane)
        line.pack(fill='x', pady=3)
        ttk.Label(line, text=label, width=21).pack(side='left')
        self.fields[name] = tk.StringVar(value=self.saved.get(name, default))
        if action:
            ttk.Button(line, text=action[0], command=action[1]).pack(side='right', padx=(6, 0))
        ttk.Entry(line, textvariable=self.fields[name], show='•' if hidden else '').pack(fill='x', expand=True)

    def buttons(self, pane, actions):
        line = ttk.Frame(pane)
        line.pack(fill='x', pady=5)
        for title, command in actions:
            ttk.Button(line, text=title, command=command,
                       style='Go.TButton' if title in ('生成新密钥', '启动事件服务', '开始持续同步') else 'TButton').pack(side='left', padx=(0, 9))

    def cfg(self):
        return dict({k: v.get().strip() for k, v in self.fields.items()}, keys=self.keys.copy())

    def save(self, mode='save'):
        c = self.cfg()
        if self.saved.get('corp') and c['corp'] != self.saved['corp'] and (self.keys or self.receiver or self.store.seq(self.saved['corp'])):
            raise ValueError('企业 ID 与本机配置不同，请使用另一个 Windows 用户隔离企业数据')
        self.version()
        check(c, mode)
        if self.receiver and any(c[k] != self.saved[k] for k in ('url', 'token', 'aes', 'port')):
            raise ValueError('请先关闭事件服务再修改回调配置')
        if self.worker and self.worker.is_alive() and c != self.saved:
            raise ValueError('请先停止同步再修改配置')
        if c != self.saved:
            with self.store.exclusive():
                self.store.save(c)
        self.saved = c
        self.report('配置已加密保存到当前 Windows 用户')
        return c

    def pick_dll(self):
        path = filedialog.askopenfilename(filetypes=[('官方 SDK', 'WeWorkFinanceSdk.dll')])
        if path:
            self.fields['dll'].set(sdk_file(path))

    def version(self):
        v = self.fields['version'].get().strip()
        if not v.isdigit() or not 1 <= int(v) <= 2147483647:
            raise ValueError('请填写正整数公钥版本号')
        return str(int(v))

    def key(self):
        pem = self.keys.get(self.version())
        if not pem:
            raise ValueError('此版本尚无密钥，请生成或导入')
        return ser.load_pem_private_key(pem.encode(), None)

    def show_key(self):
        self.key_info.config(text='本机已保存版本：' + ('、'.join(self.keys) or '无'))
        self.pub.config(state='normal')
        self.pub.delete('1.0', 'end')
        if self.version() in self.keys:
            self.pub.insert('1.0', public_text(self.key()))
        self.pub.config(state='disabled')

    def clear_public(self, *_):
        self.pub.config(state='normal')
        self.pub.delete('1.0', 'end')
        self.pub.config(state='disabled')

    def install(self, key):
        v = self.version()
        if not isinstance(key, rsa.RSAPrivateKey) or key.key_size != 2048:
            raise ValueError('只支持 RSA 2048 位私钥')
        if v in self.keys:
            raise ValueError('该版本已保存，不会覆盖。轮换请填写新的版本号')
        self.keys[v] = private_bytes(key).decode()
        try:
            self.save()
        except Exception:
            self.keys.pop(v)
            raise
        self.show_key()

    def generate(self):
        self.install(rsa.generate_private_key(public_exponent=65537, key_size=2048))

    def import_key(self):
        path = filedialog.askopenfilename(filetypes=[('PEM 私钥', '*.pem *.key')])
        if not path:
            return
        raw = Path(path).read_bytes()
        try:
            try:
                key = ser.load_pem_private_key(raw, None)
            except TypeError:
                pwd = simpledialog.askstring('导入', '私钥备份口令', show='*')
                if not pwd:
                    return
                key = ser.load_pem_private_key(raw, pwd.encode())
        except Exception:
            raise ValueError('私钥格式或口令有误') from None
        self.install(key)

    def backup(self):
        key = self.key()
        pwd = simpledialog.askstring('加密备份', '请设置不少于 12 位的独立备份口令', show='*')
        if not pwd:
            return
        if len(pwd) < 12 or pwd != simpledialog.askstring('加密备份', '请再次输入口令', show='*'):
            raise ValueError('口令太短或两次输入不一致')
        path = filedialog.asksaveasfilename(initialfile=f'archive-v{self.version()}.pem', defaultextension='.pem')
        if path:
            data = private_bytes(key, pwd.encode())
            with open(path, 'xb') as f:
                f.write(data)
            self.report('已导出加密私钥，请将口令和文件分开保管')

    def copy(self, name):
        value = self.fields[name].get().strip()
        if value:
            self.clip(value)

    def clip(self, value):
        self.root.clipboard_clear()
        self.root.clipboard_append(value)
        self.report('已复制。敏感内容使用后请清除剪贴板历史')

    def copy_public(self):
        self.show_key()
        self.clip(public_text(self.key()))

    def random_event(self):
        if self.receiver:
            raise ValueError('请先关闭事件服务')
        if (self.fields['token'].get() or self.fields['aes'].get()) and not messagebox.askyesno('更新凭据', '要替换现有回调参数吗？管理端也必须同步更新。'):
            return
        self.fields['token'].set(secrets.token_hex(15))
        self.fields['aes'].set(base64.b64encode(secrets.token_bytes(32)).decode()[:-1])

    def listen(self):
        if self.receiver:
            raise ValueError('事件服务已启动')
        c = self.save('event')
        r = Receiver(port(c['port']), c['corp'], c['token'], c['aes'], self.notify)
        try:
            r.start()
        except OSError:
            raise ValueError('本机事件端口不可用，请检查占用及代理配置') from None
        self.receiver = r
        self.report(f'本机监听 127.0.0.1:{r.port}/wecom/audit · 公网可达性请在企微验证')

    def unlisten(self):
        if self.receiver:
            self.receiver.stop()
            self.receiver = None
            self.report('事件服务已停止')

    def notify(self):
        self.events.put('收到已验证的会话存档通知')
        worker = self.worker
        if worker:
            worker.wake.set()

    def start(self, once=False):
        if self.worker and self.worker.is_alive():
            raise ValueError('正在同步，请勿重复启动')
        c = self.save('sync').copy()
        c['dll'] = c['dll'] or str(DEFAULT_DLL)
        self.worker = Worker(c, self.store, self.events.put, once)
        self.worker.start()
        self.report('正在通过官方 SDK 拉取…')

    def stop(self):
        if self.worker:
            self.worker.stop()
        self.unlisten()

    def report(self, msg):
        text = time.strftime('%H:%M:%S   ') + msg
        self.note.config(text=text)
        self.log.insert(0, text)
        self.log.delete(300, 'end')

    def tick(self):
        self.root.after(1000, self.tick)
        active = self.worker and self.worker.is_alive()
        self.state.config(text=('事件 + 轮询' if self.receiver else '主动轮询') + '     /     ' + ('同步中' if active else '同步已停止'))
        while not self.events.empty():
            self.report(self.events.get_nowait())
        corp = self.saved.get('corp', '')
        seq = self.store.seq(corp)
        if self.last != (corp, seq):
            self.messages = self.store.recent(corp)
            self.stats.config(text=f'已存 {self.store.count(corp)} 条     /     同步断点 {seq}     /     不保存私聊')
            self.table.delete(*self.table.get_children())
            for i, msg in enumerate(self.messages):
                kind, body = summary(msg)
                try:
                    stamp = time.strftime('%m-%d %H:%M:%S', time.localtime(int(msg['msgtime'])/1000))
                except (KeyError, ValueError, TypeError, OverflowError, OSError):
                    stamp = '—'
                self.table.insert('', 'end', iid=str(i), values=(stamp, msg['roomid'], msg.get('from', '系统'), kind, body[:128]))
            self.last = (corp, seq)

    def detail(self, event):
        item = self.table.identify_row(event.y)
        if item:
            msg = self.messages[int(item)]
            panel = tk.Toplevel(self.root)
            panel.title('群消息详情')
            text = tk.Text(panel, wrap='word', padx=20, pady=20, width=70, height=18)
            text.pack(fill='both', expand=True)
            text.insert('end', f"群 ID：{msg['roomid']}\n发送者：{msg.get('from', '系统')}\n消息 ID：{msg['msgid']}\n\n{summary(msg)[1]}")
            text.config(state='disabled')

    def close(self):
        self.stop()
        if self.worker and self.worker.is_alive():
            self.root.withdraw()
            self.root.after(150, self.close)
        else:
            self.root.destroy()


def main():
    ctypes.windll.user32.SetProcessDPIAware()
    root = tk.Tk()
    root.withdraw()
    if sys.argv[1:] == ['--self-test']:
        try:
            with tempfile.TemporaryDirectory() as tmp:
                app = App(root, Store(Path(tmp)))
                app.fields['corp'].set('offline-test')
                app.generate()
                assert app.store.load()['keys']['1']
                with Finance(sdk_file(str(DEFAULT_DLL)), 'offline-test', 'dummy'):
                    root.update_idletasks()
                app.close()
        except Exception:
            raise SystemExit(3) from None
        return
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.CreateMutexW.restype = ctypes.c_void_p
    mutex = kernel.CreateMutexW(None, False, 'Local\\WeComReception.Archive.v1')
    if not mutex or ctypes.get_last_error() == 183:
        messagebox.showwarning('会话存档', '存档客户端已在运行或无法取得实例锁。')
        return
    def error(_, exc, tb):
        messagebox.showerror('会话存档', str(exc) if isinstance(exc, ValueError) else '操作失败，请检查本机数据权限、端口或密钥备份文件是否已存在')
    root.report_callback_exception = error
    try:
        App(root, Store(ROOT))
    except Exception:
        messagebox.showerror('会话存档', '无法初始化，请检查当前 Windows 用户、加密配置和本地数据库。未重置数据。')
        return
    root.deiconify()
    root.mainloop()


if __name__ == '__main__':
    main()
