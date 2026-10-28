"""
3_Execution.py — signal-to-fill latency and slippage metrics.
"""
import sys
import pathlib
import time

_ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(_ROOT))

import streamlit as st

from python.dashboard.components.telemetry_reader import TelemetryReader
from python.dashboard.components.charts           import latency_gauge

st.set_page_config(page_title="Execution Metrics", page_icon="⚡", layout="wide")
st.title("⚡ Execution Quality")

reader = TelemetryReader()
telemetry, running = reader.read_live()

if not telemetry:
    st.warning("No telemetry — engine offline")
    time.sleep(1); st.rerun()

exec_   = telemetry.get("execution", {})
broker  = telemetry.get("broker",    {})

avg_us = exec_.get("signal_to_fill_avg_us", 0.0)
min_us = exec_.get("signal_to_fill_min_us", 0)
max_us = exec_.get("signal_to_fill_max_us", 0)
slip   = exec_.get("avg_slippage_bps",      0)

# Latency gauge + stats.
col_gauge, col_stats = st.columns([1, 1])

with col_gauge:
    if avg_us > 0:
        st.plotly_chart(
            latency_gauge(avg_us, min_us, max_us),
            use_container_width=True,
        )
    else:
        st.info("No completed trades yet — latency data will appear after the "
                "first successful trade.")

with col_stats:
    st.subheader("Latency Summary")
    st.metric("Average signal→fill", f"{avg_us:.1f} µs")
    st.metric("Minimum",             f"{min_us} µs")
    st.metric("Maximum",             f"{max_us} µs")
    st.divider()

    st.subheader("Slippage")
    st.metric("Average slippage", f"{slip:+d} bps",
              help="Predicted PnL minus realized PnL, in basis points. "
                   "Positive = worse than predicted.")

    st.divider()
    st.subheader("Trade Counts")
    st.metric("Attempted",  broker.get("trades_attempted",  0))
    st.metric("Completed",  broker.get("trades_completed",  0))
    st.metric("Unwound",    broker.get("trades_unwound",    0))
    st.metric("Aborted",    broker.get("trades_aborted",    0))

    fill_rate = 0.0
    attempted = broker.get("trades_attempted", 0)
    completed = broker.get("trades_completed", 0)
    if attempted > 0:
        fill_rate = completed / attempted * 100
    st.metric("Fill rate", f"{fill_rate:.1f}%")

st.divider()
st.subheader("Execution Path")
st.info(
    "Orders are submitted via the **WebSocket Order API** when the connection "
    "is available, falling back to REST if not. "
    "The WS path eliminates the per-order TLS handshake (~50-200ms), "
    "reducing signal-to-fill latency to ~1-10ms per leg."
)

time.sleep(1); st.rerun()
