"""
trade_log_parser.py — parse archived telemetry snapshots into a trade-by-trade log.

Reads a directory of JSON telemetry snapshots (one per second, archived by the
watchdog) and reconstructs trade events by detecting counter increments.

Usage:
    python python/analysis/trade_log_parser.py --telemetry-dir logs/2026-08-03/
    python python/analysis/trade_log_parser.py --live   # read /tmp/ in real-time
"""
from __future__ import annotations

import argparse
import json
import pathlib
import sys
from dataclasses import dataclass, field
from datetime import datetime
from typing import Optional


@dataclass
class TradeEvent:
    timestamp:         datetime
    outcome:           str       # "Complete", "UnwindComplete", "Aborted"
    pnl_usdt:          float
    signal_to_fill_us: float
    slippage_bps:      float


class TradeLogParser:
    """Reconstruct discrete trade events from a sequence of telemetry dicts."""

    def __init__(self) -> None:
        self._prev:  Optional[dict] = None
        self._events: list[TradeEvent] = []

    # ------------------------------------------------------------------
    def ingest(self, snapshot: dict) -> Optional[TradeEvent]:
        """Feed one telemetry snapshot.  Returns a TradeEvent if a trade
        just completed, or None if no new trade was detected."""
        if self._prev is None:
            self._prev = snapshot
            return None

        prev_b = self._prev.get("broker",    {})
        curr_b = snapshot.get("broker",    {})
        curr_e = snapshot.get("execution", {})

        prev_completed = prev_b.get("trades_completed",  0)
        curr_completed = curr_b.get("trades_completed",  0)
        prev_unwound   = prev_b.get("trades_unwound",    0)
        curr_unwound   = curr_b.get("trades_unwound",    0)
        prev_aborted   = prev_b.get("trades_aborted",    0)
        curr_aborted   = curr_b.get("trades_aborted",    0)
        pnl_delta      = (curr_b.get("realized_pnl_usdt", 0)
                         - prev_b.get("realized_pnl_usdt", 0))

        ts_ms  = snapshot.get("timestamp_ms", 0)
        ts     = datetime.fromtimestamp(ts_ms / 1000) if ts_ms else datetime.now()
        avg_us = curr_e.get("signal_to_fill_avg_us", 0.0)
        slip   = curr_e.get("avg_slippage_bps",      0.0)

        event: Optional[TradeEvent] = None

        if curr_completed > prev_completed:
            event = TradeEvent(ts, "Complete",       pnl_delta, avg_us, slip)
        elif curr_unwound > prev_unwound:
            event = TradeEvent(ts, "UnwindComplete", pnl_delta, avg_us, slip)
        elif curr_aborted > prev_aborted:
            event = TradeEvent(ts, "Aborted",        0.0,       avg_us, slip)

        if event:
            self._events.append(event)

        self._prev = snapshot
        return event

    # ------------------------------------------------------------------
    def events(self) -> list[TradeEvent]:
        return list(self._events)

    # ------------------------------------------------------------------
    def to_csv_rows(self) -> list[list]:
        rows = [["timestamp", "outcome", "pnl_usdt", "signal_to_fill_us",
                 "slippage_bps"]]
        for ev in self._events:
            rows.append([
                ev.timestamp.isoformat(),
                ev.outcome,
                f"{ev.pnl_usdt:.4f}",
                f"{ev.signal_to_fill_us:.1f}",
                f"{ev.slippage_bps:.1f}",
            ])
        return rows

    # ------------------------------------------------------------------
    def summary(self) -> dict:
        if not self._events:
            return {"total": 0}
        completed = [e for e in self._events if e.outcome == "Complete"]
        unwound   = [e for e in self._events if e.outcome == "UnwindComplete"]
        aborted   = [e for e in self._events if e.outcome == "Aborted"]
        all_pnl   = [e.pnl_usdt for e in completed + unwound]
        latencies = [e.signal_to_fill_us for e in completed if e.signal_to_fill_us > 0]
        return {
            "total":          len(self._events),
            "completed":      len(completed),
            "unwound":        len(unwound),
            "aborted":        len(aborted),
            "total_pnl_usdt": sum(all_pnl),
            "avg_pnl_usdt":   sum(all_pnl) / len(all_pnl) if all_pnl else 0,
            "avg_latency_us": sum(latencies) / len(latencies) if latencies else 0,
        }


# ---------------------------------------------------------------------------
def parse_from_directory(telemetry_dir: pathlib.Path, output_csv: Optional[str]
                          ) -> None:
    parser = TradeLogParser()
    files  = sorted(telemetry_dir.glob("*.json"))

    print(f"Parsing {len(files)} telemetry snapshots from {telemetry_dir}")
    for fpath in files:
        try:
            snapshot = json.loads(fpath.read_text())
            parser.ingest(snapshot)
        except (json.JSONDecodeError, IOError):
            continue

    summary = parser.summary()
    print(f"\nTrade Summary:")
    for k, v in summary.items():
        print(f"  {k:<25} {v}")

    if output_csv:
        rows = parser.to_csv_rows()
        with open(output_csv, "w") as fh:
            for row in rows:
                fh.write(",".join(str(c) for c in row) + "\n")
        print(f"\nTrade log written to {output_csv}")


def main() -> None:
    parser = argparse.ArgumentParser(description="Parse telemetry archives")
    parser.add_argument("--telemetry-dir", default="logs/",
                        help="Directory containing JSON telemetry snapshots")
    parser.add_argument("--output-csv", default=None,
                        help="Write trade log to this CSV file")
    args = parser.parse_args()

    parse_from_directory(pathlib.Path(args.telemetry_dir), args.output_csv)


if __name__ == "__main__":
    main()
