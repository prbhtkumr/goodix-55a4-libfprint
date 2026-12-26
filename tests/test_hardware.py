"""Exercise the guided test's safety and result handling without a reader."""

import importlib.util
import unittest
from pathlib import Path
from unittest.mock import Mock, patch


path = Path(__file__).resolve().parents[1] / "scripts/test-hardware.py"
spec = importlib.util.spec_from_file_location("hardware", path)
hardware = importlib.util.module_from_spec(spec)
spec.loader.exec_module(hardware)


class HardwareTest(unittest.TestCase):
    def setUp(self):
        self.dev = Mock()
        self.dev.ListEnrolledFingers.return_value = ["right-index-finger"]
        self.enterContext(patch.object(hardware, "reader", return_value=self.dev))
        self.enterContext(patch.object(hardware, "SETTLE", 0))
        self.enterContext(patch("builtins.input", side_effect=lambda prompt:
                                "right-middle-finger" if prompt.startswith("Type ") else ""))

    def test_occupied_slot_is_refused_after_claim(self):
        with self.assertRaisesRegex(RuntimeError, "Refusing to replace"):
            hardware.scan("right-index-finger", "enroll")
        self.dev.Claim.assert_called_once_with("(s)", "")
        self.dev.EnrollStart.assert_not_called()
        self.dev.Release.assert_called_once()

    def test_unexpected_match_stops_before_enrollment(self):
        results = []
        with patch.object(hardware, "scan", return_value=("verify-match", [])):
            with self.assertRaisesRegex(RuntimeError, "Unexpected match"):
                hardware.qualify(results)
        self.assertEqual(results[-1], ("Wrong finger 1", "FAIL", "verify-match"))

    def test_completion_alone_does_not_pass_retry_or_resume(self):
        match = ("verify-match", [])
        results = []
        scans = [match, match, ("verify-no-match", [])] * 3 + [
            ("cancelled", []), match, ("enroll-completed", ["enroll-completed"]), match, match]
        with patch.object(hardware, "scan", side_effect=scans):
            hardware.qualify(results)
        marks = {label: mark for label, mark, _ in results}
        self.assertEqual(marks["Fresh enrollment"], "PASS")
        self.assertEqual(marks["fprintd retry"], "UNTESTED")
        self.assertEqual(marks["After resume"], "SKIP")

    def test_follow_up_checks_retry_and_resume_only(self):
        results = []
        match = ("verify-match", [])
        scans = [("enroll-completed", ["enroll-retry-scan", "enroll-completed"]), match, match, match]
        with patch.object(hardware, "scan", side_effect=scans) as scan, \
                patch.object(hardware, "sleep_clock", side_effect=[0, 10]):
            hardware.qualify(results, follow_up=True)
        self.assertEqual([c.args for c in scan.call_args_list], [
            ("right-middle-finger", "enroll"), ("right-middle-finger", "verify"),
            ("right-index-finger", "verify"), ("right-index-finger", "verify")])
        self.assertIn(("fprintd retry", "PASS", "retry then completion"), results)
        self.assertIn(("After resume", "PASS", "verify-match"), results)

    def test_unexpected_reply_in_pinned_driver_log(self):
        line = "1798280076.884564 host fprintd[1]: Didn't excpect a reply for command: 0x36"
        with patch.object(hardware.subprocess, "run", return_value=Mock(stdout=line)), \
                self.assertLogs(level="INFO") as logs:
            hardware.diagnostics(1798279850)
        self.assertIn("0x36 (1)", logs.output[-1])
