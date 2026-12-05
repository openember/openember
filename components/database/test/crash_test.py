from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory(prefix='openember-sqlite-crash-') as directory:
    path = Path(directory) / 'state.db'
    subprocess.run([sys.argv[1], 'crash_writer', str(path)], check=True, timeout=5)
    with sqlite3.connect(path) as connection:
        assert connection.execute('PRAGMA integrity_check').fetchall() == [('ok',)]
        assert connection.execute('SELECT n FROM t').fetchall() == [(1,)]
