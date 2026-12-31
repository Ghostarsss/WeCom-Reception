import tempfile
import threading
import unittest
from pathlib import Path
from unittest.mock import Mock
from archive.sync import pull
from archive.store import Store
from archive.settings import check, private_bytes, public_text
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.hazmat.primitives.serialization import load_pem_private_key


class TestSync(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.store = Store(Path(temp.name))
        self.c = dict(corp='ww', keys={'1':'pem'}, rooms='a,b')
        self.sdk = Mock()
        self.sdk.decrypt.side_effect = lambda r, _: r['msg']

    def run_pull(self, rows):
        self.sdk.fetch.side_effect = [rows, []]
        return pull(self.sdk, self.store, self.c, threading.Event(), self.fail)

    def test_others_and_exclusions(self):
        rows = [dict(seq=i, publickey_ver=1, msg={'roomid': room, 'msgid': str(i), 'from':'other'})
                for i, room in enumerate(['a', '', 'x', 'b'], 1)]
        self.assertEqual((2, True), self.run_pull(rows))
        self.assertEqual(['b', 'a'], [m['roomid'] for m in self.store.recent('ww')])
        self.run_pull([])
        self.sdk.fetch.assert_called_with(4, 100)

    def test_key_rotation_and_paging(self):
        rows = [dict(seq=i, publickey_ver=1, msg={'roomid':'a', 'msgid': str(i)}) for i in range(1, 101)]
        rows[10]['publickey_ver'] = 2
        with self.assertRaisesRegex(RuntimeError, '版本 2'):
            self.run_pull(rows)
        self.assertEqual(10, self.store.seq('ww'))
        self.c['keys']['2'] = 'old'
        self.run_pull(rows[10:])
        for row in rows:
            row['seq'] += 100
        self.assertEqual((0, True), self.run_pull(rows))
        self.sdk.fetch.assert_called_with(200, 100)
        self.assertEqual(100, self.store.count('ww'))

    def test_key_backup_and_form(self):
        key = rsa.generate_private_key(65537, 2048)
        pem = private_bytes(key, b'backup-password')
        self.assertEqual(public_text(key), public_text(load_pem_private_key(pem, b'backup-password')))
        with self.assertRaises(ValueError):
            check(dict(corp='ww', ip='127.0.0.1'), 'save')
        with self.assertRaises(ValueError):
            check(dict(corp='ww', ip='', url='https://example.org/'), 'event')
