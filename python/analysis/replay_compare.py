"""
replay_compare.py — compare live execution results against simulation predictions.

Runs the C++ SimulationEngine on a recorded market-data session and compares
the simulator's predicted fills against the actual fills from a trade log CSV.

This validates the honest simulator's accuracy and identifies execution edge cases.

Usage:
    python python/analysis/replay_compare.py \
        --recording /tmp/market_data_2026-08-03_10-00-00.bin \
        --trades    logs/trades_2026-08-03.csv \
        --sim-binary ./build/simulation_validation
"""
from __future__ import annotations

import argparse
import csv
import json
import pathlib
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from typing import Optional


@dataclass
class LiveTrade:
    timestamp: str
    outcome:   str
    pnl_usdt:  float
    latency_us: float


@dataclass
class ComparisonResult:
    live_trade_count:  int
    sim_trade_count:   int
    live_pnl_usdt:     float
    sim_pnl_usdt:      float
    pnl_divergence:    float
    avg_latency_us:    float


def load_live_trades(csv_path: str) -> list[LiveTrade]:
    """Load trades from a CSV file produced by trade_log_parser.py."""
    trades: list[LiveTrade] = []
    with open(csv_path, newline="") as fh:
        reader = csv.DictReader(fh)
        for row in reader:
            try:
                trades.append(LiveTrade(
                    timestamp  = row.get("timestamp", ""),
                    outcome    = row.get("outcome",   ""),
                    pnl_usdt   = float(row.get("pnl_usdt", 0)),
                    latency_us = float(row.get("signal_to_fill_us", 0)),
                ))
            except (ValueError, KeyError):
                continue
    return trades


def run_simulation(
    recording_path: str,
    sim_binary:     str,
) -> Optional[dict]:
    """Run the C++ simulation_validation binary and capture its output.

    Returns a dict with simulation results, or None on failure.
    """
    with tempfile.NamedTemporaryFile(suffix=".json", delete=False) as tf:
        output_path = tf.name

    cmd = [sim_binary, "--recording", recording_path, "--output-json", output_path]
    try:
        result = subprocess.run(
            cmd,
            capture_output=True,
            text=True,
            timeout=120,
        )
        if result.returncode != 0:
            print(f"[replay-compare] simulation failed: {result.stderr[:500]}")
            return None

        sim_output = pathlib.Path(output_path)
        if sim_output.exists():
            return json.loads(sim_output.read_text())

        # If the binary doesn't support JSON output, parse stdout.
        return _parse_simulation_stdout(result.stdout)
    except (subprocess.TimeoutExpired, FileNotFoundError) as exc:
        print(f"[replay-compare] could not run simulation: {exc}")
        return None
    finally:
        pathlib.Path(output_path).unlink(missing_ok=True)


def _parse_simulation_stdout(stdout: str) -> dict:
    """Extract key metrics from simulation_validation stdout."""
    metrics: dict = {}
    for line in stdout.splitlines():
        line = line.strip()
        if "Signals detected:" in line:
            try:
                metrics["signals_detected"] = int(line.split(":")[1].strip())
            except (ValueError, IndexError):
                pass
        elif "Cumulative PnL:" in line:
            try:
                # e.g. "Cumulative PnL: $12.50 (5 bp)"
                pnl_str = line.split("$")[1].split()[0]
                metrics["pnl_usdt"] = float(pnl_str)
            except (IndexError, ValueError):
                pass
    return metrics


def compare(
    live_trades:  list[LiveTrade],
    sim_result:   Optional[dict],
) -> ComparisonResult:
    live_pnl    = sum(t.pnl_usdt   for t in live_trades if t.outcome == "Complete")
    live_lat    = [t.latency_us for t in live_trades if t.latency_us > 0]
    sim_pnl     = float(sim_result.get("pnl_usdt", 0)) if sim_result else 0.0
    sim_signals = int(sim_result.get("signals_detected", 0)) if sim_result else 0

    return ComparisonResult(
        live_trade_count = len([t for t in live_trades if t.outcome == "Complete"]),
        sim_trade_count  = sim_signals,
        live_pnl_usdt    = live_pnl,
        sim_pnl_usdt     = sim_pnl,
        pnl_divergence   = live_pnl - sim_pnl,
        avg_latency_us   = sum(live_lat) / len(live_lat) if live_lat else 0.0,
    )


def print_comparison(result: ComparisonResult) -> None:
    print("\n" + "═" * 55)
    print("  LIVE vs SIMULATION COMPARISON")
    print("═" * 55)
    print(f"  Live completed trades:  {result.live_trade_count}")
    print(f"  Sim signals detected:   {result.sim_trade_count}")
    print(f"  Live realized P&L:      ${result.live_pnl_usdt:+.4f}")
    print(f"  Sim predicted P&L:      ${result.sim_pnl_usdt:+.4f}")
    print(f"  P&L divergence:         ${result.pnl_divergence:+.4f}")
    print(f"  Avg actual latency:     {result.avg_latency_us:.1f} µs")

    if abs(result.pnl_divergence) < 0.01:
        print("\n  ✓ P&L divergence < $0.01 — excellent simulator accuracy")
    elif abs(result.pnl_divergence) < 1.0:
        print("\n  ○ P&L divergence < $1.00 — acceptable (slippage/fees)")
    else:
        print("\n  ⚠ P&L divergence > $1.00 — investigate execution quality")
    print("═" * 55)


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Compare live trades against simulation predictions"
    )
    parser.add_argument("--recording",   required=True,
                        help="Path to .bin market data recording")
    parser.add_argument("--trades",      required=True,
                        help="Path to trades CSV from trade_log_parser.py")
    parser.add_argument("--sim-binary",  default="./build/simulation_validation",
                        help="Path to simulation_validation binary")
    args = parser.parse_args()

    if not pathlib.Path(args.trades).exists():
        print(f"Trades file not found: {args.trades}")
        sys.exit(1)

    live_trades = load_live_trades(args.trades)
    print(f"Loaded {len(live_trades)} live trade events")

    print(f"Running simulation on {args.recording} …")
    sim_result = run_simulation(args.recording, args.sim_binary)

    result = compare(live_trades, sim_result)
    print_comparison(result)


if __name__ == "__main__":
    main()
