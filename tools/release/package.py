#!/usr/bin/env python3
"""Build an offline runtime bundle from a product release declaration."""
import argparse
import datetime
import json
import os
from pathlib import Path
import platform
import re
import shutil
import shlex
import string
import subprocess
import sys
import tarfile
import tempfile

sys.dont_write_bytecode = True
from openember_release import architecture, digest, identifier, read_json, relative, verify, write_json

TOOLS = Path(__file__).resolve().parent
# These belong to the qualified OS image, including its loader/NSS/PAM policy.
SYSTEM_LIBS = re.compile(r'^(ld-linux.*|lib(c|m|pthread|dl|rt|resolv|util|anl)\.so\..*)$')


def run(command, **kwargs):
    return subprocess.check_output(command, text=True, stderr=subprocess.STDOUT, **kwargs)


def copy_file(source, destination):
    if not source.is_file():
        raise ValueError('release file missing: ' + str(source))
    if destination.exists():
        if digest(source) != digest(destination):
            raise ValueError('conflicting release destination: ' + str(destination))
        return
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, destination)
    destination.chmod(0o755 if os.access(source, os.X_OK) else 0o644)


def copy_resource(source, destination, ancestors=()):
    if source.is_dir():
        resolved = source.resolve()
        if resolved in ancestors:
            raise ValueError('recursive resource symlink: ' + str(source))
        for path in sorted(source.iterdir()):
            copy_resource(path, destination / path.name, ancestors + (resolved,))
    else:
        copy_file(source, destination)


def library_closure(executables, lib):
    external = {}
    seen = {}
    for executable in executables:
        output = run(['ldd', str(executable)])
        if 'not found' in output:
            raise ValueError('unresolved runtime dependency:\n' + output)
        for line in output.splitlines():
            match = re.match(r'\s*(\S+) => (/\S+) \(', line)
            if not match:
                continue
            name, location = match.groups()
            if SYSTEM_LIBS.fullmatch(name):
                external[name] = 'target operating system'
                continue
            source = Path(location).resolve()
            if name in seen and digest(source) != digest(seen[name]):
                raise ValueError('conflicting shared library: ' + name)
            seen[name] = source
            copy_file(source, lib / name)
    return external, seen


def make_relocatable(path, is_library):
    output = run(['readelf', '-d', str(path)])
    match = re.search(r'\((?:RUNPATH|RPATH)\).*?\[(.*?)\]', output)
    if not match or not match.group(1):
        # The installed entry point also supplies the version's lib directory.
        return
    old = match.group(1)
    new = '$ORIGIN' if is_library else '$ORIGIN/../lib'
    if len(new) > len(old):
        if not shutil.which('patchelf'):
            raise ValueError('short ELF RPATH requires patchelf: ' + str(path))
        subprocess.run(['patchelf', '--set-rpath', new, str(path)], check=True)
        return
    def cmake_string(value):
        return '"' + value.replace('\\', '\\\\').replace('"', '\\"').replace(';', '\\;') + '"'
    script = 'file(RPATH_CHANGE FILE {} OLD_RPATH {} NEW_RPATH {})\n'.format(
        cmake_string(str(path)), cmake_string(old), cmake_string(new))
    with tempfile.NamedTemporaryFile('w', suffix='.cmake') as stream:
        stream.write(script)
        stream.flush()
        run(['cmake', '-P', stream.name])


def device_text(value):
    if not isinstance(value, str) or any(c in value for c in '\n\r\t\0'):
        raise ValueError('device metadata must be single-line text')
    return value


def device_files(payload, manifest):
    """Compile JSON declarations into trusted shell code and data tables.

    Only build-time input is compiled. Instance files are never shell programs.
    """
    generated = ['release-metadata.sh', 'release-required.list', 'release-system.list',
                 'release-environment.sh', 'release-device-environment.list']
    if any((payload/name).exists() for name in generated):
        raise ValueError('resource collides with generated device metadata')
    activation = manifest.get('activation', {})
    if set(activation) - {'prepare'}:
        raise ValueError('unknown activation field')
    if activation.get('prepare'):
        prepare = payload / relative(device_text(activation['prepare']))
        if not prepare.is_file():
            raise ValueError('activation prepare hook is not packaged')
        prepare.chmod(0o755)
    spec = manifest['service']
    name = identifier(spec['name'])
    for unit in spec.get('requires', []) + spec.get('after', []):
        if not re.fullmatch(r'[A-Za-z0-9_.@:-]+\.service', unit):
            raise ValueError('invalid prerequisite unit: ' + unit)
    for key in ('install_root', 'log_root'):
        if not Path(device_text(manifest[key])).is_absolute():
            raise ValueError(key + ' must be absolute')
    launch = str(relative(device_text(manifest['launch'])))
    values = dict(oe_format='2', oe_application=manifest['application'], oe_model=manifest['model'],
                  oe_release_id=manifest['release'], oe_architecture=manifest['architecture'],
                  oe_install_root=manifest['install_root'], oe_log_default=manifest['log_root'],
                  oe_service_name=name, oe_launch=launch,
                  oe_prepare=str(relative(device_text(manifest['activation']['prepare']))) if manifest.get('activation', {}).get('prepare') else '',
                  oe_requires=' '.join(spec.get('requires', [])), oe_after=' '.join(spec.get('after', [])))
    (payload / 'release-metadata.sh').write_text('# Generated trusted release metadata.\n' + ''.join(
        key + '=' + shlex.quote(device_text(value)) + '\n' for key, value in values.items()))
    requirements = []
    for item in manifest.get('required_files', []):
        if item['area'] not in ('config', 'credentials'):
            raise ValueError('invalid required file area')
        requirements.append(item['area'] + '/' + str(relative(device_text(item['path']))))
    (payload / 'release-required.list').write_text(''.join(x+'\n' for x in requirements))
    systems = []
    for key, value in manifest.get('system', {}).items():
        if not re.fullmatch('[A-Z][A-Z0-9_]*', key) or not device_text(value):
            raise ValueError('invalid target OS requirement')
        systems.append(key+'\t'+value+'\n')
    (payload / 'release-system.list').write_text(''.join(systems))
    substitutions = {'release': 'OPENEMBER_RELEASE_ROOT', 'config': 'OPENEMBER_CONFIG_DIR',
                     'credentials': 'OPENEMBER_CREDENTIAL_DIR', 'log': 'OPENEMBER_LOG_DIR',
                     'user': 'OPENEMBER_RUNTIME_USER'}
    pinned = set(substitutions.values())
    env = manifest.get('environment', {})
    lines = ['# Generated environment; never source instance configuration.\n']
    for key, value in env.items():
        if not re.fullmatch(r'OPENEMBER_[A-Z0-9_]+', key) or key in pinned:
            raise ValueError('invalid or reserved release environment key: ' + key)
        parts = []
        for literal, field, specifier, conversion in string.Formatter().parse(device_text(value)):
            if literal:
                parts.append(shlex.quote(literal))
            if field is not None:
                if field not in substitutions or specifier or conversion:
                    raise ValueError('invalid environment substitution: ' + field)
                parts.append('"${' + substitutions[field] + '}"')
        lines.append('export ' + key + '=' + (''.join(parts) or "''") + '\n')
    (payload / 'release-environment.sh').write_text(''.join(lines))
    overrides = manifest.get('device_environment', [])
    if len(set(overrides)) != len(overrides) or set(overrides) - set(env):
        raise ValueError('device_environment must name unique declared environment keys')
    (payload / 'release-device-environment.list').write_text(''.join(x+'\n' for x in overrides))
    for name in generated:
        (payload/name).chmod(0o644)


def device_checksums(payload):
    # Newline/backslash filenames cannot be represented unambiguously by the
    # simple device tables. Spaces and shell metacharacters remain supported.
    for path in payload.rglob('*'):
        value = str(path.relative_to(payload))
        device_text(value)
        if '\\' in value:
            raise ValueError('backslash in release path is unsupported: ' + value)
    names = sorted([str(p.relative_to(payload)) for p in payload.rglob('*') if p.is_file()] +
                   ['SHA256SUMS', 'release.files', 'release.modes'])
    if len(names) != len(set(names)):
        raise ValueError('resource collides with reserved release checklist')
    (payload / 'release.files').write_text(''.join(x+'\n' for x in names))
    for name in ['SHA256SUMS', 'release.modes']:
        (payload / name).touch()
    for name in ['SHA256SUMS', 'release.modes', 'release.files']:
        (payload / name).chmod(0o644)
    (payload / 'release.modes').write_text(''.join(
        format((payload/name).stat().st_mode & 0o777, 'o')+'\t'+name+'\n' for name in names))
    (payload / 'SHA256SUMS').write_text(''.join(
        digest(payload/name)+'  '+name+'\n' for name in names if name != 'SHA256SUMS'))


def build(args):
    project = args.project.resolve()
    model = identifier(args.product)
    descriptor = read_json(project / 'products' / model / 'release.json')
    if descriptor['schema_version'] != 1 or descriptor['model'] != model:
        raise ValueError('release declaration model/schema mismatch')
    app = identifier(descriptor['application'])
    release = identifier(args.release)
    build_dir = args.build_dir.resolve()
    targets = read_json(build_dir / 'release-targets.json')
    metadata = read_json(build_dir / 'build-metadata.json')
    if targets['schema_version'] != 1 or metadata['schema_version'] != 1:
        raise ValueError('unsupported build metadata schema; reconfigure the build')
    if Path(targets['source']).resolve() != project or targets['model'] != model:
        raise ValueError('configured targets belong to another project/model')
    arch = architecture(targets['architecture'])
    if metadata['model'] != model or architecture(metadata['architecture']) != arch:
        raise ValueError('build metadata model/architecture mismatch; reconfigure the build')
    for filename, key in [('.config', 'config_sha256'), ('config.cmake', 'generated_config_sha256')]:
        if metadata.get(key) and digest(build_dir / filename) != metadata[key]:
            raise ValueError('build configuration changed; rebuild before packaging: ' + filename)
    if arch != architecture():
        raise ValueError('first release packager requires a native build host matching the target')
    asset_roots = {}
    for item in args.asset_root:
        name, separator, path = item.partition('=')
        if not separator or name in asset_roots:
            raise ValueError('asset roots must be unique NAME=DIR arguments')
        asset_roots[identifier(name)] = Path(path).resolve()
    optional_roots = set(descriptor.get('optional_asset_roots', []))
    if optional_roots & set(descriptor.get('asset_roots', [])):
        raise ValueError('asset roots cannot be both required and optional')
    unknown = set(asset_roots) - set(descriptor.get('asset_roots', [])) - optional_roots
    missing = set(descriptor.get('asset_roots', [])) - set(asset_roots)
    if unknown or missing:
        raise ValueError('asset root declaration mismatch; unknown={} missing={}'.format(sorted(unknown), sorted(missing)))
    selected = descriptor['targets']
    if not selected or len(set(selected)) != len(selected) or 'launch_manager' not in selected:
        raise ValueError('declare unique runtime targets including launch_manager')
    executables = []
    for target in selected:
        path = Path(targets['targets'].get(target, ''))
        if not path.is_file():
            raise ValueError('target is disabled/unbuilt; build the selected release targets: ' + target)
        executables.append(path)
    args.output.mkdir(parents=True, exist_ok=True)
    destination = args.output.resolve() / '{}-{}-{}-{}.tar.gz'.format(app, model, release, arch)
    if destination.exists():
        raise ValueError('release archive already exists: ' + str(destination))
    with tempfile.TemporaryDirectory(prefix='openember-package-') as temporary:
        bundle = Path(temporary) / 'bundle'
        payload = bundle / 'payload'
        (payload / 'bin').mkdir(parents=True)
        (payload / 'lib').mkdir()
        for executable in executables:
            copy_file(executable, payload / 'bin' / executable.name)
        for resource in descriptor.get('resources', []):
            if resource.get('root') in optional_roots and resource['root'] not in asset_roots:
                continue
            root = asset_roots[resource['root']] if 'root' in resource else project
            source = root / relative(resource['source'])
            target = payload / relative(resource['destination'])
            copy_resource(source, target)
            if resource.get('replace'):
                content = target.read_text()
                for old, new in sorted(resource['replace'].items(), key=lambda item: -len(item[0])):
                    if old not in content:
                        raise ValueError('release replacement source not found: ' + old)
                    content = content.replace(old, new)
                target.write_text(content)
        external, libraries = library_closure(executables, payload / 'lib')
        for path in sorted([*(payload / 'bin').iterdir(), *(payload / 'lib').iterdir()]):
            make_relocatable(path, path.parent.name == 'lib')
            if not args.keep_symbols:
                subprocess.run(['strip', '--strip-unneeded', str(path)], check=True, stdout=subprocess.DEVNULL)
        # Entry permissions are part of the release contract, independent of
        # checkout/file-sharing permissions on the packaging host.
        for source, target in [('runtime.sh', payload / 'openember-runtime.sh'),
                               ('release.sh', payload / 'openember-release.sh'),
                               ('install.sh', bundle / 'install.sh'),
                               ('activate.sh', bundle / 'activate.sh')]:
            copy_file(TOOLS / source, target)
            target.chmod(0o755)
        copy_file(build_dir / 'build-metadata.json', payload / 'build/build-metadata.json')
        manifest = {key: descriptor[key] for key in
                    ('application', 'model', 'launch', 'install_root', 'log_root', 'system',
                     'required_files', 'environment', 'device_environment', 'service', 'activation') if key in descriptor}
        manifest.update(schema_version=1, release=release, architecture=arch,
                        built_at=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                        build=metadata,
                        targets=selected, external_libraries=external,
                        bundled_library_files={name: path.name for name, path in libraries.items()},
                        bundled_libraries=sorted(libraries), files={}, device_format=2)
        device_files(payload, manifest)
        for path in sorted(payload.rglob('*')):
            if path.is_file():
                manifest['files'][path.relative_to(payload).as_posix()] = {
                    'sha256': digest(path), 'size': path.stat().st_size, 'mode': path.stat().st_mode & 0o777}
        write_json(payload / 'manifest.json', manifest)
        device_checksums(payload)
        verify(payload)
        if not (payload / relative(manifest['launch'])).is_file():
            raise ValueError('release launch not packaged')
        # Neither ldd nor readelf below executes the product's main function.
        env = dict(os.environ, LD_LIBRARY_PATH=str(payload / 'lib'))
        for executable in (payload / 'bin').iterdir():
            resolved = run(['ldd', str(executable)], env=env)
            if 'not found' in resolved or str(project) in resolved or str(build_dir) in resolved:
                raise ValueError('package still depends on the build/source tree:\n' + resolved)
        temporary_archive = destination.with_suffix('.tmp')
        try:
            with tarfile.open(temporary_archive, 'w:gz') as archive:
                archive.add(bundle, arcname=destination.name[:-7])
            os.replace(temporary_archive, destination)
        finally:
            temporary_archive.unlink(missing_ok=True)
        checksum = destination.with_name(destination.name + '.sha256')
        checksum.write_text(digest(destination) + '  ' + destination.name + '\n')
    print(destination)
    print(checksum)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--project', type=Path, required=True)
    parser.add_argument('--product', required=True)
    parser.add_argument('--build-dir', type=Path, required=True)
    parser.add_argument('--release', required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--asset-root', action='append', default=[])
    parser.add_argument('--keep-symbols', action='store_true')
    args = parser.parse_args()
    build(args)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        print('ember package: ' + str(error), file=sys.stderr)
        sys.exit(1)
