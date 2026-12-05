from pathlib import Path
import subprocess
import sys
import tempfile
import time

client, server_binary = sys.argv[1:]
with tempfile.TemporaryDirectory(prefix='openember-redis-') as directory:
    root = Path(directory)
    socket = root / 'redis.sock'
    config = root / 'redis.conf'
    config.write_text(f'port 0\nunixsocket {socket}\nunixsocketperm 600\ndir {root}\n'
                      'save ""\nappendonly yes\nappendfsync always\nrequirepass integration-password\n')
    process = None
    with (root / 'server.log').open('w+') as log:
        def start():
            process = subprocess.Popen([server_binary, str(config)], stdout=log, stderr=subprocess.STDOUT)
            deadline = time.monotonic() + 5
            while not socket.exists():
                if process.poll() is not None or time.monotonic() >= deadline:
                    log.seek(0)
                    raise AssertionError(log.read())
                time.sleep(.01)
            return process
        try:
            process = start()
            subprocess.run([client, 'server', str(socket), 'integration-password'], check=True, timeout=10)
            process.kill()  # Acknowledged AOF data must survive an abrupt server restart.
            process.wait(timeout=5)
            socket.unlink(missing_ok=True)
            process = start()
            subprocess.run([client, 'recover', str(socket), 'integration-password'], check=True, timeout=5)
        finally:
            if process is not None and process.poll() is None:
                process.terminate()
                process.wait(timeout=5)
