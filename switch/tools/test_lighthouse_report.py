import unittest

from lighthouse_report import summarize

PAD = 'open mission\n30.0 LUP 3000\n33.0 RRIGHT 3000\n'
PRESSES = ''.join(f'[{at}] input: script press at {at} s, frame {at * 50}\n' for at in (1, 30, 33))


def interval(t, fps, count, slow):
    return (f'[{t}] deko3d: {fps} fps | per frame: 500 draws 7 ms, 0 shaders 0 ms\n'
            'deko3d: resolution 1280x720 (1.000)\n'
            f'deko3d: frame ms p50 18 p99 24 max 28, {slow} of {count} over 17.5 | gpu 15 ms | title busy 19 ms\n')


LOG = (PRESSES + interval(31, 40, 80, 80) + interval(33, 50, 100, 95)
       + interval(35, 60, 120, 2) + interval(37, 45, 90, 90))


class WalkReport(unittest.TestCase):
    def test_only_complete_intervals(self):
        report = summarize(LOG, PAD)
        self.assertEqual(report['frames'], 220)
        self.assertEqual(report['fps'], 55)
        self.assertEqual(report['over_17_5'], 97)
        self.assertEqual(report['lowest_interval_fps'], 50)

    def test_capture_is_frame_weighted(self):
        self.assertNotIn('capture_ms', summarize(LOG, PAD))
        log = LOG.replace('title busy 19 ms', 'title busy 19 ms (capture 1.0)')
        log = log.replace('gpu 15 ms | title busy 19 ms (capture 1.0)', 'gpu 15 ms | title busy 19 ms (capture 0.5)', 2)
        report = summarize(log, PAD)
        self.assertAlmostEqual(report['capture_ms'], 170 / 220)
        self.assertAlmostEqual(report['capture_us_per_draw'], 340 / 220)

    def test_missing_interval(self):
        with self.assertRaisesRegex(ValueError, 'missing'):
            summarize(LOG.replace('[35]', '[36]'), PAD)

    def test_invalid_runs(self):
        for log in (PRESSES, LOG + LOG, LOG.replace('33 s', '37 s'), LOG.replace('1280x720', '960x540')):
            with self.assertRaises(ValueError):
                summarize(log, PAD)


if __name__ == '__main__':
    unittest.main()
