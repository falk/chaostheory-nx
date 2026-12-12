import unittest
from cpu_report import summarize


def row(seconds, endpoint, frames=60, cpu=500, wall=1000, hz=1000, valid=1, name='game_14'):
    return (f'[{seconds:.3f}] [info] CPU service {name} valid={valid} rc=0 '
            f'frames={frames} cpu_ticks={cpu} wall_ticks={wall} tick_hz={hz} end_ticks={endpoint}')


class CpuReportTests(unittest.TestCase):
    def test_weight_by_frames_and_time(self):
        text = '\n'.join([row(11,1),row(13,2,frames=30,cpu=100,wall=2000)])
        group = summarize(text,9,14)['threads']['game_14']
        self.assertEqual(group['frames'],90)
        self.assertAlmostEqual(group['cpu_ms_per_frame'],600/90)
        self.assertAlmostEqual(group['cpu_percent'],20)

    def test_invalid_duplicate_and_partial_interval(self):
        a=row(12,3)
        text='\n'.join([row(10,1,valid=0),row(10.5,2,wall=2000),a,a])
        group=summarize(text,10,13)['threads']['game_14']
        self.assertEqual((group['invalid'],group['intervals'],group['frames']),(1,1,60))

    def test_last_epoch_and_separate_threads(self):
        text='\n'.join([row(20,1),row(10,2,name='render'),row(12,3)])
        result=summarize(text,9,13)
        self.assertEqual(result['epoch'],1)
        self.assertEqual(result['threads']['game_14']['frames'],60)
        self.assertEqual(result['threads']['render']['frames'],60)

    def test_unavailable_is_null(self):
        group=summarize(row(10,1,valid=0),9,11)['threads']['game_14']
        self.assertIsNone(group['cpu_ms_per_frame'])

    def test_truncated_record_fails(self):
        with self.assertRaises(ValueError):
            summarize('[10.0] [info] CPU service game_14 valid=1 end_ticks=123',9,11)

    def test_invalid_values_fail(self):
        for record in [row(10,1,frames=0),row(10,1,hz=0),row(10,1,cpu=-1)]:
            with self.assertRaises(ValueError):
                summarize(record,9,11)

    def test_missing_window_or_records_fails(self):
        for text in ['',row(20,1)]:
            with self.assertRaises(ValueError):
                summarize(text,9,11)


if __name__ == '__main__':
    unittest.main()
