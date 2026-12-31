"""Linux storage key: separate, operator-readable file, never regenerate on restore."""
import json
import os
import stat

from cryptography.hazmat.primitives.ciphers.aead import AESGCM


class Vault:
    def __init__(self, path, create):
        if create:
            try:
                fd = os.open(path, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
            except FileExistsError:
                pass
            else:
                with os.fdopen(fd, 'wb') as f:
                    f.write(AESGCM.generate_key(bit_length=256))
        with os.fdopen(os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK), 'rb') as f:
            st = os.fstat(f.fileno())
            if (not stat.S_ISREG(st.st_mode) or st.st_mode & 0o077 or
                    st.st_uid != os.geteuid() or st.st_size != 32):
                raise ValueError('本地存储密钥需为当前用户所有的 32 字节文件，权限 0600')
            self.cipher = AESGCM(f.read())

    def seal(self, value):
        nonce = os.urandom(12)
        raw = json.dumps(value, ensure_ascii=False, allow_nan=False).encode()
        return nonce + self.cipher.encrypt(nonce, raw, b'wecom-store-v1')

    def open(self, data):
        return json.loads(self.cipher.decrypt(data[:12], data[12:], b'wecom-store-v1'))
