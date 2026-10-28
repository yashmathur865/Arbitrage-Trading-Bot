"""
charts.py — reusable Plotly chart builders for the dashboard.
"""
from __future__ import annotations

from typing import Optional
import plotly.graph_objects as go


def pnl_line_chart(
    timestamps: list,
    pnl_values: list[float],
    title: str = "Realized P&L (USDT)",
) -> go.Figure:
    """Line chart of cumulative P&L over time."""
    colour = "green" if (pnl_values[-1] >= 0 if pnl_values else True) else "red"
    fig = go.Figure()
    fig.add_trace(go.Scatter(
        x=timestamps,
        y=pnl_values,
        mode="lines",
        line=dict(color=colour, width=2),
        fill="tozeroy",
        fillcolor="rgba(0,200,100,0.1)" if colour == "green" else "rgba(200,0,0,0.1)",
        name="PnL",
    ))
    fig.update_layout(
        title=title,
        xaxis_title="Time",
        yaxis_title="USDT",
        height=280,
        margin=dict(l=10, r=10, t=40, b=10),
        paper_bgcolor="rgba(0,0,0,0)",
        plot_bgcolor="rgba(0,0,0,0)",
    )
    fig.add_hline(y=0, line_dash="dash", line_color="grey", line_width=1)
    return fig


def latency_gauge(
    avg_us: float,
    min_us: float,
    max_us: float,
) -> go.Figure:
    """Gauge chart for signal-to-fill latency."""
    fig = go.Figure(go.Indicator(
        mode="gauge+number+delta",
        value=avg_us,
        number={"suffix": " µs"},
        delta={"reference": 50.0, "suffix": " µs"},
        title={"text": "Avg Signal→Fill Latency"},
        gauge={
            "axis": {"range": [0, max(max_us * 1.2, 200)]},
            "bar": {"color": "royalblue"},
            "steps": [
                {"range": [0, 20],   "color": "lightgreen"},
                {"range": [20, 100], "color": "lightyellow"},
                {"range": [100, 500],"color": "lightsalmon"},
            ],
            "threshold": {
                "line": {"color": "red", "width": 2},
                "thickness": 0.75,
                "value": 200,
            },
        },
    ))
    fig.update_layout(height=280, margin=dict(l=20, r=20, t=60, b=20),
                      paper_bgcolor="rgba(0,0,0,0)")
    return fig


def price_bar_chart(
    labels:  list[str],
    bids:    list[float],
    asks:    list[float],
) -> go.Figure:
    """Clustered bar chart of bid/ask prices."""
    fig = go.Figure(data=[
        go.Bar(name="Bid", x=labels, y=bids, marker_color="green"),
        go.Bar(name="Ask", x=labels, y=asks, marker_color="red"),
    ])
    fig.update_layout(
        barmode="group",
        title="Current Bid / Ask Prices",
        height=300,
        margin=dict(l=10, r=10, t=40, b=10),
        paper_bgcolor="rgba(0,0,0,0)",
        plot_bgcolor="rgba(0,0,0,0)",
    )
    return fig


def opportunity_rate_chart(
    timestamps: list,
    opp_counts: list[int],
) -> go.Figure:
    """Bar chart of opportunity detections per snapshot."""
    fig = go.Figure()
    fig.add_trace(go.Bar(
        x=timestamps,
        y=opp_counts,
        marker_color="steelblue",
        name="Opportunities",
    ))
    fig.update_layout(
        title="Opportunities Detected (cumulative)",
        height=220,
        margin=dict(l=10, r=10, t=40, b=10),
        paper_bgcolor="rgba(0,0,0,0)",
        plot_bgcolor="rgba(0,0,0,0)",
    )
    return fig
