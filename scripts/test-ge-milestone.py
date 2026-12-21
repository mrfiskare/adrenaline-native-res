#!/usr/bin/env python3
"""Exercise the acceptance gates without a console."""
from copy import deepcopy
from pathlib import Path
import runpy
import unittest

milestones = runpy.run_path(str(Path(__file__).with_name('ge-milestone.py')))
compare, correctness = milestones['compare'], milestones['correctness']


def run():
    setup = {'game_fps': [30, 30], 'draw_ms': [33, 33]}
    meta = dict.fromkeys(('boundary', 'firmware', 'cpu_mhz', 'gpu_mhz', 'bus_mhz', 'clock_policy', 'host', 'scene',
                          'settings', 'instrumentation', 'patch', 'source', 'resolution', 'warmup_ms', 'window_ms'), 'same')
    m = {'protocol': 1, 'tools': {}, 'helpers': {}, 'conditions': 'test', 'environment': {}, 'scenes': ['heavy'],
         'runs': 1, 'status': 'measured', 'artifacts': {'on-adrenaline-native-res.suprx': 'test'},
         'overhead': {'heavy': {'setups': {'stock': setup, 'nativeres': deepcopy(setup)},
                                'psp_clocks': [['psp_cpu=222', 'psp_bus=111']] * 6}},
         'live': {'heavy': [{'result': {'ok': True}, 'meta': meta, 'metrics': {
             'native.total': 900, 'fallback.total': 0, 'game.total': 900, 'native.interval_fps': 30,
             'game.interval_fps': 30, 'native.p95': 33, 'native.p99': 33, 'game.p95': 33, 'game.p99': 33}}]}}
    return m


class Gate(unittest.TestCase):
    def test_equal_cadence(self):
        report = compare(run(), run(), 0.05)
        self.assertEqual(report['errors'], [])
        self.assertFalse(report['optimization_accepted'])

    def test_faster_by_doing_less_fails(self):
        old, new = run(), run()
        new['overhead']['heavy']['setups']['nativeres']['draw_ms'] = [25, 25]
        new['live']['heavy'][0]['metrics'].update({'native.total': 899, 'fallback.total': 1})
        self.assertEqual(len(compare(old, new, 0.05)['errors']), 2)

    def test_missing_and_incompatible_data_fail(self):
        old, new = run(), run()
        del new['live']['heavy'][0]['metrics']['native.total']
        self.assertIn('heavy: missing native.total', compare(old, new, 0.05)['errors'])
        new['conditions'] = 'another-console'
        self.assertTrue(compare(old, new, 0.05)['errors'])

    def test_command_trace_and_pixels(self):
        cases = {'heavy:0': dict.fromkeys(('input', 'command_trace', 'color', 'depth'), 'a' * 64)}
        observed = {'artifact': 'test', 'cases': deepcopy(cases)}
        self.assertFalse(correctness(run(), {'cases': cases}, observed))
        observed['cases']['heavy:0']['command_trace'] = 'b' * 64
        self.assertTrue(correctness(run(), {'cases': cases}, observed))
        observed['artifact'] = 'different-artifact'
        self.assertTrue(correctness(run(), {'cases': cases}, observed))

    def test_separate_overhead_scenes(self):
        old, new = run(), run()
        extra_meta = deepcopy(old['live']['heavy'][0]['meta'])
        extra_meta['scene'] = 'fps60'
        for m in (old, new):
            m['scenes'] = ['heavy', 'fps60']
            m['overhead_scenes'] = ['heavy']
            m['live']['fps60'] = [{'result': {'ok': True}, 'meta': deepcopy(extra_meta),
                                   'metrics': deepcopy(m['live']['heavy'][0]['metrics'])}]
        self.assertEqual(compare(old, new, 0.05)['errors'], [])
        new['overhead_scenes'] = ['heavy', 'fps60']
        self.assertIn('benchmark overhead scene lists differ', compare(old, new, 0.05)['errors'])

    def test_fallback_opportunity_estimate_does_not_override_raw_gate(self):
        old, new = run(), run()
        fb_meta = deepcopy(old['live']['heavy'][0]['meta'])
        fb_meta['scene'] = 'gebench-fallback-v1'
        for m in (old, new):
            m['scenes'] = ['fallback']
            m['overhead_scenes'] = []
            m['live'] = {'fallback': [{'result': {'ok': True}, 'meta': deepcopy(fb_meta), 'metrics': {
                'native.total': 85, 'fallback.total': 881, 'game.total': 1798, 'native.interval_fps': 3.4,
                'game.interval_fps': 59.94, 'native.p95': 190, 'native.p99': 5160, 'game.p95': 16.7, 'game.p99': 16.7}}]}
        # Higher native throughput and a total below the estimate cannot prove
        # that the extra fallbacks actually occurred on CPU-drawn frames.
        new['live']['fallback'][0]['metrics'].update({'native.total': 712, 'fallback.total': 895, 'native.interval_fps': 28.4, 'native.p95': 33.2, 'native.p99': 36.2})
        ok = compare(old, new, 0.05)
        self.assertTrue(any('fallback.total' in e for e in ok['errors']))
        self.assertEqual(ok['fallback_analysis']['fallback']['raw_before'], 881)
        self.assertEqual(ok['fallback_analysis']['fallback']['raw_after'], 895)
        self.assertEqual(ok['fallback_analysis']['fallback']['estimated_cpu_opportunities_after'], 899)

        # Exceeding expected CPU-drawn fallbacks MUST fail.
        too_many = deepcopy(new)
        too_many['live']['fallback'][0]['metrics']['fallback.total'] = 900
        self.assertTrue(any('fallback.total' in e for e in compare(old, too_many, 0.05)['errors']))

        # Higher fallback count without improved native throughput MUST fail.
        no_gain = deepcopy(new)
        no_gain['live']['fallback'][0]['metrics'].update({'native.total': 85, 'native.interval_fps': 3.4, 'native.p95': 190, 'native.p99': 5160})
        self.assertTrue(any('fallback.total' in e for e in compare(old, no_gain, 0.05)['errors']))

    def test_render_input_correctness_field(self):
        oracle = {'cases': {'heavy:1': {
            'input': '1' * 64,
            'render_input': 'a' * 64,
            'command_trace': 'b' * 64,
            'color': 'c' * 64,
            'depth': 'd' * 64,
        }}}
        observed = {'artifact': 'test', 'cases': {'heavy:1': {
            'input': '2' * 64,  # unrelated .bss bytes on shared 1 KiB page differ
            'render_input': 'a' * 64,
            'command_trace': 'b' * 64,
            'color': 'c' * 64,
            'depth': 'd' * 64,
        }}}
        self.assertEqual(correctness(run(), oracle, observed), ['heavy:1: missing or mismatched input evidence'])
        observed['cases']['heavy:1']['input'] = '1' * 64
        self.assertEqual(correctness(run(), oracle, observed), [])
        observed['cases']['heavy:1']['render_input'] = 'f' * 64
        self.assertTrue(correctness(run(), oracle, observed))


if __name__ == '__main__':
    unittest.main()
