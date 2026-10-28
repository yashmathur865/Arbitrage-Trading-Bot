#!/usr/bin/env python3
"""
telemetry_generator.py — Generate mock telemetry for dashboard testing.

Simulates a live engine writing telemetry snapshots to /tmp/arbitrage_telemetry.json
every second. Run in the background while the dashboard is open.

Usage:
    python3 telemetry_generator.py
"""
import json
import pathlib
import time
import random
from datetime import datetime, timedelta

TELEMETRY_PATH = pathlib.Path("/tmp/arbitrage_telemetry.json")
TEMP_PATH = pathlib.Path("/tmp/arbitrage_telemetry.json.tmp")

# Simulation state
start_time = time.time()
pnl_usdt = 0.0
trades_attempted = 0
trades_completed = 0
frames_received = 0


def generate_telemetry():
    """Generate a single telemetry snapshot."""
    global pnl_usdt, trades_attempted, trades_completed, frames_received
    
    # Simulate organic growth
    frames_received += random.randint(20, 35)  # ~3 symbols × 10/s with variation
    
    # Occasionally generate an opportunity
    if random.random() < 0.15:
        trades_attempted += 1
        if random.random() < 0.6:  # 60% fill rate
            trades_completed += 1
            # Small random PnL (positive for demo)
            pnl_usdt += random.uniform(0.50, 5.00)
    
    elapsed = time.time() - start_time
    
    return {
        "timestamp_ms": int(time.time() * 1000),
        "elapsed_seconds": int(elapsed),
        "engine": {
            "frames_received": frames_received,
            "frames_synchronized": int(frames_received * 0.99),  # ~99% sync rate
            "gaps_detected": 0,
            "reconnects": 0,
            "opportunities_detected": trades_attempted,
        },
        "book": {
            "btcusdt_bid": 42500 + random.uniform(-50, 50),
            "btcusdt_ask": 42501 + random.uniform(-50, 50),
            "ethusdt_bid": 2300 + random.uniform(-5, 5),
            "ethusdt_ask": 2301 + random.uniform(-5, 5),
            "ethbtc_bid": 0.0541 + random.uniform(-0.0001, 0.0001),
            "ethbtc_ask": 0.0542 + random.uniform(-0.0001, 0.0001),
        },
        "strategy": {
            "signal_type": random.choice(["none", "direction_a", "direction_b"]) if random.random() < 0.1 else "none",
            "profit_basis_points": random.uniform(0, 50) if random.random() < 0.1 else 0,
        },
        "broker": {
            "trades_attempted": trades_attempted,
            "trades_completed": trades_completed,
            "realized_pnl_usdt": pnl_usdt,
            "max_profit_basis_points": random.uniform(20, 100),
            "kill_switch_triggered": False,
            "btc_inventory_lots": random.randint(-50, 50),
            "eth_inventory_lots": random.randint(-100, 100),
        },
        "latency": {
            "io_to_ring_p99_us": random.uniform(30, 100),
            "ring_to_book_p99_us": random.uniform(500, 2000),
            "book_apply_p99_us": random.uniform(2, 10),
            "strategy_eval_p99_us": random.uniform(1, 5),
        },
    }


def write_telemetry(data: dict) -> None:
    """Atomically write telemetry via temp file + rename."""
    json_str = json.dumps(data, indent=2)
    TEMP_PATH.write_text(json_str)
    TEMP_PATH.rename(TELEMETRY_PATH)


def main():
    """Generate telemetry every second."""
    print(f"[telemetry_generator] Writing to {TELEMETRY_PATH} every 1 second...")
    print("[telemetry_generator] Press Ctrl+C to stop.")
    
    try:
        while True:
            telemetry = generate_telemetry()
            write_telemetry(telemetry)
            
            # Print a status line
            pnl = telemetry["broker"]["realized_pnl_usdt"]
            trades = telemetry["broker"]["trades_completed"]
            print(f"  [{datetime.now().strftime('%H:%M:%S')}] "
                  f"Frames: {telemetry['engine']['frames_received']:5d} | "
                  f"Trades: {trades:3d} | "
                  f"PnL: ${pnl:7.2f}")
            
            time.sleep(1.0)
    except KeyboardInterrupt:
        print("\n[telemetry_generator] Stopped.")


if __name__ == "__main__":
    main()
