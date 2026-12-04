# SPDX-License-Identifier: GPL-2.0-only
import importlib.util
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location('checker', Path(__file__).resolve().parents[1] / 'tools/check-timekeeping.py')
checker = importlib.util.module_from_spec(spec)
spec.loader.exec_module(checker)


class TimingTest(unittest.TestCase):
    def test_fixed_rate_with_ssh_overhead(self):
        self.assertAlmostEqual(checker.estimate_rate(2.1, 10.1, 2, 10), 1.0)

    def test_scaled_clock(self):
        for rate in (1200 / 900, 1400 / 900):
            with self.subTest(rate=rate):
                self.assertAlmostEqual(checker.estimate_rate(2/rate+.1, 10/rate+.1, 2, 10), rate)

    def test_scaled_guest_with_correct_sleep_deadline(self):
        rate = 1400 / 900
        self.assertAlmostEqual(checker.estimate_rate(2.1, 10.1, 2*rate, 10*rate), rate)
        self.assertAlmostEqual(checker.estimate_rate(2.1, 10.1, 2, 10), 1)

    def test_guest_elapsed(self):
        self.assertAlmostEqual(checker.guest_elapsed('100.00 200.0\n110.00 210.0\n'), 10)
        for output in ('100 1\n99 2\n', 'nan 1\n110 2\n', 'bad', '1 1\n1 1\n', '\n1 1\n'):
            with self.subTest(output=output), self.assertRaises(ValueError):
                checker.guest_elapsed(output)

    def test_invalid_pairs(self):
        for pair in ((10, 2, 2, 10), (2, 10, 10, 2), (2, 2, 2, 10)):
            with self.subTest(pair=pair), self.assertRaises(ValueError):
                checker.estimate_rate(*pair)


if __name__ == '__main__':
    unittest.main()
