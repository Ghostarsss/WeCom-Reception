import os
import sys
import ipaddress
from pathlib import Path
from urllib.parse import urlsplit
from cryptography.hazmat.primitives import serialization as ser
from archive.sync import sdk_file

DEFAULT_DLL = Path(getattr(sys, '_MEIPASS', Path.cwd() / 'build/sdkcheck/C_sdk/FinanceSdkDemo')) / 'WeWorkFinanceSdk.dll'
if sys.platform == 'linux':
    DEFAULT_DLL = Path(__file__).resolve().parent / 'libWeWorkFinanceSdk_C.so'


def check(c, mode):
    if not c['corp']:
        raise ValueError('请先填写企业 ID')
    if c['ip']:
        for ip in c['ip'].replace(',', ' ').split():
            try:
                addr = ipaddress.ip_address(ip)
            except ValueError:
                raise ValueError('请用逗号分隔单个公网出口 IP') from None
            if not addr.is_global or addr.is_multicast:
                raise ValueError('可信 IP 要填写同步机器的公网出口，不是局域网地址')
    if mode == 'event':
        url = urlsplit(c['url'])
        if (url.scheme != 'https' or not url.hostname or url.path != '/wecom/audit'
                or url.username or url.query or url.fragment):
            raise ValueError('示例：https://audit.example.com/wecom/audit（请替换为你的域名）')
        if not c['token'] or len(c['aes']) != 43:
            raise ValueError('请设置回调 Token 与 43 位 EncodingAESKey')
        port(c['port'])
    if mode == 'sync':
        if not c['secret'] or not c['keys']:
            raise ValueError('请填写存档专用 Secret，并在密钥页生成或导入私钥')
        if not c['interval'].isdigit() or not 15 <= int(c['interval']) <= 3600:
            raise ValueError('轮询间隔应在 15 到 3600 秒之间')
        if c['inbox_token']:
            port(c['inbox_port'])
        sdk_file(c['dll'] or str(DEFAULT_DLL))


def port(s):
    if not s.isdigit() or not 1 <= int(s) <= 65535:
        raise ValueError('端口应在 1 到 65535 之间')
    return int(s)


def private_bytes(key, password=None):
    encryption = ser.BestAvailableEncryption(password) if password else ser.NoEncryption()
    return key.private_bytes(ser.Encoding.PEM, ser.PrivateFormat.PKCS8, encryption)


def public_text(key):
    return key.public_key().public_bytes(ser.Encoding.PEM, ser.PublicFormat.SubjectPublicKeyInfo).decode()

