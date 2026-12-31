"""Local HTTP integration tests; no WeCom account or archive SDK required."""

import base64
import hashlib
import http.client
import threading
import unittest
from urllib.parse import urlencode

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

from archive.events import Receiver


KEY = bytes(range(32))
CONFIG = ('ww123', 'test-token', base64.b64encode(KEY).decode().rstrip('='))
EVENT = (b'<xml><ToUserName><![CDATA[ww123]]></ToUserName>'
         b'<MsgType>event</MsgType><Event>msgaudit_notify</Event></xml>')


def encrypt(payload, recipient=b'ww123', bad_padding=False):
    frame = bytes(range(16)) + len(payload).to_bytes(4, 'big') + payload + recipient
    n = 32 - len(frame) % 32
    frame += bytes([0 if bad_padding else n]) * n
    cipher = Cipher(algorithms.AES(KEY), modes.CBC(KEY[:16])).encryptor()
    return base64.b64encode(cipher.update(frame) + cipher.finalize()).decode()


class TestReceiver(unittest.TestCase):
    def setUp(self):
        self.called = threading.Event()
        self.release = threading.Event()

        def notify():
            self.called.set()
            self.release.wait(5)

        self.receiver = Receiver(0, *CONFIG, notify)
        self.receiver.start()
        self.addCleanup(self.receiver.stop)
        self.addCleanup(self.release.set)

    def request(self, encrypted, method='POST', path='/wecom/audit', invalid=False, body=None):
        params = {'timestamp': '1680000000', 'nonce': '98765'}
        signed = ''.join(sorted([CONFIG[1], encrypted, *params.values()]))
        params['msg_signature'] = 'invalid' if invalid else hashlib.sha1(signed.encode()).hexdigest()
        if method == 'GET':
            params['echostr'] = encrypted
        elif body is None:
            body = f'<xml><ToUserName>ww123</ToUserName><Encrypt><![CDATA[{encrypted}]]></Encrypt></xml>'
        conn = http.client.HTTPConnection('127.0.0.1', self.receiver.port, timeout=2)
        try:
            conn.request(method, path + '?' + urlencode(params), body)
            response = conn.getresponse()
            return response.status, response.read()
        finally:
            conn.close()

    def test_challenge(self):
        echo = '验证+challenge'.encode()
        self.assertEqual(self.request(encrypt(echo), 'GET'), (200, echo))
        self.assertEqual(self.request(encrypt(echo), 'GET', invalid=True), (400, b''))
        self.assertEqual(self.request(encrypt(echo, b'other'), 'GET'), (400, b''))
        self.assertFalse(self.called.is_set())

    def test_notify_does_not_wait_for_consumer(self):
        self.assertEqual(self.request(encrypt(EVENT)), (200, b'success'))
        self.assertTrue(self.called.wait(1))
        self.assertEqual(self.request(encrypt(EVENT)), (200, b'success'))

    def test_invalid_requests_have_empty_responses(self):
        self.assertEqual(self.request(encrypt(EVENT), invalid=True), (400, b''))
        for encrypted in [encrypt(EVENT, b'other'), encrypt(EVENT, bad_padding=True),
                          encrypt(EVENT.replace(b'ww123', b'other')),
                          encrypt(EVENT.replace(b'msgaudit_notify', b'other')),
                          encrypt(EVENT.replace(b'event', b'text')), 'not-base64!']:
            with self.subTest(ciphertext=encrypted[:8]):
                self.assertEqual(self.request(encrypted), (400, b''))
        self.assertFalse(self.called.wait(0.1))

    def test_xml_path_and_length_restrictions(self):
        dtd = b'<!DOCTYPE xml [<!ENTITY x "msgaudit_notify">]>'
        unsafe = dtd + EVENT.replace(b'msgaudit_notify', b'&x;')
        self.assertEqual(self.request(encrypt(unsafe)), (400, b''))
        cipher = encrypt(EVENT)
        outer = dtd + b'<xml><Encrypt>' + cipher.encode() + b'</Encrypt></xml>'
        self.assertEqual(self.request(cipher, body=outer), (400, b''))
        self.assertEqual(self.request(cipher, body=b'x' * 65537), (413, b''))
        self.assertEqual(self.request(cipher, path='/other'), (404, b''))
        self.assertFalse(self.called.wait(0.1))

    def test_bind_failure_is_synchronous(self):
        other = Receiver(self.receiver.port, *CONFIG, lambda: None)
        self.addCleanup(other.stop)
        with self.assertRaises(OSError):
            other.start()
        self.receiver.stop()
        other.start()


if __name__ == '__main__':
    unittest.main()
