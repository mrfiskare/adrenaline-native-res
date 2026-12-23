#!/usr/bin/env python3
"""Build ge-bench recorder off/on in an isolated copy of a NativeRes revision."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
BENCH_PIN = '921721fd59570b0917aaae63671059cff7da173f'


def command(*args, cwd=ROOT, env=None, capture=False, **kw):
    return subprocess.run(args, cwd=cwd, env=env, check=True, capture_output=capture, **kw).stdout


def identity(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--revision', default='HEAD')
    p.add_argument('--bench', type=Path, default=ROOT.parent / 'ge-bench')
    p.add_argument('--bench-revision', default=BENCH_PIN, help='recorder from another exact ge-bench commit, for tests '
                   'of real games; milestones use the default')
    p.add_argument('--out', type=Path, required=True)
    p.add_argument('--ge-gxm', action='store_true')
    p.add_argument('--ge-gxm-candidate', help='test an exact renderer revision without advancing the lock')
    p.add_argument('--ge-oracle', action='store_true', help='private oracle capture build; not for performance measurement')
    p.add_argument('--ge-profile', action='store_true', help="times ge-gxm's front end; its clocks cost time themselves")
    p.add_argument('--ge-caches', action='store_true', help='keeps draw states and models from frame to frame; experimental')
    p.add_argument('--working-tree', action='store_true', help='development only; hashes sources and marks build dirty')
    a = p.parse_args()
    bench = a.bench.resolve()
    if command('git', 'rev-parse', 'HEAD', cwd=bench, capture=True, text=True).strip() != a.bench_revision or command(
            'git', 'status', '--porcelain', cwd=bench, capture=True):
        p.error(f'use clean ge-bench {a.bench_revision}')
    revision = command('git', 'rev-parse', '--verify', a.revision + '^{commit}', capture=True, text=True).strip()
    if a.working_tree and a.revision != 'HEAD':
        p.error('--working-tree must be based on HEAD')
    if a.ge_gxm_candidate and not a.ge_gxm:
        p.error('--ge-gxm-candidate requires --ge-gxm')
    if a.ge_oracle and not a.ge_gxm:
        p.error('--ge-oracle requires --ge-gxm')
    if a.ge_profile and not a.ge_gxm:
        p.error('--ge-profile requires --ge-gxm')
    if a.ge_caches and not a.ge_gxm:
        p.error('--ge-caches requires --ge-gxm')
    env = os.environ.copy()
    env.setdefault('PSPDEV', '/usr/local/pspdev')
    env.setdefault('VITASDK', '/usr/local/vitasdk')
    env['PATH'] = os.pathsep.join((str(Path.home() / '.cargo/bin'), env['VITASDK'] + '/bin', env['PSPDEV'] + '/bin', env['PATH']))
    env.setdefault('NATIVERES_CARGO_HOME', str(Path.home() / '.cargo'))
    for key in ('BENCH_MEASURE', 'GE_GXM_CANDIDATE', 'GE_ORACLE', 'GE_PROFILE', 'GE_CACHES', 'GE_FEATURES', 'CARGO_TARGET_DIR'):
        env.pop(key, None)
    if a.ge_gxm_candidate:
        env['GE_GXM_CANDIDATE'] = a.ge_gxm_candidate
    if a.ge_oracle:
        env['GE_ORACLE'] = '1'
    if a.ge_profile:
        env['GE_PROFILE'] = '1'
    if a.ge_caches:
        env['GE_CACHES'] = '1'
    out = a.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    patches = bench / 'patches'
    manifest = {'revision': revision, 'working_tree': a.working_tree, 'ge_bench': a.bench_revision,
                'renderer': 'ge-gxm' if a.ge_gxm else 'nativeres', 'artifacts': {}}
    if a.ge_gxm_candidate:
        manifest['ge_gxm_candidate'] = a.ge_gxm_candidate
    if a.ge_oracle:
        manifest['ge_oracle'] = True
    if a.ge_profile:
        manifest['ge_profile'] = True
    if a.ge_caches:
        manifest['ge_caches'] = True
    # Keep the worktree outside the enclosing Cargo workspace; an excluded
    # ge-gxm checkout would otherwise discover the outer workspace.
    with tempfile.TemporaryDirectory(prefix='nativeres-build-') as temp:
        src = Path(temp)
        command('git', 'worktree', 'add', '--detach', str(src), revision)
        try:
            if a.working_tree:
                files = command('git', 'ls-files', '-z', '--cached', '--others', '--exclude-standard', capture=True)
                manifest['source_files'] = {}
                for name in sorted(set(os.fsdecode(path) for path in files.split(b'\0') if path)):
                    source, dest = ROOT / name, src / name
                    if not source.is_file():
                        dest.unlink(missing_ok=True)
                        continue
                    dest.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copyfile(source, dest)
                    manifest['source_files'][name] = identity(source)
            measurement = patches / 'nativeres-measure.patch'
            exclusions = []
            if '[features]\nge-gxm' in (src / 'vita/Cargo.toml').read_text():
                exclusions = ['--exclude=' + file for file in ('vita/Cargo.toml', 'plugin/Cargo.toml', 'scripts/build-plugin.sh')]
            command('git', 'apply', *exclusions, str(measurement), cwd=src)
            recorder = patches / 'bench_measure.rs'
            shutil.copyfile(recorder, src / 'vita/src/bench_measure.rs')
            manifest['instrumentation'] = {file.name: identity(file) for file in (measurement, recorder)}
            if not exclusions and '--section-ordering-file' not in command('arm-vita-eabi-ld', '--help', env=env, capture=True, text=True):
                compat = patches / 'vitasdk-linker-compat.patch'
                command('git', 'apply', str(compat), cwd=src)
                manifest['instrumentation'][compat.name] = identity(compat)
            for mode in ('off', 'on'):
                build_env = dict(env, GE_GXM=str(int(a.ge_gxm)))
                if mode == 'on':
                    build_env['BENCH_MEASURE'] = '1'
                with (out / f'{mode}.log').open('wb') as log:
                    command('sh', 'scripts/build-plugin.sh', cwd=src, env=build_env, stdout=log, stderr=subprocess.STDOUT)
                for name in ('adrenaline-native-res.suprx', 'nativeres.prx'):
                    dest = out / f'{mode}-{name}'
                    shutil.copyfile(src / 'target' / name, dest)
                    manifest['artifacts'][dest.name] = identity(dest)
            if a.ge_gxm:
                manifest['dependency'] = json.loads((src / 'target/ge-gxm/source/build/vita/nativeres-dependency.json').read_text())
        finally:
            command('git', 'worktree', 'remove', '--force', str(src))
    (out / 'build.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')


if __name__ == '__main__':
    main()
