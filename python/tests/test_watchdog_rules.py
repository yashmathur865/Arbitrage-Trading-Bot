"""Tests for the watchdog's handling of the engine's exchange-rules exit codes.

Run from the repository root:
    python -m unittest python.tests.test_watchdog_rules -v
"""
from __future__ import annotations

import json
import os
import pathlib
import stat
import sys
import tempfile
import textwrap
import time
import unittest
from unittest import mock

_ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(_ROOT))

from python.watchdog import engine_watchdog as wd


class FakeAlerts:
    """Records alerts by severity instead of sending them."""

    def __init__(self) -> None:
        self.messages: list[tuple[str, str]] = []

    def critical(self, message: str) -> None:
        self.messages.append(("critical", message))

    def high(self, message: str) -> None:
        self.messages.append(("high", message))

    def info(self, message: str) -> None:
        self.messages.append(("info", message))

    def severities(self) -> list[str]:
        return [severity for severity, _ in self.messages]


def make_watchdog(binary: str = "/bin/true", duration: int = 0) -> tuple[wd.EngineWatchdog, FakeAlerts]:
    alerts = FakeAlerts()
    with mock.patch.object(wd.signal, "signal"):
        dog = wd.EngineWatchdog(
            engine_binary=binary,
            credentials_path="/nonexistent/creds.json",
            watchdog_creds_path=None,
            alert_manager=alerts,
            duration_s=duration,
        )
    return dog, alerts


def write_event(path: str, exit_code: int, *, age_s: float = 0.0, detail: str = "d", reason: str = "r") -> None:
    event = {
        "timestamp_ms": int((time.time() - age_s) * 1000),
        "reason": reason,
        "detail": detail,
        "exit_code": exit_code,
        "drained": True,
    }
    with open(path, "w", encoding="utf-8") as handle:
        json.dump(event, handle)


class ClassifyExitTests(unittest.TestCase):
    def test_every_documented_code(self) -> None:
        self.assertEqual(wd.classify_exit(0), "clean")
        self.assertEqual(wd.classify_exit(75), "rules_changed")
        self.assertEqual(wd.classify_exit(76), "rules_unavailable")
        self.assertEqual(wd.classify_exit(78), "rules_unsupported")

    def test_everything_else_is_a_crash(self) -> None:
        for code in (1, 2, 3, 77, 79, 134, 139, 255, -9, -11):
            self.assertEqual(wd.classify_exit(code), "crash", code)

    def test_constants_match_the_engine(self) -> None:
        # engine/exchange/inc/ExchangeRulesGuard.hpp
        self.assertEqual((wd.EXIT_RULES_CHANGED, wd.EXIT_RULES_UNAVAILABLE, wd.EXIT_RULES_UNSUPPORTED),
                         (75, 76, 78))

    def test_the_cpp_header_and_python_agree(self) -> None:
        header = (_ROOT / "engine" / "exchange" / "inc" / "ExchangeRulesGuard.hpp").read_text(encoding="utf-8")
        for name, value in (("kExitRulesChanged", wd.EXIT_RULES_CHANGED),
                            ("kExitRulesUnavailable", wd.EXIT_RULES_UNAVAILABLE),
                            ("kExitRulesUnsupported", wd.EXIT_RULES_UNSUPPORTED)):
            self.assertRegex(header, rf"{name}\s*=\s*{value};")


class BackoffTests(unittest.TestCase):
    def test_schedule_grows_then_caps(self) -> None:
        self.assertEqual([wd.unavailable_backoff_s(n) for n in range(1, 8)],
                         [30, 60, 120, 300, 300, 300, 300])

    def test_nonsense_streaks_are_safe(self) -> None:
        self.assertEqual(wd.unavailable_backoff_s(0), 30)
        self.assertEqual(wd.unavailable_backoff_s(-5), 30)


class ReadRulesEventTests(unittest.TestCase):
    def setUp(self) -> None:
        self.dir = tempfile.TemporaryDirectory()
        self.path = os.path.join(self.dir.name, "event.json")

    def tearDown(self) -> None:
        self.dir.cleanup()

    def test_fresh_matching_event_is_returned(self) -> None:
        write_event(self.path, 75, detail="fingerprint a -> b")
        event = wd.read_rules_event(self.path, expected_exit_code=75)
        self.assertIsNotNone(event)
        self.assertEqual(event["detail"], "fingerprint a -> b")

    def test_stale_event_belongs_to_an_earlier_run(self) -> None:
        write_event(self.path, 75, age_s=wd.RULES_EVENT_MAX_AGE_S + 30)
        self.assertIsNone(wd.read_rules_event(self.path, expected_exit_code=75))

    def test_event_from_a_different_exit_code_is_ignored(self) -> None:
        write_event(self.path, 76)
        self.assertIsNone(wd.read_rules_event(self.path, expected_exit_code=75))

    def test_missing_corrupt_and_non_object_files(self) -> None:
        self.assertIsNone(wd.read_rules_event(self.path))
        pathlib.Path(self.path).write_text("{not json", encoding="utf-8")
        self.assertIsNone(wd.read_rules_event(self.path))
        pathlib.Path(self.path).write_text("[1, 2]", encoding="utf-8")
        self.assertIsNone(wd.read_rules_event(self.path))

    def test_injected_clock(self) -> None:
        write_event(self.path, 75)
        stamp = json.loads(pathlib.Path(self.path).read_text())["timestamp_ms"] / 1000.0
        self.assertIsNotNone(wd.read_rules_event(self.path, now=stamp + 10))
        self.assertIsNone(wd.read_rules_event(self.path, now=stamp + 10_000))


class HandleEngineExitTests(unittest.TestCase):
    def setUp(self) -> None:
        self.dir = tempfile.TemporaryDirectory()
        self.event_path = os.path.join(self.dir.name, "event.json")
        patcher = mock.patch.object(wd, "RULES_EVENT_PATH", self.event_path)
        patcher.start()
        self.addCleanup(patcher.stop)
        # read_rules_event's default argument was bound at definition time.
        original = wd.read_rules_event
        read = mock.patch.object(
            wd, "read_rules_event",
            side_effect=lambda path=self.event_path, **kw: original(path, **kw))
        read.start()
        self.addCleanup(read.stop)
        self.addCleanup(self.dir.cleanup)

        self.dog, self.alerts = make_watchdog()
        self.cancelled = 0
        self.dog._emergency_cancel_all = self._count_cancel  # type: ignore[method-assign]

    def _count_cancel(self) -> None:
        self.cancelled += 1

    def test_rules_changed_restarts_immediately_and_alerts(self) -> None:
        write_event(self.event_path, 75, detail="step changed", reason="exchange rules changed")
        self.dog._handle_engine_exit(75)

        self.assertEqual(self.alerts.severities(), ["high"])
        self.assertIn("step changed", self.alerts.messages[0][1])
        self.assertIn("freshly fetched", self.alerts.messages[0][1])
        self.assertEqual(self.dog._next_delay_s, wd.RULES_RESTART_DELAY_S)
        self.assertLess(self.dog._next_delay_s, wd.RESTART_DELAY_S)
        self.assertTrue(self.dog._counts_toward_budget)
        self.assertFalse(self.dog._halt)
        self.assertFalse(self.dog._stop_event.is_set())
        self.assertEqual(self.cancelled, 1, "cancel-all is repeated independently by the watchdog")

    def test_rules_changed_without_an_event_file_still_restarts(self) -> None:
        self.dog._handle_engine_exit(75)
        self.assertEqual(self.alerts.severities(), ["high"])
        self.assertIn("unknown", self.alerts.messages[0][1])
        self.assertFalse(self.dog._stop_event.is_set())

    def test_rules_unavailable_backs_off_without_using_the_crash_budget(self) -> None:
        delays = []
        for _ in range(6):
            self.dog._handle_engine_exit(76)
            delays.append(self.dog._next_delay_s)
            self.assertFalse(self.dog._counts_toward_budget)
        self.assertEqual(delays, [30, 60, 120, 300, 300, 300])
        self.assertEqual(self.alerts.severities(), ["high"], "one alert per streak, not per retry")
        self.assertEqual(self.cancelled, 0, "nothing was trading, so nothing to cancel")
        self.assertFalse(self.dog._halt)

    def test_a_healthy_run_forgives_an_earlier_unavailable_streak(self) -> None:
        self.dog._handle_engine_exit(76)
        self.dog._handle_engine_exit(76)
        self.assertEqual(self.dog._unavailable_streak, 2)

        self.dog._launched_at = time.monotonic() - (wd.HEALTHY_RUN_RESETS_S + 5)
        self.dog._handle_engine_exit(76)
        self.assertEqual(self.dog._unavailable_streak, 1, "streak restarted after a long healthy run")
        self.assertEqual(self.dog._next_delay_s, 30)

    def test_rules_unsupported_halts_and_never_restarts(self) -> None:
        write_event(self.event_path, 78, detail="exchange precision exceeds 8 decimals")
        self.dog._handle_engine_exit(78)

        self.assertEqual(self.alerts.severities(), ["critical"])
        self.assertIn("NOT restarting", self.alerts.messages[0][1])
        self.assertIn("exceeds 8 decimals", self.alerts.messages[0][1])
        self.assertTrue(self.dog._halt)
        self.assertTrue(self.dog._stop_event.is_set())

    def test_clean_exit_stops_the_watchdog(self) -> None:
        self.dog._handle_engine_exit(0)
        self.assertTrue(self.dog._stop_event.is_set())
        self.assertEqual(self.alerts.messages, [])

    def test_an_ordinary_crash_cancels_all_and_restarts_after_the_standard_delay(self) -> None:
        self.dog._handle_engine_exit(139)
        self.assertEqual(self.alerts.severities(), ["critical"])
        self.assertEqual(self.cancelled, 1)
        self.assertEqual(self.dog._next_delay_s, wd.RESTART_DELAY_S)
        self.assertTrue(self.dog._counts_toward_budget)
        self.assertFalse(self.dog._stop_event.is_set())


class LaunchArgumentTests(unittest.TestCase):
    def _launch(self, duration: int) -> list[str]:
        dog, _ = make_watchdog(binary="/opt/engine", duration=duration)
        with mock.patch.object(wd.subprocess, "Popen") as popen:
            dog._launch_engine()
        return popen.call_args.args[0]

    def test_run_indefinitely_passes_an_explicit_zero(self) -> None:
        # Omitting the argument would make the engine fall back to its 60-second default.
        self.assertEqual(self._launch(0), ["/opt/engine", "/nonexistent/creds.json", "0"])

    def test_a_bounded_session_passes_its_duration(self) -> None:
        self.assertEqual(self._launch(45)[-1], "45")

    def test_a_negative_duration_is_treated_as_indefinite(self) -> None:
        self.assertEqual(self._launch(-3)[-1], "0")


@unittest.skipIf(os.name == "nt", "launches a real child process via a shebang script")
class SupervisedLoopTests(unittest.TestCase):
    """Runs the real _engine_loop against a fake engine process."""

    def setUp(self) -> None:
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.counter = os.path.join(self.dir.name, "launches")
        self.event_path = os.path.join(self.dir.name, "event.json")

        for name, value in (("RULES_EVENT_PATH", self.event_path),
                            ("RULES_RESTART_DELAY_S", 0.05),
                            ("UNAVAILABLE_BACKOFF_S", (0.05, 0.05)),
                            ("RESTART_DELAY_S", 0.05)):
            patcher = mock.patch.object(wd, name, value)
            patcher.start()
            self.addCleanup(patcher.stop)

        original = wd.read_rules_event
        read = mock.patch.object(
            wd, "read_rules_event",
            side_effect=lambda path=self.event_path, **kw: original(path, **kw))
        read.start()
        self.addCleanup(read.stop)

    def _engine(self, exit_codes: list[int]) -> str:
        """A fake engine: exits with the next code from the list on each launch."""
        script = os.path.join(self.dir.name, "fake_engine")
        body = textwrap.dedent(f"""\
            #!{sys.executable}
            import json, sys, time
            counter = {self.counter!r}
            codes = {exit_codes!r}
            try:
                launches = int(open(counter).read())
            except OSError:
                launches = 0
            open(counter, "w").write(str(launches + 1))
            # Record how it was invoked so the test can check the duration argument.
            open(counter + ".args", "a").write(" ".join(sys.argv[1:]) + "\\n")
            code = codes[min(launches, len(codes) - 1)]
            if code in (75, 76, 78):
                json.dump({{"timestamp_ms": int(time.time() * 1000), "reason": "test",
                            "detail": "simulated", "exit_code": code, "drained": True}},
                          open({self.event_path!r}, "w"))
            sys.exit(code)
        """)
        with open(script, "w", encoding="utf-8") as handle:
            handle.write(body)
        os.chmod(script, os.stat(script).st_mode | stat.S_IXUSR)
        return script

    def _run(self, exit_codes: list[int]) -> tuple[wd.EngineWatchdog, FakeAlerts, int]:
        dog, alerts = make_watchdog(binary=self._engine(exit_codes), duration=0)
        dog._emergency_cancel_all = lambda: None  # type: ignore[method-assign]
        dog._engine_loop()
        launches = int(pathlib.Path(self.counter).read_text())
        return dog, alerts, launches

    def test_a_rules_change_restarts_the_engine_which_then_runs_on(self) -> None:
        dog, alerts, launches = self._run([75, 0])
        self.assertEqual(launches, 2, "restarted once after the rules change")
        self.assertIn("high", alerts.severities())
        self.assertTrue(dog._stop_event.is_set(), "second run exited cleanly, so the watchdog stops")

    def test_every_launch_gets_an_explicit_duration(self) -> None:
        self._run([75, 0])
        invocations = pathlib.Path(self.counter + ".args").read_text().splitlines()
        self.assertEqual(len(invocations), 2)
        for line in invocations:
            self.assertTrue(line.endswith(" 0"), f"duration argument missing: {line!r}")

    def test_unavailable_rules_retry_without_consuming_the_restart_budget(self) -> None:
        dog, alerts, launches = self._run([76, 76, 75, 0])
        self.assertEqual(launches, 4)
        # Launch 1 counted (initial); launch 2 and 3 followed a 76 (not counted); launch 4
        # followed a 75 (counted).
        self.assertEqual(len(dog._restart_times), 2)
        self.assertEqual(alerts.severities().count("high"), 2, "one for the 76 streak, one for the 75")

    def test_unsupported_rules_halt_after_a_single_launch(self) -> None:
        dog, alerts, launches = self._run([78, 0])
        self.assertEqual(launches, 1, "must not relaunch a process that cannot run")
        self.assertEqual(alerts.severities(), ["critical"])
        self.assertTrue(dog._halt)

    def test_repeated_rule_changes_eventually_give_up_instead_of_looping_forever(self) -> None:
        with mock.patch.object(wd, "MAX_RESTARTS_PER_HOUR", 3):
            dog, alerts, launches = self._run([75])      # every run exits 75
        self.assertEqual(launches, 3)
        self.assertIn("giving up", alerts.messages[-1][1])


if __name__ == "__main__":
    unittest.main()
