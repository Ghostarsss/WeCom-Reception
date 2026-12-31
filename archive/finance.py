"""企业微信会话内容存档 Windows / Linux C SDK v4，每个上下文独占一个句柄。"""

import base64
import ctypes as ct
import json
from pathlib import Path

from cryptography.hazmat.primitives.asymmetric import padding, rsa
from cryptography.hazmat.primitives.serialization import load_pem_private_key


def _bind(path):
    if ct.sizeof(ct.c_void_p) != 8:
        raise RuntimeError('存档 SDK 需要 64 位 Python（错误码：ARCH）')
    try:
        dll = ct.CDLL(str(Path(path).resolve(strict=True)))
        ptr, text, num = ct.c_void_p, ct.c_char_p, ct.c_int
        signatures = {
            'NewSdk': (ptr, []),
            'Init': (num, [ptr, text, text, text]),
            'DestroySdk': (None, [ptr]),
            'NewSlice': (ptr, []),
            'FreeSlice': (None, [ptr]),
            'GetContentFromSlice': (ptr, [ptr]),
            'GetSliceLen': (num, [ptr]),
            'GetChatData': (num, [ptr, ct.c_ulonglong, ct.c_uint, text, text, num, ptr]),
            'DecryptData': (num, [text, text, ptr]),
        }
        for name, (result, args) in signatures.items():
            fn = getattr(dll, name)
            fn.restype, fn.argtypes = result, args
        return dll
    except (OSError, AttributeError, ValueError, TypeError) as exc:
        code = getattr(exc, 'winerror', None) or 'DLL'
        raise RuntimeError(f'加载存档 SDK 失败，请检查 x64 C 版及依赖（错误码：{code}）') from None


def _call(fn, *args):
    try:
        return fn(*args)
    except (ct.ArgumentError, OSError, ValueError, TypeError):
        raise RuntimeError('调用存档 SDK 失败（错误码：ABI）') from None


def _check(stage, code):
    if type(code) is not int:
        raise RuntimeError('存档响应无效（错误码：FORMAT）')
    if code:
        raise RuntimeError(f'会话存档{stage}失败（错误码：{code}）')


def _text(value):
    if not isinstance(value, str) or not value or '\x00' in value:
        raise RuntimeError('存档参数无效（错误码：INPUT）')
    try:
        return value.encode('utf-8')
    except UnicodeError:
        raise RuntimeError('存档参数编码无效（错误码：INPUT）') from None


class Finance:
    def __init__(self, dll_path: str, corp: str, secret: str):
        self._corp, self._secret = _text(corp), _text(secret)
        self._dll = _bind(dll_path)
        self._sdk = None

    def __enter__(self):
        if self._sdk:
            raise RuntimeError('请勿重复进入存档上下文（错误码：STATE）')
        sdk = _call(self._dll.NewSdk)
        if not sdk:
            raise RuntimeError('创建存档句柄失败（错误码：SDK）')
        try:
            _check('初始化', _call(self._dll.Init, sdk, self._corp, self._secret, b''))
        except BaseException:
            _call(self._dll.DestroySdk, sdk)
            raise
        self._sdk = sdk
        return self

    def __exit__(self, exc_type, exc, tb):
        sdk, self._sdk = self._sdk, None
        if sdk:
            _call(self._dll.DestroySdk, sdk)

    def _response(self, stage, fn, *args):
        if not self._sdk:
            raise RuntimeError('请在存档上下文内调用（错误码：STATE）')
        dll = self._dll
        buf = _call(dll.NewSlice)
        if not buf:
            raise RuntimeError('创建存档缓冲区失败（错误码：SLICE）')
        try:
            _check(stage, _call(fn, *args, buf))
            size = _call(dll.GetSliceLen, buf)
            address = _call(dll.GetContentFromSlice, buf)
            if not address or size <= 0:
                raise RuntimeError('存档响应为空（错误码：EMPTY）')
            raw = _call(ct.string_at, address, size)
        finally:
            _call(dll.FreeSlice, buf)
        try:
            result = json.loads(raw)
        except (ValueError, RecursionError):
            raise RuntimeError('存档响应解析失败（错误码：JSON）') from None
        if not isinstance(result, dict):
            raise RuntimeError('存档响应无效（错误码：FORMAT）')
        return result

    def fetch(self, seq: int, limit: int = 100) -> list[dict]:
        if (type(seq) is not int or not 0 <= seq < 2**64 or
                type(limit) is not int or not 1 <= limit <= 1000):
            raise RuntimeError('存档序号或条数无效（错误码：INPUT）')
        data = self._response('拉取', self._dll.GetChatData, self._sdk, seq, limit, b'', b'', 30)
        _check('拉取', data.get('errcode'))
        rows = data.get('chatdata')
        if not isinstance(rows, list) or not all(isinstance(row, dict) for row in rows):
            raise RuntimeError('存档记录格式无效（错误码：FORMAT）')
        return rows

    def decrypt(self, row: dict, private_pem: bytes) -> dict:
        try:
            key = load_pem_private_key(private_pem, password=None)
            if not isinstance(key, rsa.RSAPrivateKey):
                raise ValueError
            encrypted = base64.b64decode(row['encrypt_random_key'], validate=True)
            random_key = key.decrypt(encrypted, padding.PKCS1v15())
            if not random_key or b'\x00' in random_key:
                raise ValueError
            message = _text(row['encrypt_chat_msg'])
        except Exception:
            raise RuntimeError('密钥解密失败，请检查私钥版本和记录格式（错误码：RSA）') from None
        return self._response('解密', self._dll.DecryptData, random_key, message)
