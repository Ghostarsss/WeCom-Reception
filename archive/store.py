"""Encrypted SQLite store shared by the desktop and headless sync services."""
import os
import sqlite3
from contextlib import closing, contextmanager
from pathlib import Path


class Store:
    def __init__(self, root: Path, key_path=None):
        root.mkdir(mode=0o700, parents=True, exist_ok=True)
        self._path = root / 'archive.sqlite3'
        if os.name == 'nt':
            from archive.dpapi import _seal, _open
            self._seal, self._open = _seal, _open
        else:
            from archive.vault import Vault
            vault = Vault(key_path or root / 'archive.key', not self._path.exists())
            self._seal, self._open = vault.seal, vault.open
        with self._connect() as db:
            db.executescript('''
                CREATE TABLE IF NOT EXISTS config (
                    id INTEGER PRIMARY KEY CHECK(id = 1), body BLOB NOT NULL
                );
                CREATE TABLE IF NOT EXISTS checkpoints (
                    corp TEXT PRIMARY KEY NOT NULL, seq BLOB NOT NULL
                );
                CREATE TABLE IF NOT EXISTS messages (
                    corp TEXT NOT NULL, seq BLOB NOT NULL,
                    msgid TEXT NOT NULL, body BLOB NOT NULL,
                    PRIMARY KEY(corp, seq), UNIQUE(corp, msgid)
                );
            ''')

    @contextmanager
    def exclusive(self):
        with self._path.with_suffix('.lock').open('a+b') as file:
            file.seek(0)
            try:
                if os.name == 'nt':
                    import msvcrt
                    msvcrt.locking(file.fileno(), msvcrt.LK_NBLCK, 1)
                else:
                    import fcntl
                    fcntl.flock(file, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except OSError:
                raise RuntimeError('当前数据目录已有同步或配置任务，请先停止该任务') from None
            yield

    def _connect(self):
        # Never share a connection or a transaction between threads.
        return closing(sqlite3.connect(self._path, timeout=30))

    def load(self) -> dict:
        with self._connect() as db:
            row = db.execute('SELECT body FROM config WHERE id=1').fetchone()
        return {} if row is None else self._open(row[0])

    def save(self, config: dict) -> None:
        body = self._seal(config)
        with self._connect() as db, db:
            db.execute('INSERT OR REPLACE INTO config VALUES (1, ?)', (body,))

    def seq(self, corp: str) -> int:
        with self._connect() as db:
            row = db.execute('SELECT seq FROM checkpoints WHERE corp=?', (corp,)).fetchone()
        return 0 if row is None else int.from_bytes(row[0], 'big')

    def commit(self, corp: str, seq: int, msg: dict | None) -> bool:
        """Consume in source order. Filtered and duplicate records also advance seq."""
        # Fixed-width big-endian keys sort correctly across the full uint64 range.
        key = seq.to_bytes(8, 'big')
        if msg is not None:
            msgid = msg.get('msgid')
            if not isinstance(msgid, str) or not msgid:
                raise ValueError('Missing or invalid msgid')
            body = self._seal(msg)

        with self._connect() as db, db:
            # This first write serializes concurrent consumers. An insert failure
            # rolls back the checkpoint in the same transaction.
            advanced = db.execute('''
                INSERT INTO checkpoints VALUES (?, ?)
                ON CONFLICT(corp) DO UPDATE SET seq=excluded.seq
                WHERE excluded.seq > checkpoints.seq
            ''', (corp, key))
            if not advanced.rowcount or msg is None:
                return False
            inserted = db.execute('''
                INSERT INTO messages VALUES (?, ?, ?, ?)
                ON CONFLICT(corp, msgid) DO NOTHING
            ''', (corp, key, msgid, body))
            return bool(inserted.rowcount)

    def recent(self, corp: str, limit: int = 500) -> list[dict]:
        with self._connect() as db:
            rows = db.execute('''
                SELECT body FROM messages WHERE corp=? ORDER BY seq DESC LIMIT ?
            ''', (corp, max(0, limit))).fetchall()
        return [self._open(body) for body, in rows]

    def count(self, corp: str) -> int:
        with self._connect() as db:
            return db.execute('SELECT count(*) FROM messages WHERE corp=?', (corp,)).fetchone()[0]
