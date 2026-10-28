"""
4_Post_Trade.py — trade history table and session analysis.
"""
import sys
import pathlib
import time
from datetime import datetime

_ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(_ROOT))

import streamlit as st

from python.dashboard.components.telemetry_reader import TelemetryReader

st.set_page_config(page_title="Post-Trade", page_icon="📋", layout="wide")
st.title("📋 Post-Trade Analysis")

reader = TelemetryReader()

# Accumulate trade events by detecting increments in trade counters.
if "prev_completed" not in st.session_state:
    st.session_state.prev_completed  = 0
    st.session_state.prev_unwound    = 0
    st.session_state.prev_aborted    = 0
    st.session_state.prev_pnl        = 0.0
    st.session_state.trade_events    = []

telemetry, running = reader.read_live()

if telemetry:
    broker = telemetry.get("broker", {})
    now_ts = datetime.fromtimestamp(
        telemetry.get("timestamp_ms", 0) / 1000
    )

    curr_completed = broker.get("trades_completed", 0)
    curr_unwound   = broker.get("trades_unwound",   0)
    curr_aborted   = broker.get("trades_aborted",   0)
    curr_pnl       = broker.get("realized_pnl_usdt", 0.0)

    # Detect new completed trade.
    if curr_completed > st.session_state.prev_completed:
        for _ in range(curr_completed - st.session_state.prev_completed):
            pnl_delta = curr_pnl - st.session_state.prev_pnl
            st.session_state.trade_events.append({
                "Time":    now_ts.strftime("%H:%M:%S"),
                "Outcome": "Complete",
                "PnL ($)": f"{pnl_delta:+.4f}",
            })
            st.session_state.prev_pnl = curr_pnl

    if curr_unwound > st.session_state.prev_unwound:
        for _ in range(curr_unwound - st.session_state.prev_unwound):
            pnl_delta = curr_pnl - st.session_state.prev_pnl
            st.session_state.trade_events.append({
                "Time":    now_ts.strftime("%H:%M:%S"),
                "Outcome": "Unwound",
                "PnL ($)": f"{pnl_delta:+.4f}",
            })
            st.session_state.prev_pnl = curr_pnl

    if curr_aborted > st.session_state.prev_aborted:
        for _ in range(curr_aborted - st.session_state.prev_aborted):
            st.session_state.trade_events.append({
                "Time":    now_ts.strftime("%H:%M:%S"),
                "Outcome": "⚠️ Aborted",
                "PnL ($)": "N/A (manual intervention required)",
            })

    st.session_state.prev_completed = curr_completed
    st.session_state.prev_unwound   = curr_unwound
    st.session_state.prev_aborted   = curr_aborted

# Summary row.
if telemetry:
    broker = telemetry.get("broker", {})
    c1, c2, c3 = st.columns(3)
    c1.metric("Total P&L", f"${broker.get('realized_pnl_usdt', 0):+.4f}")
    c2.metric("Completed trades",    broker.get("trades_completed", 0))
    c3.metric("Trades per hour (est)",
              f"{broker.get('trades_attempted', 0) * 60:.0f}")

st.divider()
st.subheader("Trade Events (this session)")

events = st.session_state.trade_events
if not events:
    st.info("No trades completed yet in this session.")
else:
    # Show newest first.
    import pandas as pd
    df = pd.DataFrame(events[::-1])
    st.dataframe(df, use_container_width=True, hide_index=True)

st.divider()
st.subheader("Offline Analysis")
st.info(
    "After a session ends, run:\n\n"
    "```bash\n"
    "python python/analysis/trade_log_parser.py --telemetry-archive logs/\n"
    "python python/analysis/replay_compare.py "
    "--recording /tmp/market_data_*.bin --trades logs/trades.csv\n"
    "```"
)

time.sleep(1); st.rerun()
