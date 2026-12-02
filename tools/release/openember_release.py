"""Build-side release metadata and verification; Python is not shipped to devices."""
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import platform
import re


def read_json(path):
    return json.loads(Path(path).read_text())


def write_json(path, value):
    path = Path(path)
    temporary = path.with_name(path.name + '.tmp-' + str(os.getpid()))
    with temporary.open('x') as stream:
        json.dump(value, stream, ensure_ascii=False, indent=2)
        stream.write('\n')
    os.replace(temporary, path)


def identifier(value):
    if not isinstance(value, str) or not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._-]{0,95}', value):
        raise ValueError('invalid application, model or release identifier')
    return value


def relative(value):
    path = PurePosixPath(value)
    if not value or path.is_absolute() or '..' in path.parts or value != path.as_posix() or value == '.':
        raise ValueError('expected a normalized relative path: ' + str(value))
    return path


def digest(path):
    h = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            h.update(block)
    return h.hexdigest()


def architecture(value=None):
    value = value or platform.machine()
    return {'arm64': 'aarch64', 'amd64': 'x86_64'}.get(value, value)


def verify(root):
    root = Path(root).resolve()
    manifest = read_json(root / 'manifest.json')
    if manifest['schema_version'] != 1:
        raise ValueError('unsupported release format')
    for key in ('application', 'model', 'release'):
        identifier(manifest[key])
    files = manifest['files']
    actual = set()
    for path in root.rglob('*'):
        if path.is_symlink():
            raise ValueError('release cannot contain symlinks: ' + str(path))
        if path.is_file() and path.relative_to(root).as_posix() not in ('manifest.json', 'SHA256SUMS', 'release.files', 'release.modes'):
            actual.add(path.relative_to(root).as_posix())
    if actual != set(files):
        raise ValueError('release file list mismatch')
    for name, info in files.items():
        path = root / relative(name)
        if path.stat().st_size != info['size'] or digest(path) != info['sha256']:
            raise ValueError('release checksum mismatch: ' + name)
        if path.stat().st_mode & 0o777 != info['mode']:
            raise ValueError('release mode mismatch: ' + name)
    if manifest.get('device_format') == 2:
        names = sorted(['manifest.json', 'SHA256SUMS', 'release.files', 'release.modes', *files])
        if (root / 'release.files').read_text() != ''.join(x+'\n' for x in names):
            raise ValueError('device release file list mismatch')
        modes = ''.join(format((root/x).stat().st_mode & 0o777, 'o')+'\t'+x+'\n' for x in names)
        sums = ''.join(digest(root/x)+'  '+x+'\n' for x in names if x != 'SHA256SUMS')
        if (root / 'release.modes').read_text() != modes or (root / 'SHA256SUMS').read_text() != sums:
            raise ValueError('device release checksums/modes mismatch')
    return manifest
