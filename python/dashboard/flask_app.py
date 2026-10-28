#!/usr/bin/env python3
"""
Simple Flask dashboard for Arbitrage Engine telemetry.
Reads real-time telemetry JSON and displays live metrics.
"""

import json
import os
from datetime import datetime
from flask import Flask, jsonify, render_template_string
import threading
import time

app = Flask(__name__)

# Telemetry file path
TELEMETRY_FILE = "/tmp/arbitrage_telemetry.json"
STALE_THRESHOLD = 5  # seconds

# In-memory cache
telemetry_cache = {}
last_update_time = 0

def read_telemetry():
    """Read telemetry JSON file safely."""
    global telemetry_cache, last_update_time
    
    try:
        if os.path.exists(TELEMETRY_FILE):
            with open(TELEMETRY_FILE, 'r') as f:
                data = json.load(f)
                telemetry_cache = data
                last_update_time = time.time()
                return data
    except (json.JSONDecodeError, IOError) as e:
        print(f"Error reading telemetry: {e}")
    
    return telemetry_cache

def is_stale():
    """Check if telemetry data is stale."""
    return (time.time() - last_update_time) > STALE_THRESHOLD

def format_currency(value):
    """Format number as USD."""
    if isinstance(value, (int, float)):
        return f"${value:,.2f}"
    return str(value)

def format_number(value, decimals=0):
    """Format number with commas."""
    if isinstance(value, (int, float)):
        return f"{value:,.{int(decimals)}f}"
    return str(value)

@app.route('/')
def index():
    """Main dashboard page."""
    telemetry = read_telemetry()
    stale = is_stale()
    
    html = """
    <!DOCTYPE html>
    <html lang="en">
    <head>
        <meta charset="UTF-8">
        <meta name="viewport" content="width=device-width, initial-scale=1.0">
        <title>Arbitrage Engine Monitor</title>
        <style>
            * {
                margin: 0;
                padding: 0;
                box-sizing: border-box;
            }
            
            body {
                font-family: -apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, sans-serif;
                background: linear-gradient(135deg, #1e3c72 0%, #2a5298 100%);
                color: #fff;
                min-height: 100vh;
                padding: 20px;
            }
            
            .container {
                max-width: 1400px;
                margin: 0 auto;
            }
            
            .header {
                text-align: center;
                margin-bottom: 40px;
            }
            
            .header h1 {
                font-size: 2.5em;
                margin-bottom: 10px;
            }
            
            .status {
                display: inline-flex;
                align-items: center;
                gap: 10px;
                font-size: 1.2em;
                padding: 10px 20px;
                background: rgba(255, 255, 255, 0.1);
                border-radius: 8px;
                backdrop-filter: blur(10px);
            }
            
            .status-dot {
                display: inline-block;
                width: 12px;
                height: 12px;
                border-radius: 50%;
                animation: pulse 2s infinite;
            }
            
            .status-dot.online { background-color: #10b981; }
            .status-dot.offline { background-color: #ef4444; }
            
            @keyframes pulse {
                0%, 100% { opacity: 1; }
                50% { opacity: 0.5; }
            }
            
            .update-time {
                font-size: 0.9em;
                color: #cbd5e1;
                margin-top: 10px;
            }
            
            .metrics-grid {
                display: grid;
                grid-template-columns: repeat(auto-fit, minmax(250px, 1fr));
                gap: 20px;
                margin-bottom: 30px;
            }
            
            .metric-card {
                background: rgba(255, 255, 255, 0.1);
                border-radius: 12px;
                padding: 20px;
                backdrop-filter: blur(10px);
                border: 1px solid rgba(255, 255, 255, 0.2);
                transition: transform 0.3s, background 0.3s;
            }
            
            .metric-card:hover {
                transform: translateY(-5px);
                background: rgba(255, 255, 255, 0.15);
            }
            
            .metric-label {
                font-size: 0.9em;
                color: #cbd5e1;
                margin-bottom: 8px;
                text-transform: uppercase;
                letter-spacing: 1px;
            }
            
            .metric-value {
                font-size: 2em;
                font-weight: bold;
                color: #10b981;
            }
            
            .metric-value.positive { color: #10b981; }
            .metric-value.negative { color: #ef4444; }
            .metric-value.neutral { color: #64748b; }
            
            .section {
                margin-bottom: 30px;
            }
            
            .section-title {
                font-size: 1.3em;
                margin-bottom: 15px;
                padding-bottom: 10px;
                border-bottom: 2px solid rgba(255, 255, 255, 0.2);
            }
            
            .table-container {
                background: rgba(255, 255, 255, 0.1);
                border-radius: 12px;
                overflow: hidden;
                backdrop-filter: blur(10px);
                border: 1px solid rgba(255, 255, 255, 0.2);
            }
            
            table {
                width: 100%;
                border-collapse: collapse;
            }
            
            th {
                background: rgba(255, 255, 255, 0.15);
                padding: 15px;
                text-align: left;
                font-weight: 600;
                border-bottom: 1px solid rgba(255, 255, 255, 0.2);
                text-transform: uppercase;
                font-size: 0.85em;
            }
            
            td {
                padding: 12px 15px;
                border-bottom: 1px solid rgba(255, 255, 255, 0.1);
            }
            
            tr:hover {
                background: rgba(255, 255, 255, 0.05);
            }
            
            .auto-refresh {
                text-align: right;
                color: #cbd5e1;
                font-size: 0.9em;
                margin-top: 20px;
            }
        </style>
    </head>
    <body>
        <div class="container">
            <div class="header">
                <h1>📈 Arbitrage Engine Monitor</h1>
                <div class="status">
                    <span class="status-dot """ + ("online" if not stale else "offline") + """"></span>
                    <span>Engine """ + ("running" if not stale else "OFFLINE") + """</span>
                </div>
                <div class="update-time">
                    Last update: """ + (f"{time.time() - last_update_time:.1f}s ago" if telemetry else "No data") + """
                </div>
            </div>
            
            <!-- Main Metrics -->
            <div class="metrics-grid">
                <div class="metric-card">
                    <div class="metric-label">Realized P&L</div>
                    <div class="metric-value positive">""" + (f"${telemetry.get('broker', {}).get('realized_pnl_usdt', 0):,.2f}" if telemetry else "$0.00") + """</div>
                </div>
                <div class="metric-card">
                    <div class="metric-label">Trades Completed</div>
                    <div class="metric-value">""" + (str(telemetry.get('broker', {}).get('trades_completed', 0)) if telemetry else "0") + """</div>
                </div>
                <div class="metric-card">
                    <div class="metric-label">Opportunities</div>
                    <div class="metric-value">""" + (str(telemetry.get('engine', {}).get('opportunities_detected', 0)) if telemetry else "0") + """</div>
                </div>
                <div class="metric-card">
                    <div class="metric-label">Frames Received</div>
                    <div class="metric-value">""" + (f"{telemetry.get('engine', {}).get('frames_received', 0):,}" if telemetry else "0") + """</div>
                </div>
            </div>
            
            <!-- Book Data -->
            <div class="section">
                <h2 class="section-title">📊 Market Data</h2>
                <div class="table-container">
                    <table>
                        <thead>
                            <tr>
                                <th>Symbol</th>
                                <th>Bid</th>
                                <th>Ask</th>
                                <th>Spread</th>
                            </tr>
                        </thead>
                        <tbody>
    """
    
    if telemetry and 'book' in telemetry:
        book = telemetry['book']
        symbols = [
            ('BTC/USDT', 'btcusdt_bid', 'btcusdt_ask'),
            ('ETH/USDT', 'ethusdt_bid', 'ethusdt_ask'),
            ('ETH/BTC', 'ethbtc_bid', 'ethbtc_ask'),
        ]
        
        for symbol, bid_key, ask_key in symbols:
            bid = book.get(bid_key, 0)
            ask = book.get(ask_key, 0)
            spread_bps = ((ask - bid) / bid * 10000) if bid > 0 else 0
            html += f"""
                            <tr>
                                <td><strong>{symbol}</strong></td>
                                <td>${bid:,.4f}</td>
                                <td>${ask:,.4f}</td>
                                <td>{spread_bps:.2f} bps</td>
                            </tr>
            """
    
    html += """
                        </tbody>
                    </table>
                </div>
            </div>
            
            <!-- Broker Status -->
            <div class="section">
                <h2 class="section-title">🎯 Execution Summary</h2>
                <div class="metrics-grid">
    """
    
    if telemetry and 'broker' in telemetry:
        broker = telemetry['broker']
        html += f"""
                    <div class="metric-card">
                        <div class="metric-label">Trades Attempted</div>
                        <div class="metric-value">{broker.get('trades_attempted', 0)}</div>
                    </div>
                    <div class="metric-card">
                        <div class="metric-label">Fill Rate</div>
                        <div class="metric-value">{(broker.get('trades_completed', 0) / max(broker.get('trades_attempted', 1), 1) * 100):.1f}%</div>
                    </div>
                    <div class="metric-card">
                        <div class="metric-label">Max Profit Per Trade</div>
                        <div class="metric-value">{broker.get('max_profit_basis_points', 0):.2f} bps</div>
                    </div>
                    <div class="metric-card">
                        <div class="metric-label">Kill Switch</div>
                        <div class="metric-value """ + ("negative" if broker.get('kill_switch_triggered') else "positive") + """">""" + ("🔴 TRIGGERED" if broker.get('kill_switch_triggered') else "🟢 OK") + """</div>
                    </div>
        """
    
    html += """
                </div>
            </div>
            
            <!-- Engine Diagnostics -->
            <div class="section">
                <h2 class="section-title">🔧 Engine Diagnostics</h2>
                <div class="metrics-grid">
    """
    
    if telemetry and 'engine' in telemetry:
        engine = telemetry['engine']
        html += f"""
                    <div class="metric-card">
                        <div class="metric-label">Gaps Detected</div>
                        <div class="metric-value """ + ("negative" if engine.get('gaps_detected', 0) > 0 else "positive") + """>{engine.get('gaps_detected', 0)}</div>
                    </div>
                    <div class="metric-card">
                        <div class="metric-label">Reconnects</div>
                        <div class="metric-value neutral">{engine.get('reconnects', 0)}</div>
                    </div>
                    <div class="metric-card">
                        <div class="metric-label">Synchronized Frames</div>
                        <div class="metric-value">{engine.get('frames_synchronized', 0):,}</div>
                    </div>
        """
    
    if telemetry and 'latency' in telemetry:
        latency = telemetry['latency']
        html += f"""
                    <div class="metric-card">
                        <div class="metric-label">Ring→Book p99 (µs)</div>
                        <div class="metric-value">{latency.get('ring_to_book_p99_us', 0):.0f}</div>
                    </div>
                    <div class="metric-card">
                        <div class="metric-label">Book Apply p99 (µs)</div>
                        <div class="metric-value">{latency.get('book_apply_p99_us', 0):.1f}</div>
                    </div>
        """
    
    html += """
                </div>
            </div>
            
            <div class="auto-refresh">
                🔄 Auto-refreshing every 1 second
            </div>
        </div>
        
        <script>
            // Auto-refresh page every 1 second
            setTimeout(() => location.reload(), 1000);
        </script>
    </body>
    </html>
    """
    
    return html

@app.route('/api/telemetry')
def api_telemetry():
    """API endpoint for raw telemetry JSON."""
    telemetry = read_telemetry()
    return jsonify({
        "data": telemetry,
        "is_stale": is_stale(),
        "last_update_seconds_ago": time.time() - last_update_time
    })

if __name__ == '__main__':
    print("🚀 Flask dashboard starting on http://localhost:5000")
    print("📊 Reading telemetry from: " + TELEMETRY_FILE)
    app.run(host='0.0.0.0', port=5000, debug=False, threaded=True)
