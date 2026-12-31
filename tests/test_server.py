import os
from pathlib import Path
from tempfile import TemporaryDirectory
import threading
import unittest
from unittest.mock import patch, Mock
from archive.server import service
from archive.store import Store


class ServiceTests(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.store = Store(self.root)

    def test_single_consumer(self):
        with self.store.exclusive(), self.assertRaises(RuntimeError):
            with Store(self.root).exclusive():
                self.fail('second consumer')
        with self.store.exclusive():
            pass

    @unittest.skipIf(os.name == 'nt', 'Linux encryption')
    def test_missing_key_and_permissions(self):
        key = self.root / 'archive.key'
        self.assertEqual(key.stat().st_mode & 0o777, 0o600)
        key.chmod(0o644)
        with self.assertRaises(ValueError):
            Store(self.root)
        key.unlink()
        with self.assertRaises(FileNotFoundError):
            Store(self.root)

    @patch('archive.server.report')
    @patch('archive.server.sdk_file')
    @patch('archive.server.Finance')
    def test_retry_no_callback(self, finance, sdk_file, report):
        client = finance.return_value.__enter__.return_value
        client.fetch.side_effect = [RuntimeError('network'), [{'seq': 7, 'publickey_ver': 1}]]
        client.decrypt.return_value = dict(roomid='group', msgid='new', **{'from': 'other'})
        cfg = dict(corp='org', secret='hidden', dll='test', interval='30', keys={'1':'dummy'})
        stop = Mock()
        stop.is_set.return_value = False
        stop.wait.side_effect = [False, True]
        self.assertEqual(service(self.store, cfg, False, stop), 0)
        self.assertEqual(self.store.seq('org'), 7)
        self.assertNotIn('hidden', str(report.call_args_list))
        client.fetch.side_effect = RuntimeError('network')
        self.assertEqual(service(self.store, cfg, True, threading.Event()), 1)
