import os
import sys
import unittest

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))

from analytics.metrics import ABI_VERSION, compute_ewma, parse_codec_frame


class TestMetrics(unittest.TestCase):
    def test_ewma(self):
        self.assertEqual(compute_ewma([]), 0.0)
        self.assertAlmostEqual(compute_ewma([10.0, 20.0], alpha=0.5), 15.0)

    def test_parse_codec_frame(self):
        frame = parse_codec_frame('{"abi":1,"tag":"unit","value":7,"crc":123}')
        self.assertEqual(frame["abi"], ABI_VERSION)
        self.assertEqual(frame["tag"], "unit")

    def test_reject_bad_abi(self):
        with self.assertRaises(ValueError):
            parse_codec_frame('{"abi":99,"tag":"bad","value":1,"crc":0}')


if __name__ == "__main__":
    unittest.main()
