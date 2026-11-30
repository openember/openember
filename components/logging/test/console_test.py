"""Logger API keeps terminal diagnostics while raw stdout/stderr stays unmanaged."""
import subprocess
import sys

run = subprocess.run([sys.argv[1], 'levels'], text=True,
                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=15)
assert run.returncode == 0, run.stdout
assert 'accepted default error' in run.stdout, run.stdout
assert 'filtered default info' not in run.stdout, run.stdout
assert 'filtered explicit debug' not in run.stdout, run.stdout
# The explicit logger still persists WARN (the fixture checks QueryLogs), but
# enable_stdout=false must silence just its terminal sink.
assert 'accepted explicit warn' not in run.stdout, run.stdout
print('logging: API terminal diagnostics, threshold and independent stdout toggle passed')
