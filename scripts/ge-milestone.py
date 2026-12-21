#!/usr/bin/env python3
"""Collect a durable ge-bench milestone or compare it to its predecessor and stock."""

import argparse
import importlib.util
import json
import math
import os
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
TOOLS = {
    'ge-bench': '921721fd59570b0917aaae63671059cff7da173f',
    'ge-vita-companion': 'afec69b1597717213463d87bdd519bb726c6b105',
}
SCENES = ('heavy', 'fps60', 'fps30', 'fps20', 'mixed', 'fallback')


def git(root, *args):
    return subprocess.check_output(['git', '-C', str(root), *args], text=True).strip()


def write(path, data):
    path.write_text(json.dumps(data, indent=2, allow_nan=False) + '\n', encoding='utf-8')


def summary(path):
    meta, metrics = {}, {}
    for line in path.read_text(encoding='utf-8').splitlines():
        kind, *fields = line.split('\t')
        if kind == 'meta':
            meta[fields[0]] = fields[1]
        elif kind == 'aggregate':
            metrics[fields[0]] = float(fields[1])
    # ge-bench omits these counters when no events of that kind occurred in a valid gb1 run.
    for name in ('repeat.total', 'fallback.total'):
        metrics.setdefault(name, 0)
    return {'meta': meta, 'metrics': metrics}


def collect(args):
    if not args.authorized:
        raise ValueError('pass --authorized to allow ge-bench to restart Adrenaline and stage its test plugins')
    bench_root = args.bench.resolve()
    companion = args.companion.resolve()
    for name, repo in zip(TOOLS, (bench_root, companion)):
        if git(repo, 'rev-parse', 'HEAD') != TOOLS[name] or git(repo, 'status', '--porcelain'):
            raise ValueError(f'{name} must be clean at {TOOLS[name]}')
    spec = importlib.util.spec_from_file_location('bench', bench_root / 'tools/bench.py')
    bench = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(bench)
    bench.COMPANION = companion
    bench.PLUGIN = args.artifacts.resolve() / 'on-adrenaline-native-res.suprx'
    bench.NATIVERES = args.revision
    off = bench.PLUGIN.with_name('off-adrenaline-native-res.suprx')
    helpers = {name: bench.sha256(bench.DEVICE / name) for name in ('EBOOT.PBP', 'gebench_boot.prx', 'envprobe.vpk')}
    identity = {name: bench.sha256(args.artifacts / name) for name in (
        off.name, bench.PLUGIN.name, 'off-nativeres.prx', 'on-nativeres.prx')}
    build = json.loads(args.build.read_text(encoding='utf-8'))
    if build.get('ge_oracle'):
        raise ValueError('oracle capture builds must not be used for performance collection')
    if build['revision'] != args.revision or build['renderer'] != args.renderer or build['artifacts'] != identity:
        raise ValueError('artifact identities do not match the build manifest')
    if not re.fullmatch('[0-9a-f]{40}', args.revision):
        raise ValueError('use a full NativeRes Git revision')
    scenes = args.scene or list(SCENES)
    if len(set(scenes)) != len(scenes):
        raise ValueError('duplicate scene')
    overhead_scenes = args.overhead_scene or list(scenes)
    if len(set(overhead_scenes)) != len(overhead_scenes):
        raise ValueError('duplicate overhead scene')
    args.out.mkdir(parents=True, exist_ok=False)
    report = {'protocol': 1, 'milestone': args.milestone, 'renderer': args.renderer,
              'revision': args.revision, 'tools': TOOLS, 'helpers': helpers, 'artifacts': identity,
              'conditions': args.conditions, 'scenes': scenes, 'overhead_scenes': overhead_scenes,
              'runs': args.runs,
              'build': build,
              'overhead': {}, 'live': {}, 'status': 'incomplete'}
    journal = args.out / 'milestone.json'
    write(journal, report)

    def retain(result):
        src = bench_root / result['directory']
        # Preserve evidence outside ge-bench's rotating directory; do not copy private backups.
        shutil.copytree(src, args.out / src.name)
        return src

    try:
        with bench.exclusive():
            bench.prepare_vita()
            report['environment'] = bench.vita_env()
            write(journal, report)
            for scene in overhead_scenes:
                result = bench.overhead(argparse.Namespace(scene=scene))
                src = retain(result)
                result['psp_clocks'] = [re.findall(r'psp_(?:cpu|bus)=\d+', p.read_text())
                                        for p in sorted(src.glob('*/scene.log'))]
                report['overhead'][scene] = result
                write(journal, report)
            try:
                env = bench.install_live(bench.vita_env)
                for scene in scenes:
                    report['live'][scene] = []
                    for _ in range(args.runs):
                        src = bench.new_run(f'live-{scene}')
                        try:
                            result = bench.record(scene, src, env)
                        finally:
                            shutil.copytree(src, args.out / src.name)
                        report['live'][scene].append({'result': result, **summary(src / 'summary.tsv')})
                        write(journal, report)
            finally:
                bench.restore()
        report['status'] = 'measured'
    except bench.Failure as error:
        report['status'] = 'not-run' if error.code == bench.NOT_RUN else 'failed'
        report['error'] = str(error)
        return error.code
    finally:
        write(journal, report)
    return 0


def compare(before, after, tolerance):
    errors = []
    shared = ('protocol', 'tools', 'helpers', 'conditions', 'environment', 'scenes', 'runs')
    if any(key not in before or key not in after or before[key] != after[key] for key in shared):
        return {'errors': ['benchmark conditions or workload identities differ'], 'scenes': {}}
    before_overhead = before.get('overhead_scenes', before['scenes'])
    after_overhead = after.get('overhead_scenes', after['scenes'])
    if before_overhead != after_overhead:
        return {'errors': ['benchmark overhead scene lists differ'], 'scenes': {}}
    if any(run.get('status') != 'measured' for run in (before, after)):
        return {'errors': ['both hardware milestones must be measured'], 'scenes': {}}
    results = {}
    fallback_analysis = {}
    for scene in before_overhead:
        a, b = (run['overhead'][scene] for run in (before, after))
        clocks = a['psp_clocks'] + b['psp_clocks']
        if len(clocks) != 12 or len({tuple(c) for c in clocks if len(c) == 2}) != 1 or any(len(c) != 2 for c in clocks):
            errors.append(f'{scene}: missing or changed PSP clocks')
        rows = {name: {metric: statistics.median(values) for metric, values in data.items()
                       if metric in ('game_fps', 'draw_ms')}
                for name, data in b['setups'].items()}
        results[scene] = rows
        for metric, lower in (('game_fps', False), ('draw_ms', True)):
            stock = rows['stock'][metric]
            old_stock = statistics.median(a['setups']['stock'][metric])
            if not old_stock or abs(stock / old_stock - 1) > tolerance:
                errors.append(f'{scene}: stock {metric} drift')
            for ref, target in (('stock', stock), ('preceding', statistics.median(a['setups']['nativeres'][metric]))):
                value = rows['nativeres'][metric]
                rows['nativeres'][f'{metric}_vs_{ref}_percent'] = (value / target - 1) * 100
                lost = value > target * (1 + tolerance) if lower else value < target * (1 - tolerance)
                if lost:
                    errors.append(f'{scene}: {metric} loss against {ref}')
    for scene in before['scenes']:
        old, new = (run['live'][scene] for run in (before, after))
        if len(old) != before['runs'] or len(new) != after['runs']:
            errors.append(f'{scene}: incomplete live recordings')
            continue
        keys = ('boundary', 'firmware', 'cpu_mhz', 'gpu_mhz', 'bus_mhz', 'clock_policy', 'host', 'scene',
                'settings', 'instrumentation', 'patch', 'source', 'resolution', 'warmup_ms', 'window_ms')
        for rep in old + new:
            if not rep['result']['ok'] or any(rep['meta'].get(k) is None or rep['meta'][k] != old[0]['meta'][k] for k in keys):
                errors.append(f'{scene}: incompatible live acquisition')
        def med(reps, key):
            return statistics.median(x['metrics'][key] for x in reps)

        for key in ('native.total', 'fallback.total', 'game.total', 'native.interval_fps', 'game.interval_fps',
                    'native.p95', 'native.p99', 'game.p95', 'game.p99'):
            try:
                initial, final = med(old, key), med(new, key)
            except KeyError:
                errors.append(f'{scene}: missing {key}')
                continue
            if key == 'fallback.total' and old[0]['meta'].get('scene') == 'gebench-fallback-v1':
                old_game = med(old, 'game.total')
                new_game = med(new, 'game.total')
                fallback_analysis[scene] = {
                    'raw_before': initial,
                    'raw_after': final,
                    'estimated_cpu_opportunities_before': old_game / 2,
                    'estimated_cpu_opportunities_after': new_game / 2,
                    'limitation': 'The scene alternates by vblank, not frame number. '
                                  'Aggregate totals cannot attribute a fallback to a CPU-drawn frame.',
                }
            lost = final > initial if key == 'fallback.total' else (
                final < initial if key == 'native.total' else
                final > initial * (1 + tolerance) if '.p' in key else final < initial * (1 - tolerance))
            if lost or not math.isfinite(initial) or not math.isfinite(final):
                errors.append(f'{scene}: regressed {key} ({initial:g} → {final:g})')
    report = {'errors': errors, 'scenes': results,
              'optimization_accepted': False,
              'limitation': 'Cadence gate only; matching GE command and image/depth evidence is mandatory for acceptance.'}
    if fallback_analysis:
        report['fallback_analysis'] = fallback_analysis
    return report


def correctness(run, oracle, observed):
    """Require every reviewed case to keep its ordered GE trace and pixel result."""
    candidate = run['artifacts']['on-adrenaline-native-res.suprx']
    if observed.get('artifact') != candidate or not oracle.get('cases'):
        return ['missing correctness corpus or correctness evidence for a different artifact']
    cases = observed.get('cases', {})
    if cases.keys() != oracle['cases'].keys():
        return ['correctness case inventory changed']
    errors = []
    for case, expected in oracle['cases'].items():
        actual = cases[case]
        # Compare the live frame against a replay of the exact same capture.
        # A diagnostic projection of the input is not a substitute for it.
        fields = ('input', 'command_trace', 'color', 'depth')
        if 'render_input' in expected:
            fields += ('render_input',)
        for field in fields:
            value = expected.get(field)
            if not isinstance(value, str) or not re.fullmatch('[0-9a-f]{64}', value) or actual.get(field) != value:
                errors.append(f'{case}: missing or mismatched {field} evidence')
    return errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='command', required=True)
    run = sub.add_parser('collect')
    run.add_argument('milestone')
    run.add_argument('--revision', required=True)
    run.add_argument('--renderer', required=True)
    run.add_argument('--conditions', required=True, help='stable lab/setup ID; see docs')
    for arg in ('artifacts', 'out', 'build'):
        run.add_argument(f'--{arg}', type=Path, required=True)
    for name, option in (('ge-bench', 'bench'), ('ge-vita-companion', 'companion')):
        run.add_argument(f'--{option}', type=Path, default=Path(os.environ.get(name.upper().replace('-', '_'), ROOT.parent / name)))
    run.add_argument('--scene', choices=SCENES, action='append')
    run.add_argument('--overhead-scene', choices=SCENES, action='append',
                     help='scenes to measure with ABCCBA overhead (defaults to --scene list)')
    run.add_argument('--runs', type=int, default=2)
    run.add_argument('--authorized', action='store_true')
    check = sub.add_parser('compare')
    check.add_argument('before', type=Path)
    check.add_argument('after', type=Path)
    check.add_argument('--percent', type=float, default=5)
    check.add_argument('--oracle', type=Path, help='reviewed command and pixel hashes')
    check.add_argument('--evidence', type=Path, help='actual candidate command and pixel hashes')
    check.add_argument('--cadence-only', action='store_true', help='report performance without accepting correctness')
    args = parser.parse_args()
    try:
        if args.command == 'collect':
            if args.runs < 1:
                parser.error('--runs must be positive')
            return collect(args)
        if not 0 <= args.percent < 100:
            parser.error('--percent must be in [0, 100)')
        def load(path):
            return json.loads(path.read_text(encoding='utf-8'))

        before, after = load(args.before), load(args.after)
        report = compare(before, after, args.percent / 100)
        if not args.cadence_only:
            if not args.oracle or not args.evidence:
                report['errors'].append('correctness evidence required; supply --oracle and --evidence')
            else:
                report['errors'].extend(correctness(after, load(args.oracle), load(args.evidence)))
            if after.get('build', {}).get('working_tree', True):
                report['errors'].append('acceptance requires a clean revision build')
            if after.get('build', {}).get('ge_gxm_candidate'):
                report['errors'].append('acceptance requires the renderer from ge-gxm.lock')
            if after.get('build', {}).get('ge_oracle'):
                report['errors'].append('oracle capture builds must not be used for performance collection')
            report['optimization_accepted'] = not report['errors']
            report.pop('limitation', None)
        print(json.dumps(report, indent=2, allow_nan=False))
        return int(bool(report['errors']))
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        print(str(error), file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
