#!/usr/bin/env python3
"""Run VC Port's tests and save every result as files you can open.

    ports/scripts/test_report.py                      # native + host
    ports/scripts/test_report.py native sanitized host
    ports/scripts/test_report.py unit                 # Kotlin unit tests, no phone
    ports/scripts/test_report.py android              # phone or emulator
    ports/scripts/test_report.py android --class dev.shivampingale.vcport.InPlaceOpenTest
    ports/scripts/test_report.py ios --only VCPortTests/InPlaceOpenTests
    ports/scripts/test_report.py --compare OLD/results.json native

Writes ports/test-results/<time>-<commit>/ (or --out):

    summary.md        what ran, what failed, what was measured
    checks.csv        one row per check: suite, test, check, result, seconds
    measurements.csv  numbers the tests printed, and phone battery readings
    results.json      all of the above, and the input for --compare
    logs/             full output of every suite

A run is only a pass when every suite asked for ran, ended normally and
reported at least one check. A suite that is missing, crashes, times out or
says nothing counts as failed, never as skipped over.

A native test reports a number with a line "data <name> <value> <unit>".
Files stay on this computer. Device serial numbers and the home folder are
removed from them.
"""

from __future__ import annotations

import argparse
import csv
import json
import os
import platform
import re
import signal
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import xml.etree.ElementTree as ET
from concurrent.futures import ThreadPoolExecutor
from dataclasses import asdict, dataclass, field
from pathlib import Path

PORTS = Path(__file__).resolve().parents[1]
SHARED = PORTS / "shared"
PACKAGE = "dev.shivampingale.vcport"

# Stay well inside what the phone considers normal.
START_BELOW_C = 38.0
MIN_BATTERY = 25

NATIVE = (
    "vc_volume_test",
    "vc_lifecycle_test",
    "vc_header_commit_test",
    "vc_header_matrix_test",
    "vc_fs_faults_test",
    "vc_fs_integrity_test",
    "vc_inplace_test",
    "vc_hostile_meta_test",
    "vc_otg_usb_test",
    "vc_close_race_test",
    "vc_crypto_safety_test",
    "vc_security_test",
    "vc_memtag_test",
)


@dataclass
class Check:
    test: str
    name: str
    result: str  # pass, fail, skip
    seconds: float | None = None
    detail: str = ""


@dataclass
class Suite:
    name: str
    ok: bool = False
    seconds: float = 0.0
    problem: str = ""
    checks: list[Check] = field(default_factory=list)
    data: list[tuple[str, float, str]] = field(default_factory=list)

    def count(self, result: str) -> int:
        return sum(c.result == result for c in self.checks)


# ---- reading results ----

_OK = re.compile(r"^\s*(?:\[?ok\]?|PASS(?:ED)?)[\s:]+(.+)$", re.I)
_BAD = re.compile(r"^\s*(?:\[?FAIL(?:ED|URE)?\]?)[\s:]+(.+)$", re.I)
_RUN = re.compile(r"^RUN +(\w+)$")
_TOTAL = re.compile(r"^(\d+) passed, (\d+) failed$")
_DATA = re.compile(r"^\s*data (\S+) (-?\d+(?:\.\d+)?) (\S+)\s*$")
_XCTEST = re.compile(r"^Test [Cc]ase '-?\[?([\w.]+)[ .](\w+)\]?(?:\(\))?' (passed|failed|skipped)(?: on '[^']*')? \(([\d.]+) seconds\)")
_XCFAIL = re.compile(r"error: -\[([\w.]+) (\w+)\] : (.*)$")


def parse_native(test: str, text: str) -> tuple[list[Check], list[tuple[str, float, str]]]:
    checks: list[Check] = []
    data: list[tuple[str, float, str]] = []
    started: list[str] = []
    total: tuple[int, int] | None = None
    for line in text.splitlines():
        if m := _RUN.match(line):
            started.append(m[1])
        elif m := _TOTAL.match(line):
            total = int(m[1]), int(m[2])
        elif m := _DATA.match(line):
            data.append((f"{test}.{m[1]}", float(m[2]), m[3]))
        elif m := _BAD.match(line):
            checks.append(Check(test, m[1].strip(), "fail"))
        elif m := _OK.match(line):
            checks.append(Check(test, m[1].strip(), "pass"))
    if not checks:
        # Tests that name each part and abort at a failure, and tests that
        # print only their failures and a total.
        checks = [Check(test, name, "pass") for name in started]
        if total and total[0]:
            checks.append(Check(test, f"{total[0]} checks, counted by the test", "fail" if total[1] else "pass"))
    return checks, data


def run_unittest(module: str, results: str) -> int:
    """Child process of host(): run one module and save a line per test."""
    checks: list[Check] = []

    class Result(unittest.TextTestResult):
        check: Check | None = None

        def startTest(self, test: unittest.TestCase) -> None:
            super().startTest(test)
            self.began = time.monotonic()
            cls, _, name = test.id().rpartition(".")
            self.check = Check(cls, name, "pass")

        def stopTest(self, test: unittest.TestCase) -> None:
            self.check.seconds = round(time.monotonic() - self.began, 3)
            checks.append(self.check)
            self.check = None
            super().stopTest(test)

        def bad(self, test: unittest.TestCase, why: str) -> None:
            check = self.check
            if check is None:  # setUpClass or setUpModule failed
                check = Check(module, str(test), "fail")
                checks.append(check)
            check.result, check.detail = "fail", why

        def addFailure(self, test, err) -> None:  # noqa: ANN001
            super().addFailure(test, err)
            self.bad(test, str(err[1]).splitlines()[0] if str(err[1]) else err[0].__name__)

        def addError(self, test, err) -> None:  # noqa: ANN001
            super().addError(test, err)
            self.bad(test, f"{err[0].__name__}: {err[1]}".splitlines()[0])

        def addSubTest(self, test, subtest, err) -> None:  # noqa: ANN001
            super().addSubTest(test, subtest, err)
            if err is not None:
                self.bad(test, f"{subtest.id()}: {err[1]}".splitlines()[0])

        def addUnexpectedSuccess(self, test) -> None:  # noqa: ANN001
            super().addUnexpectedSuccess(test)
            self.bad(test, "expected to fail, but passed")

        def addSkip(self, test, reason) -> None:  # noqa: ANN001
            super().addSkip(test, reason)
            if self.check:
                self.check.result, self.check.detail = "skip", reason
            else:  # the whole class was skipped
                checks.append(Check(module, str(test), "skip", detail=reason))

    sys.path.insert(0, os.getcwd())
    tests = unittest.defaultTestLoader.loadTestsFromName(module)
    done = unittest.TextTestRunner(verbosity=2, resultclass=Result).run(tests)
    Path(results).write_text(json.dumps([asdict(c) for c in checks]), encoding="utf-8")
    return 0 if done.wasSuccessful() else 1


def parse_junit(path: Path) -> list[Check]:
    checks = []
    for case in ET.parse(path).getroot().iter("testcase"):
        bad = case.find("failure")
        if bad is None:
            bad = case.find("error")
        result = "fail" if bad is not None else "skip" if case.find("skipped") is not None else "pass"
        first = (bad.get("message") or bad.text or "").strip().splitlines()[:1] if bad is not None else []
        checks.append(
            Check(case.get("classname", ""), case.get("name", ""), result, float(case.get("time") or 0), "".join(first))
        )
    return checks


def parse_xcodebuild(text: str) -> list[Check]:
    why: dict[tuple[str, str], str] = {}
    seen: dict[tuple[str, str], Check] = {}
    for line in text.splitlines():
        if m := _XCFAIL.search(line):
            why.setdefault((m[1], m[2]), m[3])
        elif m := _XCTEST.match(line):
            result = {"passed": "pass", "failed": "fail", "skipped": "skip"}[m[3]]
            seen[(m[1], m[2])] = Check(m[1], m[2], result, float(m[4]))
    for key, check in seen.items():
        check.detail = why.get(key, "")
    return list(seen.values())


def judge(suite: Suite, code: int | None) -> Suite:
    """Decide pass or fail. Anything unclear is a failure."""
    if code is None:
        suite.problem = "stopped: took too long"
    elif code < 0:
        suite.problem = f"crashed: {signal.Signals(-code).name}"
    elif not suite.checks:
        suite.problem = suite.problem or f"reported no checks (exit {code})"
    elif suite.count("fail"):
        suite.problem = f"{suite.count('fail')} failed"
    elif code != 0:
        suite.problem = f"exit {code} although no check failed"
    elif not suite.count("pass"):
        suite.problem = "every check was skipped"
    else:
        suite.problem = ""
    suite.ok = not suite.problem
    return suite


# ---- running ----


class Runner:
    def __init__(self, out: Path) -> None:
        self.out = out
        self.logs = out / "logs"
        self.logs.mkdir(parents=True)
        self.hide: list[tuple[str, str]] = [(str(Path.home()), "~")]

    def clean(self, text: str) -> str:
        for secret, shown in self.hide:
            text = text.replace(secret, shown)
        return text

    def run(self, name: str, cmd: list[str], cwd: Path, limit: float, env: dict[str, str] | None = None) -> tuple[int | None, str, float]:
        """Exit code (None when stopped for taking too long), output, seconds."""
        start = time.monotonic()
        with tempfile.TemporaryFile() as raw:
            proc = subprocess.Popen(
                cmd, cwd=cwd, stdout=raw, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                env={**os.environ, **(env or {})}, start_new_session=True,
            )
            code: int | None
            try:
                code = proc.wait(limit)
            except subprocess.TimeoutExpired:
                os.killpg(proc.pid, signal.SIGKILL)
                proc.wait()
                code = None
            except BaseException:
                os.killpg(proc.pid, signal.SIGKILL)
                raise
            raw.seek(0)
            text = self.clean(raw.read().decode("utf-8", "replace"))
        (self.logs / f"{name}.log").write_text(text, encoding="utf-8")
        return code, text, time.monotonic() - start


def native(run: Runner, args: argparse.Namespace) -> list[Suite]:
    build = Path(args.build or Path(tempfile.gettempdir()) / "vcport-report-build")
    jobs = str(os.cpu_count() or 2)
    code, _, took = run.run(
        "native-build", ["sh", "-ec", 'cmake -S "$0" -B "$1" -DCMAKE_BUILD_TYPE=RelWithDebInfo; '
                         'b="$1"; j="$2"; shift 2; cmake --build "$b" -j "$j" --target "$@"',
                         str(SHARED), str(build), jobs, *NATIVE], PORTS, 1800)
    if code != 0:
        return [Suite("native", problem="build failed, see logs/native-build.log", seconds=took)]

    def one(test: str) -> Suite:
        code, text, took = run.run(test, [str(build / test)], PORTS, 1800)
        suite = Suite(f"native/{test}", seconds=took)
        suite.checks, suite.data = parse_native(test, text)
        if code != 0 and suite.checks and not suite.count("fail"):
            suite.checks[-1].result = "fail"
            suite.checks[-1].detail = "the test ended during or after this"
        return judge(suite, code)

    with ThreadPoolExecutor(max(1, (os.cpu_count() or 2) // 2)) as pool:
        return list(pool.map(one, NATIVE))


def sanitized(run: Runner, args: argparse.Namespace) -> list[Suite]:
    env = {"VC_SAN_BUILD": args.san_build} if args.san_build else {}
    code, text, took = run.run("sanitized", [str(SHARED / "run_native_sanitized.sh")], PORTS, 5400, env)
    suite = Suite("sanitized", seconds=took)
    suite.checks, suite.data = parse_native("sanitized", text)
    return [judge(suite, code)]


def host(run: Runner, args: argparse.Namespace) -> list[Suite]:
    modules = sorted(p.stem for p in (PORTS / "tests").glob("test_*.py"))

    def one(module: str) -> Suite:
        with tempfile.TemporaryDirectory() as tmp:
            saved = Path(tmp) / "checks.json"
            code, _, took = run.run(
                module, [sys.executable, str(Path(__file__).resolve()), "--unittest", module, str(saved)], PORTS / "tests", 1800)
            suite = Suite(f"host/{module}", seconds=took)
            if saved.exists():
                suite.checks = [Check(**c) for c in json.loads(saved.read_text(encoding="utf-8"))]
        return judge(suite, code)

    with ThreadPoolExecutor(max(1, (os.cpu_count() or 2) // 2)) as pool:
        return list(pool.map(one, modules))


def fresh_junit(folder: Path, began: float) -> list[Check]:
    """Checks from the result files this run wrote. An old file is not a result."""
    checks: list[Check] = []
    for xml in sorted(folder.rglob("TEST-*.xml")) if folder.is_dir() else ():
        if xml.stat().st_mtime >= began - 1:
            try:
                checks += parse_junit(xml)
            except ET.ParseError:
                checks.append(Check(xml.name, "readable result file", "fail"))
    return checks


GRADLE = '. "$1/scripts/android-dev.sh"; vcport_resolve_java; vcport_android_sdk; cd "$1/android"; shift; exec ./gradlew "$@" --no-daemon'


def unit(run: Runner, args: argparse.Namespace) -> list[Suite]:
    """Kotlin unit tests. They run on this computer, without a phone."""
    began = time.time()
    code, _, took = run.run(
        "android-unit", ["sh", "-ec", GRADLE, "sh", str(PORTS), ":app:cleanTestFossDebugUnitTest", ":app:testFossDebugUnitTest"], PORTS, 1800)
    suite = Suite("android unit tests", seconds=took)
    suite.checks = fresh_junit(PORTS / "android/app/build/test-results/testFossDebugUnitTest", began)
    return [judge(suite, code)]


def adb_path() -> str:
    home = os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT") or str(Path.home() / "Library/Android/sdk")
    found = Path(home) / "platform-tools/adb"
    return str(found) if found.exists() else "adb"


class Phone:
    """The one attached device. Reads its battery; changes nothing."""

    def __init__(self) -> None:
        self.adb = adb_path()
        try:
            listing = subprocess.run([self.adb, "devices"], capture_output=True, text=True, timeout=30).stdout
        except (OSError, subprocess.TimeoutExpired) as e:
            raise RuntimeError(f"adb did not run: {e}") from e
        rows = [line.split() for line in listing.splitlines()[1:] if line.strip()]
        want = os.environ.get("ANDROID_SERIAL")
        ready = [r[0] for r in rows if len(r) > 1 and r[1] == "device" and (not want or r[0] == want)]
        if len(ready) != 1:
            states = ", ".join(r[1] for r in rows if len(r) > 1) or "none attached"
            raise RuntimeError(f"need exactly one ready device, found: {states}. With several, set ANDROID_SERIAL")
        self.serial = ready[0]
        self.name = f"{self.shell('getprop ro.product.model')}, Android {self.shell('getprop ro.build.version.release')}"

    def shell(self, command: str) -> str:
        r = subprocess.run([self.adb, "-s", self.serial, "shell", command], capture_output=True, text=True, timeout=30)
        return r.stdout.strip()

    def battery(self) -> tuple[float, int]:
        text = self.shell("dumpsys battery")
        temp = re.search(r"^\s*temperature: (\d+)", text, re.M)
        level = re.search(r"^\s*level: (\d+)", text, re.M)
        if not temp or not level:
            raise RuntimeError("could not read the battery")
        return int(temp[1]) / 10, int(level[1])


def wait_until_cool(phone: Phone, limit: float = 1800) -> None:
    end = time.monotonic() + limit
    while True:
        temp, level = phone.battery()
        if level < MIN_BATTERY:
            raise RuntimeError(f"battery is at {level}%, charge it to {MIN_BATTERY}% first")
        if temp < START_BELOW_C:
            return
        if time.monotonic() > end:
            raise RuntimeError(f"phone is still at {temp} C, let it cool first")
        print(f"phone is at {temp} C, waiting until it is below {START_BELOW_C} C", flush=True)
        time.sleep(30)


def android(run: Runner, args: argparse.Namespace) -> list[Suite]:
    classes = args.classes or [f"{PACKAGE}.UiWalkSuite"]
    try:
        phone = Phone()
    except RuntimeError as e:
        return [Suite("android", problem=str(e))]
    run.hide.append((phone.serial, "<serial>"))
    out = []
    results = PORTS / "android/app/build/outputs/androidTest-results"
    for name in classes:
        suite = Suite(f"android/{name.rsplit('.', 1)[-1]} on {phone.name}")
        out.append(suite)
        try:
            wait_until_cool(phone)
        except RuntimeError as e:
            suite.problem = str(e)
            continue
        began = time.time()
        phone_began = phone.shell("date +%s") + ".000"
        temps: list[float] = [phone.battery()[0]]
        before = phone.battery()[1]
        done = threading.Event()

        def watch() -> None:
            while not done.wait(20):
                try:
                    temps.append(phone.battery()[0])
                except (RuntimeError, subprocess.SubprocessError, OSError):
                    pass  # a missed reading; the test itself reports a lost phone

        watcher = threading.Thread(target=watch, daemon=True)
        watcher.start()
        label = "android-" + name.rsplit(".", 1)[-1]
        code, _, suite.seconds = run.run(
            label,
            ["sh", "-ec", GRADLE, "sh", str(PORTS), ":app:connectedFossDebugAndroidTest",
             f"-Pandroid.testInstrumentationRunnerArguments.class={name}"],
            PORTS, args.limit, {"ANDROID_SERIAL": phone.serial})
        done.set()
        watcher.join()
        suite.checks = fresh_junit(results, began)
        for line in subprocess.run(
            [phone.adb, "-s", phone.serial, "logcat", "-d", "-T", phone_began, "-v", "raw", "-s", "VcPortData:I"],
            capture_output=True, text=True, timeout=60, check=False,
        ).stdout.splitlines():
            if m := _DATA.match(line):
                suite.data.append((f"{label}.{m[1]}", float(m[2]), m[3]))
        try:
            temp, level = phone.battery()
            temps.append(temp)
            suite.data += [(f"{label}.battery_used", before - level, "%"),
                           (f"{label}.hottest", max(temps), "C"),
                           (f"{label}.start_temperature", temps[0], "C")]
        except (RuntimeError, subprocess.SubprocessError, OSError) as e:
            suite.checks.append(Check(label, "phone still answers after the run", "fail", detail=str(e)))
        judge(suite, code)
    return out


def ios(run: Runner, args: argparse.Namespace) -> list[Suite]:
    env = {"VC_PORT_WALK": "ios", "VC_PORT_CI": "1"}
    if args.only:
        env["VC_PORT_IOS_ONLY"] = " ".join(f"-only-testing:{t}" for t in args.only)
    code, text, took = run.run("ios", [str(PORTS / "scripts/run-ui-walk.sh")], PORTS, args.limit, env)
    suite = Suite("ios simulator", seconds=took, checks=parse_xcodebuild(text))
    for line in text.splitlines():
        if m := _DATA.match(line):
            suite.data.append((f"ios.{m[1]}", float(m[2]), m[3]))
    return [judge(suite, code)]


KINDS = {"native": native, "sanitized": sanitized, "host": host, "unit": unit, "android": android, "ios": ios}


# ---- writing ----


def commit() -> str:
    def git(*a: str) -> str:
        return subprocess.run(["git", *a], cwd=PORTS, capture_output=True, text=True).stdout.strip()

    return (git("rev-parse", "--short=10", "HEAD") or "unknown") + ("-changed" if git("status", "--porcelain") else "")


def compare(old: dict, suites: list[Suite]) -> list[str]:
    """Checks that passed in the old run and did not pass in this one."""
    ran = {s.name for s in suites}
    now = {(s.name, c.test, c.name) for s in suites for c in s.checks if c.result == "pass"}
    lost = []
    for s in old.get("suites", []):
        if s["name"] not in ran:
            continue
        for c in s["checks"]:
            if c["result"] == "pass" and (s["name"], c["test"], c["name"]) not in now:
                row = f"{s['name']}: {c['test']}: {c['name']}"
                if row not in lost:
                    lost.append(row)
    return lost


def write(out: Path, suites: list[Suite], info: dict[str, str], lost: list[str]) -> bool:
    ok = bool(suites) and all(s.ok for s in suites)
    with open(out / "checks.csv", "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["suite", "test", "check", "result", "seconds", "detail"])
        for s in suites:
            for c in s.checks:
                w.writerow([s.name, c.test, c.name, c.result, "" if c.seconds is None else c.seconds, c.detail])
    with open(out / "measurements.csv", "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["measurement", "value", "unit"])
        for s in suites:
            w.writerows(s.data)
    (out / "results.json").write_text(
        json.dumps({"ok": ok, "info": info, "no_longer_passing": lost, "suites": [asdict(s) for s in suites]}, indent=1),
        encoding="utf-8")

    def cell(text: str) -> str:
        return text.replace("|", "\\|").replace("\n", " ")

    total = sum(len(s.checks) for s in suites)
    lines = [f"# VC Port test results: {'PASS' if ok else 'FAIL'}", ""]
    lines += [f"- {k}: {v}" for k, v in info.items()]
    lines += [f"- Checks: {total}, failed {sum(s.count('fail') for s in suites)}, skipped {sum(s.count('skip') for s in suites)}", "",
              "| Suite | Result | Passed | Failed | Skipped | Seconds |", "| --- | --- | ---: | ---: | ---: | ---: |"]
    for s in suites:
        lines.append(f"| {cell(s.name)} | {'pass' if s.ok else 'FAIL: ' + cell(s.problem)} | {s.count('pass')} | "
                     f"{s.count('fail')} | {s.count('skip')} | {s.seconds:.0f} |")
    bad = [(s, c) for s in suites for c in s.checks if c.result != "pass"]
    if bad:
        lines += ["", "## Failed and skipped", ""]
        lines += [f"- {c.result.upper()} {s.name}: {c.test}: {c.name} {c.detail}".rstrip() for s, c in bad]
    if lost:
        lines += ["", "## Passed in the earlier run, not in this one", ""] + [f"- {row}" for row in lost]
    data = [d for s in suites for d in s.data]
    if data:
        lines += ["", "## Measurements", "", "| What | Value | Unit |", "| --- | ---: | --- |"]
        lines += [f"| {name} | {value:g} | {unit} |" for name, value, unit in data]
    (out / "summary.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    return ok


def main(argv: list[str]) -> int:
    if argv[:1] == ["--unittest"] and len(argv) == 3:
        return run_unittest(argv[1], argv[2])
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("kinds", nargs="*", metavar="kind", help="native, sanitized, host, unit, android, ios")
    p.add_argument("--out", help="folder for the results, must not exist")
    p.add_argument("--build", help="native build folder to reuse")
    p.add_argument("--san-build", help="sanitized build folder to reuse")
    p.add_argument("--class", dest="classes", action="append", help="Android test class, once per class")
    p.add_argument("--only", action="append", help="iOS test, as VCPortTests/Name")
    p.add_argument("--limit", type=float, default=5400, help="seconds before a phone run is stopped")
    p.add_argument("--compare", help="results.json of an earlier run")
    args = p.parse_args(argv)
    kinds = args.kinds or ["native", "host"]
    if unknown := [k for k in kinds if k not in KINDS]:
        p.error(f"unknown kind: {', '.join(unknown)}")
    old = json.loads(Path(args.compare).read_text(encoding="utf-8")) if args.compare else {}

    version = commit()
    out = Path(args.out) if args.out else PORTS / "test-results" / f"{time.strftime('%Y%m%d-%H%M%S')}-{version}"
    run = Runner(out)
    info = {"Version tested": version, "Started": time.strftime("%Y-%m-%d %H:%M:%S %z"),
            "Computer": f"{platform.system()} {platform.machine()}", "Asked for": ", ".join(kinds)}
    suites: list[Suite] = []
    # One kind after another, so a phone run never competes with a build.
    for kind in kinds:
        print(f"== {kind}", flush=True)
        for s in KINDS[kind](run, args):
            suites.append(s)
            print(f"{'pass' if s.ok else 'FAIL'}  {s.name}: {s.count('pass')} passed, {s.count('fail')} failed, "
                  f"{s.count('skip')} skipped, {s.seconds:.0f}s {s.problem}".rstrip(), flush=True)
        write(out, suites, info, compare(old, suites))  # kept if a later kind is interrupted
    ok = write(out, suites, info, compare(old, suites))
    print(f"{'PASS' if ok else 'FAIL'}  results in {out}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
