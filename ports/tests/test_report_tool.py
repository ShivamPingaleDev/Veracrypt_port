#!/usr/bin/env python3
"""The result tool must never turn a broken run into a pass."""

from __future__ import annotations

import csv
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import test_report as report  # noqa: E402


def suite(*results: str) -> report.Suite:
    return report.Suite("s", checks=[report.Check("t", f"c{i}", r) for i, r in enumerate(results)])


class JudgeTests(unittest.TestCase):
    def test_only_a_clean_run_passes(self) -> None:
        self.assertTrue(report.judge(suite("pass", "skip"), 0).ok)
        for checks, code in (
            ((), 0),  # said nothing
            (("skip",), 0),  # ran nothing
            (("pass", "fail"), 0),  # exit 0 hides a failure
            (("pass",), 1),  # failed after its checks
            (("pass",), -11),  # crashed
            (("pass",), None),  # stopped for time
        ):
            with self.subTest(checks=checks, code=code):
                s = report.judge(suite(*checks), code)
                self.assertFalse(s.ok)
                self.assertTrue(s.problem)

    def test_no_suites_is_not_a_pass(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            self.assertFalse(report.write(Path(d), [], {}, []))


class ParseTests(unittest.TestCase):
    def test_native(self) -> None:
        checks, data = report.parse_native(
            "x", "--- part\n  ok  one\n FAIL two\n  ok  [scope] three\ndata open_ms 12.5 ms\n3 passed, 1 failed\nFAIL: four\n"
        )
        self.assertEqual([(c.name, c.result) for c in checks],
                         [("one", "pass"), ("two", "fail"), ("[scope] three", "pass"), ("four", "fail")])
        self.assertEqual(data, [("x.open_ms", 12.5, "ms")])

    def test_native_without_a_line_per_check(self) -> None:
        checks, _ = report.parse_native("x", "RUN  test_one\nRUN  test_two\n")
        self.assertEqual([c.name for c in checks], ["test_one", "test_two"])
        checks, _ = report.parse_native("x", "== part\n2108 passed, 0 failed\n")
        self.assertEqual([(c.name, c.result) for c in checks], [("2108 checks, counted by the test", "pass")])
        self.assertEqual(report.parse_native("x", "0 passed, 0 failed\n")[0], [])

    def test_unittest(self) -> None:
        source = (
            "import unittest\n"
            "class T(unittest.TestCase):\n"
            "    def test_a(self):\n        'A sentence, which unittest prints instead of the name.'\n"
            "    def test_b(self): self.assertEqual(1, 2)\n"
            "    def test_c(self): raise OSError('gone')\n"
            "    def test_d(self): self.skipTest('no tool')\n"
            "    def test_e(self):\n"
            "        for i in range(3):\n"
            "            with self.subTest(i=i): self.assertNotEqual(i, 1)\n"
            "class U(unittest.TestCase):\n"
            "    @classmethod\n    def setUpClass(cls): raise OSError('no setup')\n"
            "    def test_f(self): pass\n"
        )
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "test_sample.py").write_text(source)
            code = subprocess.run(
                [sys.executable, report.__file__, "--unittest", "test_sample", "out.json"], cwd=d, capture_output=True
            ).returncode
            got = json.loads((Path(d) / "out.json").read_text())
        self.assertEqual(code, 1)
        self.assertEqual({c["name"]: c["result"] for c in got if c["name"].startswith("test_")},
                         {"test_a": "pass", "test_b": "fail", "test_c": "fail", "test_d": "skip", "test_e": "fail"})
        self.assertEqual([c["result"] for c in got].count("fail"), 4, "the class that could not start counts too")

    def test_xcodebuild(self) -> None:
        text = (
            "Test Case '-[VCPortTests.PimTests testOne]' started.\n"
            "Test Case '-[VCPortTests.PimTests testOne]' passed (0.010 seconds).\n"
            "/x/PimTests.swift:9: error: -[VCPortTests.PimTests testTwo] : XCTAssertTrue failed\n"
            "Test Case '-[VCPortTests.PimTests testTwo]' failed (1.5 seconds).\n"
            "Test case 'PimTests.testThree()' passed on 'iPhone' (0.1 seconds)\n"
        )
        got = report.parse_xcodebuild(text)
        self.assertEqual([(c.name, c.result) for c in got],
                         [("testOne", "pass"), ("testTwo", "fail"), ("testThree", "pass")])
        self.assertIn("XCTAssertTrue", got[1].detail)

    def test_junit(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "TEST-a.xml"
            p.write_text(
                '<testsuite><testcase classname="C" name="a" time="1.5"/>'
                '<testcase classname="C" name="b"><failure>boom\nat x</failure></testcase>'
                '<testcase classname="C" name="c"><skipped/></testcase></testsuite>'
            )
            got = report.parse_junit(p)
        self.assertEqual([c.result for c in got], ["pass", "fail", "skip"])
        self.assertEqual(got[1].detail, "boom")


class RunTests(unittest.TestCase):
    def test_a_slow_or_crashing_command_is_seen(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            run = report.Runner(Path(d) / "out")
            code, _, took = run.run("slow", ["sh", "-c", "echo hi; sleep 30"], Path(d), 0.5)
            self.assertIsNone(code)
            self.assertLess(took, 10)
            code, _, _ = run.run("crash", ["sh", "-c", "kill -SEGV $$"], Path(d), 10)
            self.assertLess(code, 0)

    def test_private_names_stay_out_of_the_logs(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            run = report.Runner(Path(d) / "out")
            run.hide.append(("SERIAL123", "<serial>"))
            run.run("log", ["sh", "-c", f"echo SERIAL123 {Path.home()}/x"], Path(d), 10)
            self.assertEqual((Path(d) / "out/logs/log.log").read_text(), "<serial> ~/x\n")


class OutputTests(unittest.TestCase):
    def test_files_say_what_happened(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            bad = report.judge(suite("pass", "fail"), 1)
            bad.data.append(("x.ms", 3.0, "ms"))
            self.assertFalse(report.write(Path(d), [bad], {"Version tested": "abc"}, ["s: t: gone"]))
            text = (Path(d) / "summary.md").read_text()
            self.assertIn("results: FAIL", text)
            self.assertIn("abc", text)
            self.assertIn("s: t: gone", text)
            with open(Path(d) / "checks.csv", encoding="utf-8", newline="") as f:
                rows = list(csv.reader(f))
            self.assertEqual(len(rows), 3)
            self.assertFalse(json.loads((Path(d) / "results.json").read_text())["ok"])

    def test_compare_finds_checks_that_went_missing(self) -> None:
        old = {"suites": [
            {"name": "s", "checks": [{"test": "t", "name": "c0", "result": "pass"}, {"test": "t", "name": "gone", "result": "pass"}]},
            {"name": "not run now", "checks": [{"test": "t", "name": "x", "result": "pass"}]},
        ]}
        self.assertEqual(report.compare(old, [suite("pass")]), ["s: t: gone"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
