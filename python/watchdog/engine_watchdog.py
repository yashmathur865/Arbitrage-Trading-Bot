"""
engine_watchdog.py — process manager and dead-man's switch.

Launches the C++ arbitrage engine, monitors its heartbeat, fires emergency
cancel-all on any crash or stale heartbeat, and restarts automatically.

Usage:
    python python/watchdog/engine_watchdog.py [--config PATH] [--credentials PATH]

The watchdog exits cleanly on SIGINT / SIGTERM after firing cancel-all.
"""
from __future__ import annotations

import argparse
import json
import os
import pathlib
import signal
import struct
import subprocess
import sys
import threading
import time
from datetime import datetime
from typing import Optional

# Add project root to path so sibling packages work when run directly.
_ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(_ROOT))

from python.watchdog.binance_rest_cancel import BinanceRestCancelClient
from python.alerts.alert_manager         import AlertManager

# ---------------------------------------------------------------------------
# Constants
# ---------------------------------------------------------------------------

HEARTBEAT_PATH    = "/tmp/arbitrage_heartbeat.bin"
ABORTED_PATH      = "/tmp/arbitrage_aborted_alert.bin"
TELEMETRY_PATH    = "/tmp/arbitrage_telemetry.json"

HEARTBEAT_STRUCT  = struct.Struct("<Q")   # uint64_t little-endian ms timestamp
ABORTED_STRUCT    = struct.Struct("<QQqq") # ts_ms, seq, eth_lots, btc_lots

STALE_THRESHOLD_MS   = 2_000   # heartbeat freshness limit
RESTART_DELAY_S      = 5       # pause before restarting engine
MAX_RESTARTS_PER_HOUR = 5

# ---------------------------------------------------------------------------
# Exchange-rules exit codes (must match engine/exchange/inc/ExchangeRulesGuard.hpp)
# ---------------------------------------------------------------------------
EXIT_RULES_CHANGED     = 75   # rules changed: engine drained + stopped; restart NOW to refetch
EXIT_RULES_UNAVAILABLE = 76   # rules could not be verified: retry later, with backoff
EXIT_RULES_UNSUPPORTED = 78   # rules cannot be represented/traded: do NOT restart blindly

RULES_EVENT_PATH         = "/tmp/arbitrage_rules_event.json"
RULES_EVENT_MAX_AGE_S    = 120    # an older event file belongs to an earlier run
RULES_RESTART_DELAY_S    = 1      # the engine already drained; nothing to wait for
UNAVAILABLE_BACKOFF_S    = (30, 60, 120, 300)   # retry schedule when rules cannot be verified
HEALTHY_RUN_RESETS_S     = 120    # a run this long forgives earlier unavailable-streaks


# ---------------------------------------------------------------------------
# Pure helpers (unit-tested without launching a process)
# ---------------------------------------------------------------------------

def classify_exit(returncode: int) -> str:
    """Map an engine exit code to the supervisor's action.

    clean              exit 0: operator-requested stop; the watchdog stops too
    rules_changed      75: restart immediately (counts toward the restart budget)
    rules_unavailable  76: back off and retry (does NOT count toward the budget)
    rules_unsupported  78: halt; a human must act
    crash              anything else: cancel-all and restart
    """
    if returncode == 0:
        return "clean"
    if returncode == EXIT_RULES_CHANGED:
        return "rules_changed"
    if returncode == EXIT_RULES_UNAVAILABLE:
        return "rules_unavailable"
    if returncode == EXIT_RULES_UNSUPPORTED:
        return "rules_unsupported"
    return "crash"


def unavailable_backoff_s(streak: int) -> int:
    """Delay before retry number `streak` (1-based) after \"rules unavailable\"."""
    index = max(0, min(streak - 1, len(UNAVAILABLE_BACKOFF_S) - 1))
    return UNAVAILABLE_BACKOFF_S[index]


def read_rules_event(path: str = RULES_EVENT_PATH,
                     expected_exit_code: Optional[int] = None,
                     max_age_s: float = RULES_EVENT_MAX_AGE_S,
                     now: Optional[float] = None) -> Optional[dict]:
    """Return the engine's rules event, or None if absent, unreadable, stale or
    not from the run that just exited (exit code mismatch)."""
    try:
        with open(path, "r", encoding="utf-8") as handle:
            event = json.load(handle)
    except (OSError, ValueError):
        return None
    if not isinstance(event, dict):
        return None

    current = time.time() if now is None else now
    stamp_s = event.get("timestamp_ms", 0) / 1000.0
    if not isinstance(stamp_s, (int, float)) or current - stamp_s > max_age_s:
        return None
    if expected_exit_code is not None and event.get("exit_code") != expected_exit_code:
        return None
    return event

# ---------------------------------------------------------------------------


class EngineWatchdog:
    """Manages the C++ engine process and monitors its health."""

    def __init__(
        self,
        engine_binary:      str,
        credentials_path:   str,
        watchdog_creds_path: Optional[str],
        alert_manager:      AlertManager,
        duration_s:         int = 0,
    ) -> None:
        self._engine_binary       = engine_binary
        self._credentials_path    = credentials_path
        self._watchdog_creds_path = watchdog_creds_path or credentials_path
        self._alerts              = alert_manager
        self._duration_s          = duration_s

        self._process:  Optional[subprocess.Popen] = None
        self._cancel_client: Optional[BinanceRestCancelClient] = None

        self._stop_event   = threading.Event()
        self._restart_times: list[float] = []    # epoch timestamps of restarts

        self._last_heartbeat_ms  = 0
        self._last_aborted_ts    = 0

        # Set by _process_exit_monitor when the engine exits; read by _engine_loop.
        self._next_delay_s: float          = RESTART_DELAY_S
        self._counts_toward_budget: bool   = True
        self._halt: bool                   = False
        self._unavailable_streak: int      = 0
        self._launched_at: float           = 0.0

        signal.signal(signal.SIGINT,  self._handle_stop_signal)
        signal.signal(signal.SIGTERM, self._handle_stop_signal)

    # ------------------------------------------------------------------
    def start(self) -> None:
        """Load credentials, build cancel client, launch engine loop."""
        self._cancel_client = self._build_cancel_client()

        self._alerts.info("Watchdog started — launching engine")
        self._engine_loop()
        self._alerts.info("Watchdog exiting cleanly")

    # ------------------------------------------------------------------
    def _engine_loop(self) -> None:
        """Main loop: launch engine, monitor it, restart on crash."""
        while not self._stop_event.is_set():
            if not self._may_restart():
                self._alerts.critical(
                    f"Engine has restarted {MAX_RESTARTS_PER_HOUR} times in the "
                    f"last hour — giving up to avoid a restart loop."
                )
                break

            self._launch_engine()
            if self._counts_toward_budget:
                self._restart_times.append(time.monotonic())
            self._counts_toward_budget = True
            self._next_delay_s         = RESTART_DELAY_S

            # Start monitors (they run until engine dies or stop_event is set).
            threads = [
                threading.Thread(target=self._heartbeat_monitor, daemon=True),
                threading.Thread(target=self._aborted_alert_monitor, daemon=True),
                threading.Thread(target=self._process_exit_monitor, daemon=True),
            ]
            for t in threads:
                t.start()
            for t in threads:
                t.join()

            if self._stop_event.is_set() or self._halt:
                break

            self._log(f"Engine stopped; restarting in {self._next_delay_s:g}s …")
            self._stop_event.wait(timeout=self._next_delay_s)

    # ------------------------------------------------------------------
    def _launch_engine(self) -> None:
        # Always pass an explicit duration: the engine treats 0 as "run until stopped"
        # and a MISSING argument as its 60-second validation default.
        args = [self._engine_binary, self._credentials_path, str(max(0, self._duration_s))]
        self._launched_at = time.monotonic()

        self._log(f"Launching: {' '.join(args)}")
        self._process = subprocess.Popen(
            args,
            stdout=sys.stdout,
            stderr=sys.stderr,
        )
        self._last_heartbeat_ms = int(time.time() * 1000)

    # ------------------------------------------------------------------
    def _heartbeat_monitor(self) -> None:
        """Poll /tmp/arbitrage_heartbeat.bin every 500 ms."""
        hb_path = pathlib.Path(HEARTBEAT_PATH)

        while not self._stop_event.is_set():
            time.sleep(0.5)
            if self._process is None or self._process.poll() is not None:
                break   # process already dead — exit_monitor handles it

            try:
                raw = hb_path.read_bytes()
                if len(raw) >= HEARTBEAT_STRUCT.size:
                    (ts_ms,) = HEARTBEAT_STRUCT.unpack_from(raw)
                    self._last_heartbeat_ms = ts_ms
            except FileNotFoundError:
                pass   # engine may not have written its first heartbeat yet
            except Exception as exc:
                self._log(f"Heartbeat read error: {exc}")
                continue

            now_ms  = int(time.time() * 1000)
            stale_ms = now_ms - self._last_heartbeat_ms
            if stale_ms > STALE_THRESHOLD_MS and self._last_heartbeat_ms > 0:
                self._alerts.critical(
                    f"Heartbeat stale by {stale_ms} ms — firing cancel-all"
                )
                self._emergency_cancel_all()
                self._kill_engine()
                break

    # ------------------------------------------------------------------
    def _aborted_alert_monitor(self) -> None:
        """Poll /tmp/arbitrage_aborted_alert.bin every 1 s."""
        alert_path = pathlib.Path(ABORTED_PATH)

        while not self._stop_event.is_set():
            time.sleep(1.0)
            if self._process is None or self._process.poll() is not None:
                break

            try:
                raw = alert_path.read_bytes()
                if len(raw) < ABORTED_STRUCT.size:
                    continue
                ts_ms, seq, eth_lots, btc_lots = ABORTED_STRUCT.unpack_from(raw)
                if ts_ms != self._last_aborted_ts and ts_ms > 0:
                    self._last_aborted_ts = ts_ms
                    msg = (
                        f"ABORTED POSITION detected — "
                        f"ETH={eth_lots} lots, BTC={btc_lots} lots "
                        f"(attempt #{seq})"
                    )
                    self._alerts.high(msg)
                    self._emergency_cancel_all()
            except FileNotFoundError:
                pass
            except Exception as exc:
                self._log(f"Aborted-alert read error: {exc}")

    # ------------------------------------------------------------------
    def _process_exit_monitor(self) -> None:
        """Wait for the engine process to exit."""
        if self._process is None:
            return

        returncode = self._process.wait()
        if self._stop_event.is_set():
            return  # clean shutdown — no alert needed

        self._handle_engine_exit(returncode)

    # ------------------------------------------------------------------
    def _handle_engine_exit(self, returncode: int) -> None:
        """Decide what to do after the engine exits.  Sets the loop's next delay/halt."""
        action = classify_exit(returncode)
        ran_for = time.monotonic() - self._launched_at if self._launched_at else 0.0
        if ran_for >= HEALTHY_RUN_RESETS_S:
            self._unavailable_streak = 0

        if action == "clean":
            self._log("Engine exited cleanly (code 0) — watchdog will exit too")
            self._stop_event.set()
            return

        if action == "rules_changed":
            event = read_rules_event(expected_exit_code=returncode) or {}
            self._alerts.high(
                "Exchange trading rules CHANGED — engine drained in-flight trades and "
                f"stopped (reason: {event.get('reason', 'unknown')}; "
                f"{event.get('detail', 'no detail')}; drained={event.get('drained', '?')}). "
                "Restarting with freshly fetched rules."
            )
            # The engine already cancelled; repeat independently with the watchdog's own key.
            self._emergency_cancel_all()
            self._unavailable_streak = 0
            self._next_delay_s       = RULES_RESTART_DELAY_S
            return

        if action == "rules_unavailable":
            self._unavailable_streak += 1
            delay = unavailable_backoff_s(self._unavailable_streak)
            event = read_rules_event(expected_exit_code=returncode) or {}
            # Alert once per streak, not on every retry.
            if self._unavailable_streak == 1:
                self._alerts.high(
                    "Engine could not verify the exchange's trading rules "
                    f"({event.get('detail', 'no detail')}) — not trading; "
                    f"retrying with backoff starting at {delay}s."
                )
            self._log(f"Rules unavailable (streak {self._unavailable_streak}); retry in {delay}s")
            self._counts_toward_budget = False   # an outage must not exhaust the crash budget
            self._next_delay_s         = delay
            return

        if action == "rules_unsupported":
            event = read_rules_event(expected_exit_code=returncode) or {}
            self._alerts.critical(
                "Exchange trading rules cannot be represented or traded by this engine "
                f"({event.get('detail', 'no detail')}). NOT restarting: a person must "
                "review the exchange change and update the engine."
            )
            self._halt = True
            # Exit the watchdog with success: systemd's Restart=on-failure must not
            # relaunch a process that cannot run until a human intervenes.
            self._stop_event.set()
            return

        self._alerts.critical(
            f"Engine crashed with exit code {returncode} — "
            f"firing cancel-all and restarting"
        )
        self._emergency_cancel_all()

    # ------------------------------------------------------------------
    def _emergency_cancel_all(self) -> None:
        if self._cancel_client is None:
            self._log("No cancel client configured — skipping cancel-all")
            return
        try:
            results = self._cancel_client.cancel_all_open_orders()
            self._log(f"Cancel-all results: {results}")
        except Exception as exc:
            self._alerts.critical(f"Cancel-all FAILED: {exc}")

    # ------------------------------------------------------------------
    def _kill_engine(self) -> None:
        if self._process and self._process.poll() is None:
            self._process.terminate()
            try:
                self._process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self._process.kill()
                self._process.wait()

    # ------------------------------------------------------------------
    def _handle_stop_signal(self, signum: int, _frame) -> None:
        self._log(f"Received signal {signum} — shutting down")
        self._stop_event.set()
        self._emergency_cancel_all()
        self._kill_engine()

    # ------------------------------------------------------------------
    def _may_restart(self) -> bool:
        """True if we have not exceeded MAX_RESTARTS_PER_HOUR."""
        now = time.monotonic()
        self._restart_times = [t for t in self._restart_times if now - t < 3600]
        return len(self._restart_times) < MAX_RESTARTS_PER_HOUR

    # ------------------------------------------------------------------
    def _build_cancel_client(self) -> Optional[BinanceRestCancelClient]:
        creds_path = pathlib.Path(self._watchdog_creds_path)
        if not creds_path.exists():
            self._log(f"Watchdog credentials not found at {creds_path}; "
                      f"cancel-all will be skipped")
            return None
        with open(creds_path) as fh:
            creds = json.load(fh)
        return BinanceRestCancelClient(
            api_key    = creds["apiKey"],
            api_secret = creds["apiSecret"],
            use_testnet= creds.get("useTestnet", True),
        )

    # ------------------------------------------------------------------
    @staticmethod
    def _log(message: str) -> None:
        ts = datetime.now().strftime("%H:%M:%S.%f")[:-3]
        print(f"[watchdog {ts}] {message}", flush=True)


# ---------------------------------------------------------------------------
# Entry point
# ---------------------------------------------------------------------------

def main() -> None:
    parser = argparse.ArgumentParser(
        description="Arbitrage engine watchdog — monitors heartbeat and "
                    "fires cancel-all on crash"
    )
    parser.add_argument(
        "--credentials",
        default="/tmp/binance_testnet_config.json",
        help="Path to engine credentials JSON",
    )
    parser.add_argument(
        "--watchdog-credentials",
        default=None,
        help="Path to watchdog-specific credentials JSON (defaults to --credentials)",
    )
    parser.add_argument(
        "--engine-binary",
        default="./build/live_validation",
        help="Path to the C++ engine binary",
    )
    parser.add_argument(
        "--duration",
        type=int,
        default=0,
        help="Engine session duration in seconds (0 = run indefinitely)",
    )
    parser.add_argument(
        "--telegram-token",
        default=os.environ.get("TELEGRAM_TOKEN", ""),
        help="Telegram bot token for alerts",
    )
    parser.add_argument(
        "--telegram-chat-id",
        default=os.environ.get("TELEGRAM_CHAT_ID", ""),
        help="Telegram chat ID for alerts",
    )
    args = parser.parse_args()

    alert_manager = AlertManager(
        telegram_token  = args.telegram_token or None,
        telegram_chat_id= args.telegram_chat_id or None,
    )

    creds_path = pathlib.Path(args.credentials).expanduser()
    if not creds_path.exists():
        print(f"[watchdog] Credentials not found at {creds_path}")
        print(f"[watchdog] Run `python python/config/config_builder.py` first")
        sys.exit(0)

    watchdog = EngineWatchdog(
        engine_binary       = args.engine_binary,
        credentials_path    = str(creds_path),
        watchdog_creds_path = args.watchdog_credentials,
        alert_manager       = alert_manager,
        duration_s          = args.duration,
    )
    watchdog.start()


if __name__ == "__main__":
    main()
