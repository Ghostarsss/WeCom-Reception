"""离线测试：模拟 C 导出，仅使用即时生成的测试密钥。"""

import base64
import ctypes as ct
import unittest
from unittest.mock import MagicMock, patch

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric import padding, rsa

from archive.finance import Finance


class FinanceTests(unittest.TestCase):
    def setUp(self):
        dll = self.dll = MagicMock()
        dll.NewSdk.return_value = 2**40 + 1
        dll.NewSlice.return_value = 2**40 + 2
        dll.Init.return_value = dll.GetChatData.return_value = dll.DecryptData.return_value = 0
        with patch('archive.finance.ct.CDLL', return_value=dll):
            self.client = Finance(__file__, 'test-corp', 'fake-secret')

    def respond(self, raw):
        self.buffer = ct.create_string_buffer(raw + b'unrelated')
        self.dll.GetContentFromSlice.return_value = ct.addressof(self.buffer)
        self.dll.GetSliceLen.return_value = len(raw)

    def test_fetch_uses_uint64_and_copies_exact_length(self):
        seq = 2**63 + 12
        self.respond(b'{"errcode":0,"chatdata":[{"encrypt_chat_msg":"abc"}]}')
        with self.client as api:
            self.assertEqual(api.fetch(seq), [{'encrypt_chat_msg': 'abc'}])
        dll = self.dll
        self.assertIs(dll.NewSdk.restype, ct.c_void_p)
        self.assertIs(dll.GetChatData.argtypes[1], ct.c_ulonglong)
        dll.Init.assert_called_once_with(2**40 + 1, b'test-corp', b'fake-secret', b'')
        dll.GetChatData.assert_called_once_with(2**40 + 1, seq, 100, b'', b'', 30, 2**40 + 2)
        dll.FreeSlice.assert_called_once_with(2**40 + 2)
        dll.DestroySdk.assert_called_once_with(2**40 + 1)
        with self.assertRaisesRegex(RuntimeError, 'STATE'):
            api.fetch(0)

    def test_init_failure_releases_sdk(self):
        self.dll.Init.return_value = 10011
        with self.assertRaisesRegex(RuntimeError, '10011') as error:
            with self.client:
                self.fail('不能进入上下文')
        self.assertNotIn('fake-secret', str(error.exception))
        self.dll.DestroySdk.assert_called_once()

    def test_invalid_ranges_never_reach_sdk(self):
        with self.client as api:
            for args in [(-1, 1), (2**64, 1), (1, 0), (1, 1001), (True, 1)]:
                with self.assertRaisesRegex(RuntimeError, 'INPUT'):
                    api.fetch(*args)
        self.dll.NewSlice.assert_not_called()

    def test_errors_redacted_and_slice_freed(self):
        with self.client as api:
            for code, raw, expected in [
                (10009, b'', '10009'),
                (0, b'{"errcode":40001,"errmsg":"private"}', '40001'),
                (0, b'{"errcode":"private"}', 'FORMAT'),
                (0, b'{"errcode":0,"chatdata":["private"]}', 'FORMAT'),
                (0, b'private', 'JSON'),
                (0, b'', 'EMPTY'),
            ]:
                with self.subTest(expected=expected):
                    self.dll.FreeSlice.reset_mock()
                    self.dll.GetChatData.return_value = code
                    self.respond(raw)
                    with self.assertRaisesRegex(RuntimeError, expected) as error:
                        api.fetch(0)
                    self.assertNotIn('private', str(error.exception))
                    self.dll.FreeSlice.assert_called_once()

    def test_rsa_then_three_argument_decrypt(self):
        key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
        pem = key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                serialization.NoEncryption())
        encrypted = key.public_key().encrypt(b'random-key', padding.PKCS1v15())
        row = {'encrypt_random_key': base64.b64encode(encrypted).decode(),
               'encrypt_chat_msg': 'ciphertext'}
        self.respond('{"text":"测试"}'.encode())
        with self.client as api:
            self.assertEqual(api.decrypt(row, pem), {'text': '测试'})
            self.dll.DecryptData.assert_called_once_with(b'random-key', b'ciphertext', 2**40 + 2)
            self.dll.DecryptData.return_value = 10006
            with self.assertRaisesRegex(RuntimeError, '10006'):
                api.decrypt(row, pem)
            with self.assertRaisesRegex(RuntimeError, 'RSA') as error:
                api.decrypt(row, b'private')
            self.assertNotIn('private', str(error.exception))
            self.assertEqual(self.dll.FreeSlice.call_count, 2)
