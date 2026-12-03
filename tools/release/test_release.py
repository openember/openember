"""Isolated release/install/exec tests. No system service or hardware is used."""
import fcntl
import json
import os
from pathlib import Path
import platform
import pwd
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import unittest

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
from openember_release import digest, read_json, write_json


class ReleaseTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix='openember-release-test-')
        cls.base = Path(cls.temp.name)
        cls.project = cls.base / 'source with spaces'
        cls.build = cls.base / 'build'
        cls.project.mkdir()
        (cls.project / 'products/demo').mkdir(parents=True)
        cls.build.mkdir()
        cls.trap_dir = cls.base / 'device-tool-traps'
        cls.trap_dir.mkdir()
        for tool in ['python', 'python3', 'jq', 'bash']:
            trap = cls.trap_dir / tool
            trap.write_text('#!/bin/sh\necho unexpected interpreter >&2\nexit 99\n')
            trap.chmod(0o755)
        # A real native ELF exercises dependency collection, stripping and
        # relocation, including an absolute build-tree RUNPATH.
        (cls.build / 'value.c').write_text('int release_value(void) {return 42;}\n')
        (cls.build / 'main.c').write_text('extern int release_value(void); int main(void) {return release_value()==42?0:1;}\n')
        subprocess.run(['cc', '-shared', '-fPIC', str(cls.build / 'value.c'), '-o', str(cls.build / 'librelease_fixture.so')], check=True)
        subprocess.run(['cc', str(cls.build / 'main.c'), '-L'+str(cls.build), '-lrelease_fixture',
                        '-Wl,-rpath,'+str(cls.build), '-o', str(cls.build / 'launch_manager')], check=True)
        write_json(cls.build / 'release-targets.json', {'schema_version': 1, 'source': str(cls.project),
                   'model': 'demo', 'architecture': platform.machine(),
                   'targets': {'launch_manager': str(cls.build / 'launch_manager')}})
        write_json(cls.build / 'build-metadata.json', {'schema_version': 1, 'model': 'demo',
                   'architecture': platform.machine(), 'product_version': '0.1.0', 'framework_version': '1.0.0'})
        (cls.project / 'launch.yaml').write_text('runtime: {}\nnodes: []\n')
        (cls.project / 'notes').mkdir()
        (cls.project / 'notes/readme.txt').write_text('packaged directory resource')
        (cls.project / 'manifest.json').write_text('{"nested":"resource"}')
        cls.declaration = {'schema_version': 1, 'application': 'fixture', 'model': 'demo',
                           'install_root': '/data/fixture', 'log_root': '/data/log',
                           'launch': 'config/launch.yaml', 'system': {}, 'environment': {
                               'OPENEMBER_TEST_PATH': '{release}/assets/shell \' literal $(false)',
                               'OPENEMBER_TEST_INPUT': 'default'},
                           'device_environment': ['OPENEMBER_TEST_INPUT'],
                           'required_files': [{'area': 'config', 'path': 'device.yaml'}],
                           'service': {'name': 'openember-fixture', 'requires': [], 'after': []},
                           'targets': ['launch_manager'], 'resources': [
                               {'source': 'launch.yaml', 'destination': 'config/launch.yaml'},
                               {'source': 'notes', 'destination': 'release-notes'},
                               {'source': 'manifest.json', 'destination': 'web/manifest.json'}]}
        write_json(cls.project / 'products/demo/release.json', cls.declaration)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def call(self, *command, ok=True, env=None):
        if str(command[0]) == '/bin/sh' or str(command[0]).endswith('.sh'):
            env = dict(env or os.environ)
            env['PATH'] = str(self.base / 'device-tool-traps')+':'+env['PATH']
        result = subprocess.run([str(x) for x in command], capture_output=True, text=True, env=env)
        self.assertEqual(result.returncode == 0, ok, ' '.join(str(x) for x in command)+'\n'+result.stdout + result.stderr)
        return result

    def package(self, version):
        output = self.base / ('output-' + version)
        self.call(sys.executable, TOOLS / 'package.py', '--project', self.project, '--product', 'demo',
                  '--build-dir', self.build, '--release', version, '--output', output)
        archive = next(output.glob('*.tar.gz'))
        unpack = output / 'unpacked'
        # Only our own generated trusted fixture archive is extracted.
        with tarfile.open(archive) as stream:
            stream.extractall(unpack)
        return next(unpack.iterdir())

    def runtime_config(self, root):
        return dict(line.split('=', 1) for line in (root / 'config/runtime.conf').read_text().splitlines())

    def write_runtime(self, root, config):
        (root / 'config/runtime.conf').write_text(''.join(k+'='+v+'\n' for k, v in config.items()))

    def installation(self, bundle, root):
        self.call(bundle / 'install.sh', '--root', root, 'install')
        self.call(bundle / 'install.sh', '--root', root, 'activate',
                  read_json(bundle / 'payload/manifest.json')['release'])

    def test_install_relocation_rollback_and_lock(self):
        a, b = self.package('test-a'), self.package('test-b')
        root = self.base / 'installation with spaces'
        for script in ['install.sh', 'payload/openember-runtime.sh', 'payload/openember-release.sh']:
            self.assertEqual((a / script).stat().st_mode & 0o777, 0o755)
        self.assertTrue((a / 'install.sh').is_file())
        self.assertFalse(list((a / 'payload').glob('*.py')))
        self.installation(a, root)
        self.assertEqual((root / 'current/openember-runtime.sh').stat().st_mode & 0o777, 0o755)
        self.assertFalse((root / 'config/device.yaml').exists())
        (root / 'config/device.yaml').write_text('calibration: preserved\n')
        (root / 'credentials/secret').write_text('local-secret')
        self.call(b / 'install.sh', '--root', root, 'install')
        self.call(b / 'install.sh', '--root', root, 'activate', 'test-b')
        self.call(b / 'install.sh', '--root', root, 'activate', 'test-a')
        self.assertIn('preserved', (root / 'config/device.yaml').read_text())
        self.assertEqual((root / 'credentials/secret').read_text(), 'local-secret')
        with (root / '.runtime.lock').open('r+') as lock:
            fcntl.flock(lock, fcntl.LOCK_SH)
            result = self.call(b / 'install.sh', '--root', root, 'activate', 'test-b', ok=False)
            self.assertIn('software is running', result.stderr)
        # Hide both the original ELF and its dependency; only installed files
        # and the target OS may be used after this point.
        lib = self.build / 'librelease_fixture.so'
        hidden = self.build / 'hidden-library'
        lib.rename(hidden)
        try:
            self.call(root / 'current/bin/launch_manager', env={**os.environ, 'LD_LIBRARY_PATH': str(root / 'current/lib')})
        finally:
            hidden.rename(lib)
        preview = self.call(a / 'install.sh', '--root', root, 'service', '--user', 'nobody')
        self.assertIn('KillMode=mixed', preview.stdout)
        self.assertIn('TimeoutStopSec=infinity', preview.stdout)
        self.assertIn('SendSIGKILL=no', preview.stdout)
        self.assertIn('WorkingDirectory=' + str(root) + '\n', preview.stdout)
        # Validate the generated unit, without loading the host's unrelated
        # vendor units or calling its service manager.
        if shutil.which('systemd-analyze'):
            units = self.base / 'unit-fixtures'
            units.mkdir()
            for unit in ['basic.target', 'sysinit.target', 'local-fs.target', 'shutdown.target', 'system.slice', '-.slice']:
                (units / unit).write_text('[Unit]\nDescription=release test\n')
            (units / 'openember-fixture.service').write_text(preview.stdout)
            self.call('systemd-analyze', 'verify', units / 'openember-fixture.service',
                      env={**os.environ, 'SYSTEMD_UNIT_PATH': str(units)})
        self.assertFalse(Path('/run/openember-fixture').exists())
        # Write only into a private fixture, without systemctl or hardware.
        fixture_units = self.base / 'written-units'
        fixture_logs = self.base / 'written-logs'
        service_user = pwd.getpwuid(os.geteuid()).pw_name
        if os.geteuid() != 0:
            self.call(a / 'install.sh', '--root', root, 'service', '--user', service_user,
                      '--unit-dir', fixture_units, '--log-root', fixture_logs, '--write')
            unit = fixture_units / 'openember-fixture.service'
            self.assertIn('ExecStart=/bin/sh ', unit.read_text())
            self.assertEqual(self.runtime_config(root)['user'], service_user)
            self.assertEqual(self.runtime_config(root)['log_root'], str(fixture_logs))
            self.call(a / 'install.sh', '--root', root, 'service', '--user', service_user,
                      '--unit-dir', fixture_units, '--write', '--enable', ok=False)
            unit.write_text('[Unit]\nDescription=local change\n')
            self.call(a / 'install.sh', '--root', root, 'service', '--user', service_user,
                      '--unit-dir', fixture_units, '--write', ok=False)

        # runtime --check is non-mutating, missing device files fail clearly.
        config = self.runtime_config(root)
        config['user'] = pwd.getpwuid(os.geteuid()).pw_name
        self.write_runtime(root, config)
        check = self.call(root / 'current/openember-runtime.sh', '--root', root, '--check')
        self.assertIn('/releases/test-a/bin/launch_manager', check.stdout)
        (root / 'config/device.yaml').unlink()
        self.call(root / 'current/openember-runtime.sh', '--root', root, '--check', ok=False)

    @unittest.skipIf(os.geteuid() == 0, 'fixture uses the non-root test account')
    def test_one_command_activation_preserves_instance_and_old_selection(self):
        hook = self.project / 'prepare.sh'
        hook.write_text('#!/bin/sh\nset -eu\nroot= profile=\n'
                        'while [ "$#" -gt 0 ]; do case $1 in --root) root=$2;; --profile) profile=$2;; esac; shift 2; done\n'
                        '[ -f "$root/config/device.yaml" ] || cp "$profile/device.yaml" "$root/config/device.yaml"\n')
        declaration = {**self.declaration, 'activation': {'prepare': 'config/prepare.sh'},
                       'resources': self.declaration['resources'] + [{'source': 'prepare.sh', 'destination': 'config/prepare.sh'}]}
        spec = self.project / 'products/demo/release.json'
        write_json(spec, declaration)
        try:
            a, b = self.package('setup-a'), self.package('setup-b')
        finally:
            write_json(spec, self.declaration)
        root = self.base / 'setup installation'
        profile = self.base / 'device profile'
        profile.mkdir()
        (profile / 'device.yaml').write_text('real calibration')
        units, logs = self.base / 'setup units', self.base / 'setup logs'
        user = pwd.getpwuid(os.geteuid()).pw_name
        args = ['--root', root, '--user', user, '--profile', profile,
                '--unit-dir', units, '--log-root', logs]
        self.assertEqual((a / 'activate.sh').stat().st_mode & 0o777, 0o755)
        # Invalid start/enable flags fail before creating instance state.
        self.call(a / 'activate.sh', *args, '--start', ok=False)
        self.call(a / 'activate.sh', *args, '--enable', ok=False)
        self.assertFalse(root.exists())
        self.call(a / 'activate.sh', *args)
        self.assertEqual((root / 'current').resolve().name, 'setup-a')
        self.assertEqual((root / 'config/device.yaml').read_text(), 'real calibration')
        self.assertFalse(list(logs.iterdir()), 'setup must not start the application')
        self.assertFalse(list(root.glob('.service-*')), 'service staging must be cleaned')
        (root / 'credentials/private').write_text('retain secret')
        (profile / 'device.yaml').write_text('different source; do not overwrite')
        self.call(a / 'activate.sh', *args)
        self.assertEqual((root / 'config/device.yaml').read_text(), 'real calibration')
        with (root / '.runtime.lock').open('r+') as lock:
            fcntl.flock(lock, fcntl.LOCK_SH)
            self.call(b / 'activate.sh', *args, ok=False)
            self.assertFalse((root / 'releases/setup-b').exists())
        # A failed candidate preflight must not replace the current selection.
        (root / 'config/environment.conf').write_text('OPENEMBER_UNDECLARED=1\n')
        self.call(b / 'activate.sh', *args, ok=False)
        self.assertEqual((root / 'current').resolve().name, 'setup-a')
        (root / 'config/environment.conf').write_text('')
        self.call(b / 'activate.sh', *args)
        self.assertEqual((root / 'current').resolve().name, 'setup-b')
        self.assertEqual((root / 'credentials/private').read_text(), 'retain secret')

    def test_tampered_and_disabled_releases(self):
        bundle = self.package('tampered')
        (bundle / 'payload/web/manifest.json').write_text('tampered')
        root = self.base / 'tampered-installation'
        self.call(bundle / 'install.sh', '--root', root, 'install', ok=False)
        self.assertFalse(root.exists())
        (bundle / 'payload/web/manifest.json').write_text('{"nested":"resource"}')
        checksums = bundle / 'payload/SHA256SUMS'
        original = checksums.read_text()
        checksums.write_text('')
        self.call(bundle / 'install.sh', '--root', root, 'install', ok=False)
        checksums.write_text(original.splitlines()[0]+'\n')
        self.call(bundle / 'install.sh', '--root', root, 'install', ok=False)
        checksums.write_text(original)
        executable = bundle / 'payload/bin/launch_manager'
        executable.chmod(0o644)
        result = self.call(bundle / 'install.sh', '--root', root, 'install', ok=False)
        self.assertIn('mode mismatch', result.stderr)
        executable.chmod(0o755)
        extra = bundle / 'payload/unlisted'
        extra.write_text('extra')
        self.call(bundle / 'install.sh', '--root', root, 'install', ok=False)
        extra.unlink()
        extra.symlink_to('manifest.json')
        self.call(bundle / 'install.sh', '--root', root, 'install', ok=False)
        extra.unlink()

        declaration = dict(self.declaration, targets=['launch_manager', 'disabled-node'])
        path = self.project / 'products/demo/release.json'
        write_json(path, declaration)
        try:
            self.call(sys.executable, TOOLS / 'package.py', '--project', self.project, '--product', 'demo',
                      '--build-dir', self.build, '--release', 'disabled', '--output', self.base / 'disabled', ok=False)
        finally:
            write_json(path, self.declaration)
        metadata_path = self.build / 'build-metadata.json'
        original = read_json(metadata_path)
        config = self.build / '.config'
        config.write_text('CONFIG_PRODUCT_BUILD_WEB=y\n')
        write_json(metadata_path, {**original, 'config_sha256': digest(config)})
        config.write_text('CONFIG_PRODUCT_BUILD_WEB=n\n')
        try:
            result = self.call(sys.executable, TOOLS / 'package.py', '--project', self.project,
                               '--product', 'demo', '--build-dir', self.build, '--release', 'stale-config',
                               '--output', self.base / 'stale-config', ok=False)
            self.assertIn('build configuration changed', result.stderr)
        finally:
            config.unlink()
            write_json(metadata_path, original)

    def test_cmake_export_and_cli(self):
        source = self.base / 'cmake-source'
        source.mkdir()
        (source / 'main.c').write_text('int main(void) {return 0;}\n')
        (source / 'CMakeLists.txt').write_text(
            'cmake_minimum_required(VERSION 3.16)\nproject(release_fixture C)\n'
            'set(PRODUCT_MODEL demo)\nadd_executable(launch_manager main.c)\n'
            'include("' + str(TOOLS.parent.parent / 'cmake/OpenEmberRelease.cmake') + '")\n'
            'openember_export_release_targets()\n')
        build = self.base / 'cmake-build'
        build.mkdir()
        (build / '.config').write_text('CONFIG_PRODUCT_BUILD_WEB=y\n# CONFIG_PRODUCT_BUILD_TESTS is not set\nCONFIG_LOCAL_PATH="/private/sdk"\n')
        self.call('cmake', '-S', source, '-B', build)
        target_map = read_json(build / 'release-targets.json')
        self.assertEqual(target_map['model'], 'demo')
        self.assertEqual(target_map['targets']['launch_manager'], str(build / 'launch_manager'))
        metadata = read_json(build / 'build-metadata.json')
        self.assertEqual(metadata['model'], 'demo')
        self.assertEqual(metadata['features'], {'CONFIG_PRODUCT_BUILD_WEB': 'y', 'CONFIG_PRODUCT_BUILD_TESTS': 'n'})
        self.assertNotIn('/private/sdk', json.dumps(metadata))
        (self.project / 'openember').symlink_to(TOOLS.parent.parent, target_is_directory=True)
        fake_tools = self.base / 'fake-tools'
        fake_tools.mkdir()
        (fake_tools / 'git').write_text('#!/bin/sh\ntouch "'+str(fake_tools / 'git-used')+'"\nexit 99\n')
        (fake_tools / 'git').chmod(0o755)
        cli = self.call('bash', TOOLS.parent.parent / 'scripts/ember', 'package', '--product', 'demo',
                        '--build-dir', self.build, '--release', 'cli-test', '--output', self.base / 'cli-output',
                        env={**os.environ, 'OPENEMBER_ROOT': str(self.project), 'PATH': str(fake_tools)+':'+os.environ['PATH']})
        self.assertIn('.tar.gz', cli.stdout)
        self.assertFalse((fake_tools / 'git-used').exists(), 'packaging must not invoke Git')

    def test_runtime_exec_pins_release_and_preserves_lock(self):
        bundle = self.package('exec-test')
        root = self.base / 'exec-installation'
        self.installation(bundle, root)
        (root / 'config/device.yaml').write_text('ready')
        config = self.runtime_config(root)
        config.update(user=pwd.getpwuid(os.geteuid()).pw_name,
                      run_dir=str(self.base / 'run'), log_root=str(self.base / 'log'))
        for key in ('run_dir', 'log_root'):
            Path(config[key]).mkdir(exist_ok=True)
        self.write_runtime(root, config)
        sentinel = self.base / 'must-not-execute'
        literal = '$(touch "'+str(sentinel)+'") `false` ; spaces = preserved'
        (root / 'config/environment.conf').write_text('OPENEMBER_TEST_INPUT='+literal+'\n')
        device_env = {**os.environ, 'PATH': str(self.trap_dir)+':'+os.environ['PATH'],
                      'OPENEMBER_LOG_FILE': '/unwanted/development/log'}
        # Substitute only this installed fake executable; no device code runs.
        fake = root / 'current/bin/launch_manager'
        fake.write_text('#!/bin/sh\nenv > "$OPENEMBER_LOG_DIR/started.tmp"\nmv "$OPENEMBER_LOG_DIR/started.tmp" "$OPENEMBER_LOG_DIR/started.env"\nexec sleep 20\n')
        fake.chmod(0o755)
        process = subprocess.Popen([str(root / 'current/openember-runtime.sh'), '--root', str(root)],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, env=device_env)
        try:
            started = Path(config['log_root']) / 'started.env'
            for _ in range(100):
                if started.exists():
                    break
                time.sleep(.03)
            self.assertTrue(started.exists(), process.stderr.read() if process.poll() is not None else 'entry failed')
            env = dict(x.split('=', 1) for x in started.read_text().splitlines())
            self.assertEqual(env['OPENEMBER_RELEASE_ROOT'], str(root / 'releases/exec-test'))
            self.assertEqual(env['LD_LIBRARY_PATH'], str(root / 'releases/exec-test/lib'))
            self.assertEqual(env['OPENEMBER_TEST_INPUT'], literal)
            self.assertEqual(env['OPENEMBER_TEST_PATH'], str(root / "releases/exec-test/assets/shell ' literal $(false)"))
            self.assertNotIn('OPENEMBER_LOG_FILE', env)
            self.assertFalse(sentinel.exists())
            self.call(bundle / 'install.sh', '--root', root, 'activate', 'exec-test', ok=False)
        finally:
            process.terminate()
            process.communicate(timeout=3)
        self.call(bundle / 'install.sh', '--root', root, 'activate', 'exec-test', ok=False)
        # Failure now comes from the intentionally modified executable checksum.
        (root / 'config/environment.conf').write_text('OPENEMBER_UNDECLARED=1\n')
        result = self.call(root / 'current/openember-runtime.sh', '--root', root, '--check', ok=False)
        self.assertIn('undeclared device environment key', result.stderr)
        (root / 'config/environment.conf').write_text('')
        config_path = root / 'config/runtime.conf'
        original = config_path.read_text()
        config_path.write_text(original+'user=duplicate\n')
        result = self.call(root / 'current/openember-runtime.sh', '--root', root, '--check', ok=False)
        self.assertIn('duplicate runtime key', result.stderr)



    def test_optional_external_asset_is_explicit_and_offline(self):
        path = self.project / 'products/demo/release.json'
        declaration = dict(self.declaration, optional_asset_roots=['cloud_agent'])
        declaration['resources'] = self.declaration['resources'] + [
            {'root':'cloud_agent','source':'readme.txt','destination':'assets/cloud-agent/readme.txt'}]
        write_json(path,declaration)
        try:
            bundle = self.package('optional-absent')
            self.assertFalse((bundle/'payload/assets/cloud-agent').exists())
            output = self.base/'optional-present'
            self.call(sys.executable,TOOLS/'package.py','--project',self.project,'--product','demo',
                      '--build-dir',self.build,'--release','optional-present','--output',output,
                      '--asset-root','cloud_agent='+str(self.project/'notes'))
            with tarfile.open(next(output.glob('*.tar.gz'))) as archive:
                self.assertEqual(archive.extractfile(next(name for name in archive.getnames() if name.endswith('/payload/assets/cloud-agent/readme.txt'))).read(),b'packaged directory resource')
        finally:
            write_json(path,self.declaration)


if __name__ == '__main__':
    unittest.main()
