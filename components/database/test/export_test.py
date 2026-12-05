from pathlib import Path
import subprocess
import sys
import tempfile

for sqlite, redis in ((None, None), (True, True), (False, False), (True, False), (False, True)):
    with tempfile.TemporaryDirectory(prefix='openember-database-export-') as directory:
        root = Path(directory)
        text = []
        for key, value in (('SQLITE', sqlite), ('REDIS', redis)):
            if value is not None:
                name = 'CONFIG_OPENEMBER_COMPONENT_DATABASE_' + key
                text.append(name + '=y' if value else '# ' + name + ' is not set')
        (root / '.config').write_text('\n'.join(text) + '\n')
        subprocess.run(['bash', sys.argv[1], directory], check=True, capture_output=True, text=True)
        generated = (root / 'config.cmake').read_text()
        for key, value in (('SQLITE', sqlite is not False), ('REDIS', redis is True)):
            assert f'set(OPENEMBER_COMPONENT_DATABASE_{key} {"ON" if value else "OFF"} CACHE BOOL' in generated

        assert f'set(OPENEMBER_THIRD_PARTY_BUNDLE_HIREDIS {"ON" if redis else "OFF"} CACHE BOOL' in generated
