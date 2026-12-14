#!/usr/bin/env python3
"""Build and independently verify an allowlisted Core distribution archive."""
from __future__ import annotations

import argparse
import gzip
import hashlib
import io
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile

import build
import package

ROOT = Path(__file__).resolve().parents[1]


def version_for(tag: str | None) -> str:
    versions = set()
    for name in ('include/xrt/core.h', 'single/xrt.h', 'single/xrt_decl.h'):
        matches = re.findall(r'^#define XRT_VERSION_TEXT\s+"([^"\r\n]+)"',
                             (ROOT / name).read_text(encoding='utf-8'), re.M)
        if len(matches) != 1:
            raise ValueError(f'expected exactly one version in {name}')
        versions.add(matches[0])
    if len(versions) != 1:
        raise ValueError('public headers disagree on the version')
    version = versions.pop()
    if tag is not None and (not re.fullmatch(r'v(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)', tag)
                            or tag != 'v' + version):
        raise ValueError(f'formal release tag {tag!r} does not match stable library version {version!r}')
    return version


def _archive(output: Path, members: dict[str, bytes], epoch: int) -> None:
    with output.open('xb') as raw, gzip.GzipFile(filename='', mode='wb', fileobj=raw, mtime=0) as zipped:
        with tarfile.open(fileobj=zipped, mode='w', format=tarfile.USTAR_FORMAT) as archive:
            for name, data in sorted(members.items()):
                entry = tarfile.TarInfo(name)
                entry.mtime = epoch
                entry.mode = 0o644
                entry.size = len(data)
                archive.addfile(entry, io.BytesIO(data))


def _extract_verified(archive_path: Path, destination: Path, members: dict[str, bytes]) -> None:
    seen = set()
    with tarfile.open(archive_path, mode='r:gz') as archive:
        for entry in archive:
            if not entry.isfile() or entry.name not in members or entry.name in seen:
                raise ValueError(f'unexpected bundle member: {entry.name}')
            stream = archive.extractfile(entry)
            if stream is None or entry.size != len(members[entry.name]):
                raise ValueError(f'invalid bundle member: {entry.name}')
            data = stream.read()
            if data != members[entry.name]:
                raise ValueError(f'bundle member differs: {entry.name}')
            path = destination / entry.name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
            seen.add(entry.name)
    if seen != set(members):
        raise ValueError('incomplete bundle')


def _smoke(root, compiler, family, arch, links, static_name, shared_name, import_name, version):
    windows = sys.platform == 'win32'
    # Do not let the build tree or injected include/library paths satisfy smoke tests.
    env = {key: value for key, value in os.environ.items() if key not in (
        'CPATH', 'C_INCLUDE_PATH', 'CPLUS_INCLUDE_PATH', 'LIBRARY_PATH', 'LD_LIBRARY_PATH',
        'DYLD_LIBRARY_PATH', 'CL', '_CL_')}
    declarations = [('modular', '#include <xrt/core.h>'), ('declarations', '#include "xrt_decl.h"')]
    if family != 'msvc':
        declarations.append(('implementation', '#define XRT_IMPLEMENTATION\n#include "single/xrt.h"'))
    for label, header in declarations:
        kinds = ['header'] if label == 'implementation' else ['static', 'shared']
        for kind in kinds:
            source = root / f'consumer-{label}-{kind}.c'
            source.write_text(header + '\n#include <string.h>\nint main(void) { return '
                              f'strcmp(xrtVersion(), {json.dumps(version)}) || strcmp(XRT_VERSION_TEXT, {json.dumps(version)}); }}\n',
                              encoding='utf-8')
            output = root / (source.stem + ('.exe' if windows else ''))
            library = root / 'lib' / kind / ((import_name or shared_name) if kind == 'shared' else static_name)
            if family == 'msvc':
                cmd = [compiler, '/nologo', '/TC', '/std:c11', '/utf-8', *package._clang_cl_target(compiler, arch),
                       '/I' + str(root / 'include'), '/I' + str(root / 'single'), '/Fe' + str(output)]
                if Path(compiler).stem.lower() == 'cl':
                    cmd.append('/Zc:preprocessor')
                if kind == 'shared':
                    cmd.append('/DXRT_USE_SHARED')
                # Keep /TC from treating archives and import libraries as C sources.
                cmd += [str(source), '/link', str(library), *[item + '.lib' for item in links]]
            else:
                cmd = [compiler, '-std=c11', '-I', str(root / 'include'), '-I', str(root / 'single')]
                if arch != 'native':
                    cmd.append('-m32' if arch == 'x86' else '-m64')
                if kind == 'shared':
                    cmd.append('-DXRT_USE_SHARED')
                cmd.append(str(source))
                if kind != 'header':
                    cmd.append(str(library))
                if not windows:
                    cmd += ['-pthread', '-lm']
                    if kind == 'shared':
                        origin = '@loader_path' if sys.platform == 'darwin' else '$ORIGIN'
                        cmd.append(f'-Wl,-rpath,{origin}/lib/shared')
                cmd += [*['-l' + item for item in links], '-o', str(output)]
            if kind == 'shared' and windows:
                shutil.copyfile(root / 'lib/shared' / shared_name, root / shared_name)
            subprocess.run(cmd, cwd=root, env=env, check=True, timeout=180)
            subprocess.run([str(output)], cwd=root, env=env, check=True, timeout=30)
            print(f'[verify-bundle] {label}/{kind}')


def build_bundle(args, version):
    output = Path(args.output).resolve()
    if output.exists():
        raise ValueError(f'bundle already exists: {output}')
    compiler = build._compiler(args.compiler)
    family = package._compiler_family(compiler)
    platform = package._platform()
    static_name, _ = package._artifact_names('static', platform, family)
    shared_name, import_name = package._artifact_names('shared', platform, family)
    links = build._load_modules(args.suite)[5]
    source_sha = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=ROOT, text=True).strip()
    dirty = bool(subprocess.check_output(['git', 'status', '--porcelain', '--untracked-files=no'], cwd=ROOT))
    if args.tag and dirty:
        raise ValueError('formal bundles require a clean tracked worktree')
    epoch = int(subprocess.check_output(['git', 'show', '-s', '--format=%ct', 'HEAD'], cwd=ROOT, text=True))
    with tempfile.TemporaryDirectory(prefix='xrt-bundle-') as tmp:
        scratch = Path(tmp)
        package_root = scratch / 'build'
        env = {**os.environ, 'XRT_PACKAGE_OUT': str(package_root), 'SOURCE_DATE_EPOCH': str(epoch)}
        base = package_root / family / args.arch / build._suite_output_name(args.suite)
        for kind in ('static', 'shared'):
            cmd = [sys.executable, '-B', str(ROOT / 'tools/package.py'), '--compiler', compiler,
                   '--arch', args.arch, '--suite', args.suite, '--kind', kind, '--rebuild', '--verify']
            if platform == 'macos' and kind == 'shared':
                cmd.append(f'--ldflag=-Wl,-install_name,@rpath/{shared_name}')
            subprocess.run(cmd, cwd=ROOT, env=env, check=True, timeout=4800)
        assets = {
            f'lib/static/{static_name}': base/'static'/static_name,
            f'lib/shared/{shared_name}': base/'shared'/shared_name,
            'single/xrt.h': ROOT/'single/xrt.h', 'single/xrt_decl.h': ROOT/'single/xrt_decl.h',
            'LICENSE': ROOT/'LICENSE', 'THIRD_PARTY.md': ROOT/'docs/THIRD_PARTY.md',
        }
        if import_name:
            assets[f'lib/shared/{import_name}'] = base/'shared'/import_name
        for name in subprocess.check_output(['git', 'ls-files', '-z', '--', 'include'], cwd=ROOT).split(b'\0'):
            name = name.decode('utf-8')
            if name.endswith('.h'):
                assets[name] = ROOT / name
        if 'include/xrt/core.h' not in assets or any(not p.is_file() or not p.stat().st_size for p in assets.values()):
            raise ValueError('incomplete headers, libraries or license notices')
        members = {name: p.read_bytes() for name, p in assets.items()}
        metadata = {'channel': 'release' if args.tag else 'preview', 'tag': args.tag, 'version': version,
                    'source_sha': source_sha, 'dirty': dirty, 'suite': args.suite, 'platform': platform, 'arch': args.arch,
                    'compiler': args.compiler, 'system_libraries': links,
                    'sha256': {name: hashlib.sha256(data).hexdigest() for name, data in members.items()}}
        members['package.json'] = (json.dumps(metadata, sort_keys=True, indent=2) + '\n').encode('utf-8')
        bundle = scratch/'archive.tar.gz'
        _archive(bundle, members, epoch)
        unpacked = scratch/'consumer'
        _extract_verified(bundle, unpacked, members)
        shutil.rmtree(package_root)
        _smoke(unpacked, compiler, family, args.arch, links, static_name, shared_name, import_name, version)
        # Only expose a new output after the extracted consumers succeeded.
        with output.open('xb') as target, bundle.open('rb') as source:
            try:
                shutil.copyfileobj(source, target)
            except OSError:
                target.close()
                output.unlink()
                raise
        print(f'[bundle] channel={metadata["channel"]} version={version} {output}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tag')
    parser.add_argument('--check-version', action='store_true')
    parser.add_argument('--compiler', default='gcc')
    parser.add_argument('--arch', choices=['native', 'x86', 'x64'], default='native')
    parser.add_argument('--suite', default='all')
    parser.add_argument('--output')
    args = parser.parse_args()
    try:
        version = version_for(args.tag)
        if args.check_version:
            print(version)
        else:
            if not args.output or (args.tag and args.suite != 'all'):
                parser.error('a bundle requires --output; formal bundles require --suite all')
            if args.tag:
                subprocess.run([sys.executable, '-B', str(ROOT/'tools/check_release_maturity.py'), '--release'],
                               cwd=ROOT, check=True)
            build_bundle(args, version)
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        parser.exit(1, f'release bundle: {error}\n')


if __name__ == '__main__':
    main()
