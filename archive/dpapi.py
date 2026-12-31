"""Local archive. DPAPI binds protected data to the current Windows user."""

from __future__ import annotations

import ctypes as ct
import json

class _Blob(ct.Structure):
    _fields_ = [('size', ct.c_uint32), ('data', ct.c_void_p)]


_crypt = ct.WinDLL('crypt32', use_last_error=True)
_free = ct.WinDLL('kernel32', use_last_error=True).LocalFree
_free.argtypes = [ct.c_void_p]
_free.restype = ct.c_void_p
for _fn in (_crypt.CryptProtectData, _crypt.CryptUnprotectData):
    # Both description parameters are unused (NULL); one is input, one output.
    _fn.argtypes = [ct.POINTER(_Blob), ct.c_void_p, ct.POINTER(_Blob),
                    ct.c_void_p, ct.c_void_p, ct.c_uint32, ct.POINTER(_Blob)]
    _fn.restype = ct.c_int


def _dpapi(fn, data: bytes) -> bytes:
    buf = ct.create_string_buffer(data)
    src = _Blob(len(data), ct.addressof(buf))
    dst = _Blob()
    # CRYPTPROTECT_UI_FORBIDDEN, without CRYPTPROTECT_LOCAL_MACHINE.
    if not fn(ct.byref(src), None, None, None, None, 1, ct.byref(dst)):
        raise ct.WinError(ct.get_last_error())
    try:
        return ct.string_at(dst.data, dst.size)
    finally:
        _free(dst.data)


def _seal(value: dict) -> bytes:
    raw = json.dumps(value, ensure_ascii=False, allow_nan=False).encode('utf-8')
    return _dpapi(_crypt.CryptProtectData, raw)


def _open(data: bytes) -> dict:
    return json.loads(_dpapi(_crypt.CryptUnprotectData, data))

