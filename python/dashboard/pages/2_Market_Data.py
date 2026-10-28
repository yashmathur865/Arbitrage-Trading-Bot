"""
2_Market_Data.py — live book prices and opportunity rate.
"""
import sys
import pathlib
import time
from datetime import datetime

_ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(_ROOT))

import streamlit as st

from python.dashboard.components.telemetry_reader import TelemetryReader
from python.dashboard.components.charts           import (
    price_bar_chart, opportunity_rate_chart
)

st.set_page_config(page_title="Market Data", page_icon="📊", layout="wide")
st.title("📊 Market Data")

reader = TelemetryReader()

if "opp_series"    not in st.session_state: st.session_state.opp_series    = []
if "opp_ts_series" not in st.session_state: st.session_state.opp_ts_series = []

telemetry, running = reader.read_live()

if not telemetry:
    st.warning("No telemetry — engine offline")
    time.sleep(1); st.rerun()

book     = telemetry.get("book", {})
strategy = telemetry.get("strategy", {})
mdata    = telemetry.get("market_data", {})

# Accumulate opportunity history.
st.session_state.opp_series.append(strategy.get("opportunities_detected", 0))
st.session_state.opp_ts_series.append(
    datetime.fromtimestamp(telemetry.get("timestamp_ms", 0) / 1000)
)
st.session_state.opp_series    = st.session_state.opp_series[-3600:]
st.session_state.opp_ts_series = st.session_state.opp_ts_series[-3600:]

# Spread + price table.
col_prices, col_opp = st.columns([1, 2])

with col_prices:
    st.subheader("Live Prices")
    btc_spread = book.get("btcusdt_ask", 0) - book.get("btcusdt_bid", 0)
    eth_spread = book.get("ethusdt_ask", 0) - book.get("ethusdt_bid", 0)
    ebc_spread = book.get("ethbtc_ask",  0) - book.get("ethbtc_bid",  0)

    st.metric("BTC/USDT bid",
              f"${book.get('btcusdt_bid', 0):,.2f}",
              f"spread ${btc_spread:.2f}")
    st.metric("ETH/USDT bid",
              f"${book.get('ethusdt_bid', 0):,.2f}",
              f"spread ${eth_spread:.2f}")
    st.metric("ETH/BTC bid",
              f"{book.get('ethbtc_bid', 0):.6f}",
              f"spread {ebc_spread:.6f}")

    sync = mdata.get("synchronized", False)
    st.divider()
    st.metric("Book status", "✅ Synchronized" if sync else "⚠️ Not synchronized")
    st.metric("Frames recv'd", f"{mdata.get('frames_received', 0):,}")
    st.metric("Reconnects",    mdata.get("reconnects", 0))

with col_opp:
    st.subheader("Prices vs. Arbitrage Opportunities")
    st.plotly_chart(
        price_bar_chart(
            ["BTC/USDT", "ETH/USDT"],
            [book.get("btcusdt_bid", 0), book.get("ethusdt_bid", 0)],
            [book.get("btcusdt_ask", 0), book.get("ethusdt_ask", 0)],
        ),
        use_container_width=True,
    )

    if len(st.session_state.opp_series) > 1:
        st.plotly_chart(
            opportunity_rate_chart(
                st.session_state.opp_ts_series,
                st.session_state.opp_series,
            ),
            use_container_width=True,
        )

st.caption(f"Direction A detections: {strategy.get('opportunities_direction_a', 0)}")
st.caption(f"Direction B detections: {strategy.get('opportunities_direction_b', 0)}")
st.caption(f"Max net profit seen:    {strategy.get('max_net_profit_bps', 0)} bps")

time.sleep(1); st.rerun()
