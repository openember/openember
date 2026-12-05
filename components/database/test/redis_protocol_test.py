import socket
import subprocess
import sys
import threading
import time


def command(stream):
    head = stream.readline()
    assert head.startswith(b'*'), head
    result = []
    for _ in range(int(head[1:])):
        length = stream.readline()
        assert length.startswith(b'$')
        result.append(stream.read(int(length[1:])))
        assert stream.read(2) == b'\r\n'
    return result


for case in ('disconnect', 'timeout', 'malformed', 'limit', 'server_error', 'binary'):
    failures = []
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0))
        listener.listen(1)
        listener.settimeout(5)

        def serve():
            try:
                with listener.accept()[0] as connection:
                    connection.settimeout(5)
                    stream = connection.makefile('rb')
                    first = command(stream)
                    if case == 'disconnect':
                        assert first == [b'INCR', b'counter']
                    elif case == 'timeout':
                        assert first == [b'INCR', b'counter']
                        time.sleep(.3)
                    elif case == 'malformed':
                        connection.sendall(b'!not RESP\r\n')
                    elif case == 'limit':
                        connection.sendall(b'$1000\r\n' + b'x' * 1000 + b'\r\n')
                    elif case == 'server_error':
                        connection.sendall(b'-ERR SECRET_PAYLOAD\r\n')
                        assert command(stream) == [b'PING']
                        connection.sendall(b'+PONG\r\n')
                    else:
                        assert first == [b'SET', b'k\0', b'v\0%']
                        connection.sendall(b'+OK\r\n')
                        assert command(stream) == [b'GET', b'k\0']
                        connection.sendall(b'$3\r\nv\0%\r\n')
            except BaseException as error:
                failures.append(error)

        worker = threading.Thread(target=serve)
        worker.start()
        run = subprocess.run([sys.argv[1], case, str(listener.getsockname()[1]), 'unused'],
                             capture_output=True, text=True, timeout=5)
        worker.join(timeout=6)
        assert not worker.is_alive() and not failures, (case, failures)
        assert run.returncode == 0, (case, run.stdout, run.stderr)
