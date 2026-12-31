"""WeCom audit wake-up endpoint. Terminate TLS at the local reverse proxy."""

import base64
import hashlib
import hmac
import logging
import os
import threading
import xml.etree.ElementTree as ET
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Callable
from urllib.parse import parse_qs

from cryptography.hazmat.primitives import padding
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes


def _xml(data: bytes):
    text = data.decode('utf-8')
    if '<!DOCTYPE' in text or '\x00' in text:
        raise ValueError
    root = ET.fromstring(text, parser=ET.XMLParser(encoding='utf-8'))
    if root.tag != 'xml':
        raise ValueError
    return root


def _field(root, name):
    node, = root.findall(name)
    if len(node) or not node.text:
        raise ValueError
    return node.text


class _Server(ThreadingHTTPServer):
    # Windows SO_REUSEADDR would permit a second listener on the same port.
    allow_reuse_address = os.name != 'nt'

    def handle_error(self, request, client_address):
        logging.error('Audit callback connection failed')


class _Handler(BaseHTTPRequestHandler):
    timeout = 3

    def log_message(self, *args):
        # The query includes a signature and encrypted challenge.
        pass

    def _reply(self, status, body=b''):
        self.send_response_only(status)
        self.send_header('Content-Type', 'text/plain; charset=utf-8')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def send_error(self, code, message=None, explain=None):
        self._reply(code)

    def _handle(self):
        path, _, query = self.path.partition('?')
        if path != '/wecom/audit' or self.raw_requestline.split()[1].startswith(b'//'):
            return self._reply(404)
        try:
            if len(query) > 8192:
                raise ValueError
            params = parse_qs(query, keep_blank_values=True, errors='strict', max_num_fields=16)

            def param(name):
                value, = params[name]
                if not value:
                    raise ValueError
                return value

            receiver = self.server.receiver
            if self.command == 'GET':
                encrypted = param('echostr')
            else:
                length, = self.headers.get_all('Content-Length', [])
                if 'Transfer-Encoding' in self.headers or not length.isdecimal():
                    raise ValueError
                size = int(length)
                if not 0 < size <= 65536:
                    return self._reply(413)
                data = self.rfile.read(size)
                if len(data) != size:
                    raise ValueError
                envelope = _xml(data)
                if envelope.find('ToUserName') is not None and _field(envelope, 'ToUserName') != receiver.corp:
                    raise ValueError
                encrypted = _field(envelope, 'Encrypt')

            body = receiver._open(encrypted, param('timestamp'), param('nonce'), param('msg_signature'))
            if self.command == 'POST':
                event = _xml(body)
                if (_field(event, 'ToUserName') != receiver.corp
                        or _field(event, 'MsgType') != 'event'
                        or _field(event, 'Event') != 'msgaudit_notify'):
                    raise ValueError
                self.server.pending.set()
                body = b'success'
        except (ValueError, TypeError, KeyError, ET.ParseError, OSError):
            return self._reply(400)
        self._reply(200, body)

    do_GET = do_POST = _handle


class Receiver:
    def __init__(self, port: int, corp: str, token: str, aes_key: str, on_notify: Callable[[], None]):
        if not corp or not token or len(aes_key) != 43:
            raise ValueError('Invalid callback configuration')
        self._key = base64.b64decode(aes_key + '=', validate=True)
        if len(self._key) != 32:
            raise ValueError('Invalid callback key')
        self.port, self.corp = port, corp
        self._token, self._notify = token, on_notify
        self._server = None

    def _open(self, encrypted, timestamp, nonce, signature):
        signed = ''.join(sorted([self._token, timestamp, nonce, encrypted])).encode()
        if not hmac.compare_digest(hashlib.sha1(signed).hexdigest(), signature):
            raise ValueError
        ciphertext = base64.b64decode(encrypted, validate=True)
        decryptor = Cipher(algorithms.AES(self._key), modes.CBC(self._key[:16])).decryptor()
        padded = decryptor.update(ciphertext) + decryptor.finalize()
        # WeCom uses a 32-byte padding boundary, not AES's 16-byte block size.
        unpadder = padding.PKCS7(256).unpadder()
        frame = unpadder.update(padded) + unpadder.finalize()
        end = 20 + int.from_bytes(frame[16:20], 'big')
        if end <= 20 or frame[end:] != self.corp.encode():
            raise ValueError
        return frame[20:end]

    def _dispatch(self, server):
        # These are hints to pull from the last cursor. Coalesce bursts while busy.
        while True:
            server.pending.wait()
            server.pending.clear()
            if server.stopping.is_set():
                return
            try:
                self._notify()
            except Exception:
                logging.error('Audit notification handler failed')

    def start(self):
        if self._server is not None:
            raise RuntimeError('Receiver already running')
        server = _Server(('127.0.0.1', self.port), _Handler)
        server.receiver = self
        server.pending = threading.Event()
        server.stopping = threading.Event()
        self.port = server.server_port
        self._server = server
        threading.Thread(target=self._dispatch, args=(server,), daemon=True).start()
        threading.Thread(target=server.serve_forever, args=(0.05,), daemon=True).start()

    def stop(self):
        server = self._server
        if server is not None:
            server.stopping.set()
            server.pending.set()
            server.shutdown()
            server.server_close()
            self._server = None
