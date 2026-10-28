"""
streamlit_app.py — Arbitrage Engine Live Monitor (home / overview page).

Run with:
    streamlit run python/dashboard/streamlit_app.py

The page auto-refreshes every second by reading /tmp/arbitrage_telemetry.json.
Historical data (last 1 hour) is accumulated in st.session_state.
"""
from __future__ import annotations

import sys
import os
import pathlib
import time
from datetime import datetime

# Make project root importable from Streamlit pages.
_ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(_ROOT))

import streamlit as st

from python.dashboard.components.telemetry_reader import TelemetryReader
from python.dashboard.components.charts           import pnl_line_chart

# ---------------------------------------------------------------------------
st.set_page_config(
    page_title = "Arbitrage Engine Monitor",
    page_icon  = "📈",
    layout     = "wide",
    initial_sidebar_state = "expanded",
)

reader = TelemetryReader()

# ---------------------------------------------------------------------------
# Session state — accumulate snapshots for trend charts.
# ---------------------------------------------------------------------------
if "snapshots"  not in st.session_state: st.session_state.snapshots  = []
if "pnl_series" not in st.session_state: st.session_state.pnl_series = []
if "ts_series"  not in st.session_state: st.session_state.ts_series  = []

# ---------------------------------------------------------------------------
# Read current telemetry.
# ---------------------------------------------------------------------------
telemetry, running = reader.read_live()

if telemetry:
    st.session_state.snapshots.append(telemetry)
    st.session_state.snapshots = st.session_state.snapshots[-3600:]   # 1h @ 1/s

    broker = telemetry.get("broker", {})
    st.session_state.pnl_series.append(broker.get("realized_pnl_usdt", 0.0))
    st.session_state.ts_series.append(
        datetime.fromtimestamp(telemetry.get("timestamp_ms", 0) / 1000)
    )
    st.session_state.pnl_series = st.session_state.pnl_series[-3600:]
    st.session_state.ts_series  = st.session_state.ts_series[-3600:]

# ---------------------------------------------------------------------------
# Header.
# ---------------------------------------------------------------------------
status_colour = "green" if running else "red"
status_text   = "🟢 Engine running" if running else "🔴 Engine offline"

kill_switch_on = False
if telemetry:
    kill_switch_on = telemetry.get("broker", {}).get("kill_switch_triggered", False)

if kill_switch_on:
    st.error("⛔ KILL SWITCH TRIGGERED — trading halted")

col_title, col_status = st.columns([3, 1])
with col_title:
    st.title("📈 Arbitrage Engine Monitor")
with col_status:
    st.metric("Engine", status_text)
    if telemetry:
        age_s = time.time() - telemetry.get("timestamp_ms", 0) / 1000
        st.caption(f"Last update: {age_s:.1f}s ago")

st.divider()

# ---------------------------------------------------------------------------
# Main metrics row.
# ---------------------------------------------------------------------------
if not telemetry:
    st.warning("No telemetry data — is the engine running?")
    st.info("Start the engine: `./build/live_validation` or "
            "`python python/watchdog/engine_watchdog.py`")
else:
    broker   = telemetry.get("broker",   {})
    strategy = telemetry.get("strategy", {})
    mdata    = telemetry.get("market_data", {})
    exec_    = telemetry.get("execution", {})

    # Top KPI row
    c1, c2, c3, c4, c5 = st.columns(5)
    c1.metric("Realized P&L",
              f"${broker.get('realized_pnl_usdt', 0.0):+.2f}",
              delta=None)
    c2.metric("Trades Completed",  broker.get("trades_completed", 0))
    c3.metric("Trades Unwound",    broker.get("trades_unwound",   0))
    c4.metric("Trades Aborted",    broker.get("trades_aborted",   0))
    c5.metric("Opportunities",     strategy.get("opportunities_detected", 0))

    st.divider()

    # P&L chart + execution metrics
    col_chart, col_exec = st.columns([3, 1])

    with col_chart:
        if len(st.session_state.pnl_series) > 1:
            st.plotly_chart(
                pnl_line_chart(
                    st.session_state.ts_series,
                    st.session_state.pnl_series,
                ),
                use_container_width=True,
            )
        else:
            st.info("Accumulating P&L history…")

    with col_exec:
        st.subheader("Execution")
        st.metric("Avg signal→fill",
                  f"{exec_.get('signal_to_fill_avg_us', 0):.1f} µs")
        st.metric("Min / Max",
                  f"{exec_.get('signal_to_fill_min_us', 0)} / "
                  f"{exec_.get('signal_to_fill_max_us', 0)} µs")
        st.metric("Avg slippage",
                  f"{exec_.get('avg_slippage_bps', 0)} bps")

    st.divider()

    # Market data + risk row
    col_mkt, col_risk = st.columns(2)

    book = telemetry.get("book", {})
    with col_mkt:
        st.subheader("📊 Market Data")
        st.table({
            "Symbol":  ["BTC/USDT", "ETH/USDT", "ETH/BTC"],
            "Bid":     [
                f"${book.get('btcusdt_bid', 0):.2f}",
                f"${book.get('ethusdt_bid', 0):.2f}",
                f"{book.get('ethbtc_bid', 0):.6f}",
            ],
            "Ask": [
                f"${book.get('btcusdt_ask', 0):.2f}",
                f"${book.get('ethusdt_ask', 0):.2f}",
                f"{book.get('ethbtc_ask', 0):.6f}",
            ],
        })
        synchronized = mdata.get("synchronized", False)
        st.caption(f"Book sync: {'✅ synchronized' if synchronized else '⚠️ not synchronized'}")

    with col_risk:
        st.subheader("🛡️ Risk Status")
        ks_status = "🔴 TRIGGERED" if kill_switch_on else "🟢 OK"
        st.metric("Kill switch", ks_status)
        st.metric("Frames received",  f"{mdata.get('frames_received', 0):,}")
        st.metric("Gaps detected",    mdata.get("gaps_detected", 0))
        st.metric("Ring drops",       mdata.get("ring_drops", 0))

# ---------------------------------------------------------------------------
# Auto-refresh every 1 second.
# ---------------------------------------------------------------------------
time.sleep(1)
st.rerun()
