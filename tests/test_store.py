import sqlite3
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from tempfile import TemporaryDirectory

from archive.store import Store


class StoreTests(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name) / 'data'
        self.store = Store(self.root)

    def test_dpapi_roundtrip(self):
        self.assertEqual(self.store.load(), {})
        config = {'pem': '-----BEGIN PRIVATE KEY-----\nprivate-marker\n-----END PRIVATE KEY-----',
                  'options': [True, None, {'name': '企业'}]}
        msg = {'msgid': 'x', 'text': {'content': 'message-marker 你好🙂'}}
        self.store.save(config)
        self.store.commit('a', 1, msg)
        reopened = Store(self.root)
        self.assertEqual(reopened.load(), config)
        self.assertEqual(reopened.recent('a'), [msg])
        for file in self.root.iterdir():
            data = file.read_bytes()
            self.assertNotIn(b'private-marker', data)
            self.assertNotIn(b'message-marker', data)
        reopened.save({'updated': True})
        self.assertEqual(self.store.load(), {'updated': True})

    def test_partitions_replays_and_filtering(self):
        s = self.store
        a, b = {'msgid': '1'}, {'msgid': '2'}
        self.assertEqual(s.seq('A'), 0)
        self.assertTrue(s.commit('A', 1, a))
        self.assertTrue(s.commit('B', 1, a))
        self.assertFalse(s.commit('A', 2, dict(a, changed=True)))
        self.assertEqual(s.seq('A'), 2)
        self.assertFalse(s.commit('A', 3, None))
        self.assertFalse(s.commit('A', 2, b))
        self.assertEqual(s.seq('A'), 3)
        self.assertTrue(s.commit('A', 2**64 - 1, b))
        self.assertEqual(s.seq('A'), 2**64 - 1)
        self.assertEqual(s.recent('A'), [b, a])
        self.assertEqual(s.recent('A', 1), [b])
        self.assertEqual(s.recent('A', 0), [])
        self.assertEqual(s.count('A'), 2)
        self.assertEqual(s.seq('B'), 1)
        self.assertEqual(s.recent('B'), [a])

    def test_rollback_and_retry(self):
        s = self.store
        s.commit('a', 1, None)
        with self.assertRaises(ValueError):
            s.commit('a', 2, {})
        with self.assertRaises(TypeError):
            s.commit('a', 2, {'msgid': 'x', 'bad': object()})
        self.assertEqual(s.seq('a'), 1)
        db = sqlite3.connect(self.root / 'archive.sqlite3')
        self.addCleanup(db.close)
        db.execute('''CREATE TRIGGER fail BEFORE INSERT ON messages
                      BEGIN SELECT RAISE(ABORT, 'write failed'); END''')
        with self.assertRaises(sqlite3.IntegrityError):
            s.commit('a', 2, {'msgid': 'x'})
        self.assertEqual(s.seq('a'), 1)
        self.assertEqual(s.count('a'), 0)
        db.execute('DROP TRIGGER fail')
        self.assertTrue(s.commit('a', 2, {'msgid': 'x'}))

    def test_concurrent_replays(self):
        stores = [self.store, Store(self.root)]

        def write(i):
            return stores[i % 2].commit('a', i, {'msgid': 'shared'})

        with ThreadPoolExecutor(max_workers=8) as pool:
            self.assertEqual(sum(pool.map(write, range(1, 33))), 1)
        self.assertEqual(self.store.seq('a'), 32)
        self.assertEqual(self.store.count('a'), 1)


if __name__ == '__main__':
    unittest.main()
