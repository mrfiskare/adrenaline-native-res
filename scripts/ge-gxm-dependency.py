#!/usr/bin/env python3
"""Build and validate the immutable ge-gxm dependency using its own build."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
LOCK = ROOT / 'ge-gxm.lock'
UPSTREAM = 'https://github.com/mrfiskare/ge-gxm.git'
TARGET = 'armv7-sony-vita-newlibeabihf'


def run(*args, cwd=ROOT, capture=False, env=None):
    result = subprocess.run(args, cwd=cwd, check=True, text=True, capture_output=capture, env=env)
    return result.stdout.strip() if capture else None


def git(repo, *args):
    return run('git', '-c', f'safe.directory={repo}', *args, cwd=repo, capture=True)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def checkout(pin):
    # An unpublished renderer revision can be tested locally without pushing
    # it or linking against a mutable working tree.
    source = os.environ.get('GE_GXM_REPOSITORY')
    remote = str(Path(source).resolve(strict=True)) if source else UPSTREAM
    dest = ROOT / 'target/ge-gxm/source'
    dest.parent.mkdir(parents=True, exist_ok=True)
    if (dest / '.git').exists():
        present = git(dest, 'rev-parse', 'HEAD')
        if git(dest, 'status', '--porcelain'):
            raise ValueError(f'dirty build checkout: {dest}')
        if present != pin:
            # Keep old source and artifacts intact; Cargo needs one exact exclusion path.
            dest.rename(Path(tempfile.mkdtemp(prefix=present + '-', dir=dest.parent)) / 'source')
    if not (dest / '.git').exists():
        # Stage a fresh clone so a failed fetch cannot poison a later build.
        with tempfile.TemporaryDirectory(dir=dest.parent) as stage:
            repo = Path(stage) / 'src'
            repo.mkdir()
            git(repo, 'init', '-q')
            git(repo, 'fetch', '--depth=1', '--', remote, pin)
            git(repo, 'checkout', '--detach', pin)
            repo.rename(dest)
    if git(dest, 'rev-parse', 'HEAD') != pin or git(dest, 'status', '--porcelain'):
        raise ValueError(f'not a clean checkout of {pin}: {dest}')
    return dest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('command', choices=('build', 'host', 'update'))
    parser.add_argument('revision', nargs='?', help='candidate full SHA for update')
    args = parser.parse_args()
    if (args.command == 'update') != bool(args.revision):
        parser.error('update requires a candidate revision; build and host use ge-gxm.lock')
    pin = args.revision or os.environ.get('GE_GXM_CANDIDATE') or LOCK.read_text(encoding='ascii').strip()
    if not re.fullmatch('[0-9a-f]{40}', pin):
        parser.error('expected a full lowercase Git SHA')
    src = checkout(pin)
    env = os.environ.copy()
    env['VITASDK'] = env.get('VITASDK', '/usr/local/vitasdk')
    env['PATH'] = str(Path(env['VITASDK']) / 'bin') + os.pathsep + env['PATH']
    if args.command in ('host', 'update'):
        run('sh', 'tools/build.sh', 'host', cwd=src, env=env)
        run('cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Ivita/ge-gxm/tests', '-I' + str(src / 'include'),
            'vita/ge-gxm/frame.c', 'vita/ge-gxm/tests/frame_test.c', '-o', str(src / 'build/frame-test'), env=env)
        run(str(src / 'build/frame-test'), env=env)
        run('cargo', '+nightly-2026-10-01', 'build', '--release', '--locked', cwd=src,
            env=dict(env, CARGO_TARGET_DIR=str(src / 'build/rust')))
        host_lib = src / 'build/rust/release/libgefront.a'
        if host_lib.is_file():
            run('cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I' + str(src / 'include'),
                'vita/ge-gxm/tests/front_integration_test.c', str(host_lib),
                '-lm', '-lpthread', '-ldl', '-o', str(src / 'build/front-integration-test'), env=env)
            run(str(src / 'build/front-integration-test'), env=env)
    if args.command == 'build':
        run('sh', 'tools/build.sh', cwd=src, env=env)
        out = src / 'build/vita'
        compiler = 'arm-vita-eabi-gcc'
        run(compiler, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-I' + str(src / 'include'),
            '-c', 'vita/ge-gxm/frame.c', '-o', str(out / 'nativeres-ge-frame.o'), env=env)
        # Resolve the bridge against the real public libraries at target link time.
        front = src / f'build/rust/{TARGET}/release/libgefront.a'
        # Older VitaSDK ar defaults to wall-clock archive headers. Repack the
        # upstream-built objects without changing their bytes or compilation.
        archive = out / 'libgegxm-deterministic.a'
        archive.unlink(missing_ok=True)
        run('arm-vita-eabi-ar', 'rcsD', str(archive), str(out / 'gxm.o'), str(out / 'surfaces.o'), env=env)
        run('arm-vita-eabi-ld', '-r', '-o', str(out / 'nativeres-ge-frame.linked.o'),
            str(out / 'nativeres-ge-frame.o'), str(archive), str(front), env=env)
        unresolved = run('arm-vita-eabi-nm', '-u', str(out / 'nativeres-ge-frame.linked.o'), capture=True, env=env)
        if any(re.search(r'\bge_\w+$', line) for line in unresolved.splitlines()):
            raise ValueError('ge-gxm API symbols missing from target link')
        linked = out / 'nativeres-ge-frame.linked.o'
        defined = run('arm-vita-eabi-nm', '--defined-only', '--extern-only', str(linked), capture=True, env=env)
        # Keep the C interfaces, isolate Rust runtime and shared core symbols from
        # the plugin's separately compiled Rust workspace.
        keep = out / 'nativeres-ge-symbols.txt'
        keep.write_text('\n'.join(line.split()[-1] for line in (defined + '\n' + unresolved).splitlines()
                                  if line.split()[-1].startswith(('ge_', 'nativeres_ge_')) or line.split()[0] == 'U') + '\n')
        run('arm-vita-eabi-objcopy', '--keep-global-symbols=' + str(keep),
            *('--redefine-sym=' + f'{name}=nativeres_ge_{name}' for name in ('malloc', 'calloc', 'free', 'abort')),
            str(linked), str(out / 'nativeres-ge-frame.plugin.o'), env=env)
        manifest = json.loads((out / 'gecheck.build.json').read_text(encoding='utf-8'))
        if manifest['revision'] != pin or not manifest['nativeres'] or manifest['package'] != sha(out / 'gecheck.vpk'):
            raise ValueError('ge-gxm provenance mismatch')
        manifest['archives'] = {p.name: sha(p) for p in (archive, front)}
        manifest['plugin_object'] = sha(out / 'nativeres-ge-frame.plugin.o')
        manifest['bridge'] = {name: sha(ROOT / 'vita/ge-gxm' / name) for name in ('frame.c', 'frame.h')}
        manifest['toolchain'] = {'cc': run(compiler, '-dumpfullversion', capture=True, env=env),
                                 'rust': run('rustc', '+nightly-2026-10-01', '--version', capture=True, env=env)}
        (out / 'nativeres-dependency.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
        print(out / 'nativeres-dependency.json')
    if args.command == 'update':
        env.pop('BENCH_MEASURE', None)
        run('sh', 'scripts/build-plugin.sh', env=dict(env, GE_GXM='1', GE_GXM_CANDIDATE=pin))
        if pin != LOCK.read_text(encoding='ascii').strip():
            candidate = LOCK.with_suffix('.lock.new')
            candidate.write_text(pin + '\n', encoding='ascii', newline='\n')
            os.replace(candidate, LOCK)


if __name__ == '__main__':
    main()
