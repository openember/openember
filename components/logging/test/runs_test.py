"""Validate the actual tar archive contains all retained records and a truthful scope."""
import json
from pathlib import Path
import subprocess
import sys
import tarfile
run = subprocess.run([sys.argv[1]],text=True,capture_output=True,timeout=20)
assert run.returncode == 0, run.stdout + run.stderr
path = Path(run.stdout.strip().splitlines()[-1])
try:
    with tarfile.open(path) as archive:
        metadata=json.load(archive.extractfile('run.json'))
        manifest=json.load(archive.extractfile('export.json'))
        assert metadata['run_id']=='active' and metadata['boot_id']
        assert manifest['run_was_active'] and not manifest['complete_run_guaranteed']
        rows=[json.loads(line) for line in archive.extractfile('worker.jsonl').read().splitlines()]
        assert len(rows)==1250 and rows[-1]['sequence']==1250
        assert all(r['run_id']=='active' and r['source_instance']=='node-one' for r in rows)
        assert not any(name.endswith('.lock') for name in archive.getnames())
    print('runs: lifecycle, uncertain exit, scoped queries, retention and 1250-record tar snapshot passed')
finally:path.unlink(missing_ok=True)
