"""Real middleware publication must survive main/static/TLS shutdown ordering."""
import json
import os
from pathlib import Path
import resource
import socket
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory(prefix='oe-log-shutdown-') as tmp:
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0))
        port = sock.getsockname()[1]
    env = dict(os.environ, OPENEMBER_LOG_DIR=tmp, OPENEMBER_LOG_ROBOT='LOG_TEST',
               OPENEMBER_LOG_NODE='shutdown', OPENEMBER_LOG_LEVEL='info',
               OPENEMBER_LOG_CONNECT=f'tcp/127.0.0.1:{port}')
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    run = subprocess.run([sys.argv[1], 'shutdown'], env=env, text=True,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=20)
    assert run.returncode == 0, f'logging shutdown exit={run.returncode}: {run.stdout[-6000:]}'
    assert 'panicked' not in run.stdout and 'aborting' not in run.stdout, run.stdout
    records = [json.loads(line) for line in
               next((Path(tmp)/'LOG_TEST').glob('*/shutdown.jsonl')).read_text().splitlines()]
    assert any('shutdown marker' in row['msg'] for row in records)
    print('logging: middleware publication, drained persistence and clean static shutdown passed')
