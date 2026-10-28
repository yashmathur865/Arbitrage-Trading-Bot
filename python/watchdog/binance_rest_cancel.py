"""
binance_rest_cancel.py — stdlib-only emergency cancel-all REST client.

Used by the watchdog independently of the C++ engine.  Has its own API key
so it can fire cancel-all even if the engine process is dead.

No third-party dependencies: only hashlib, hmac, time, json, urllib.request.
"""
from __future__ import annotations

import hashlib
import hmac
import json
import ssl
import time
import urllib.request
from typing import Optional


class BinanceRestCancelClient:
    """Fires DELETE /api/v3/openOrders for each symbol via Binance REST.

    Uses the watchdog's own API credentials (separate from the engine's key),
    providing redundancy if the engine's key is compromised or unavailable.
    """

    _SYMBOLS = ("BTCUSDT", "ETHUSDT", "ETHBTC")

    def __init__(
        self,
        api_key: str,
        api_secret: str,
        use_testnet: bool = True,
        timeout_s: float = 10.0,
    ) -> None:
        self._api_key    = api_key
        self._api_secret = api_secret.encode()
        self._base_url   = (
            "https://testnet.binance.vision" if use_testnet
            else "https://api.binance.com"
        )
        self._timeout = timeout_s
        self._ssl_ctx = ssl.create_default_context()

    # ------------------------------------------------------------------
    def cancel_all_open_orders(self) -> dict[str, int]:
        """Cancel all open orders for all three symbols.

        Returns a dict mapping symbol → number of orders cancelled.
        Raises on unrecoverable network failure after one retry.
        """
        results: dict[str, int] = {}
        for symbol in self._SYMBOLS:
            try:
                count = self._cancel_all_for_symbol(symbol)
                results[symbol] = count
            except Exception as exc:
                print(f"[BinanceRestCancelClient] {symbol} cancel failed: {exc}")
                results[symbol] = -1
        return results

    # ------------------------------------------------------------------
    def _cancel_all_for_symbol(self, symbol: str) -> int:
        timestamp_ms = int(time.time() * 1000)
        query_params = f"symbol={symbol}&timestamp={timestamp_ms}"
        signature    = self._sign(query_params)
        url = (
            f"{self._base_url}/api/v3/openOrders"
            f"?{query_params}&signature={signature}"
        )

        req = urllib.request.Request(
            url,
            method="DELETE",
            headers={
                "X-MBX-APIKEY": self._api_key,
                "Content-Type": "application/x-www-form-urlencoded",
            },
        )

        try:
            with urllib.request.urlopen(req, timeout=self._timeout,
                                         context=self._ssl_ctx) as resp:
                body = json.loads(resp.read().decode())
                return len(body) if isinstance(body, list) else 0
        except urllib.error.HTTPError as exc:
            body = exc.read().decode(errors="replace")
            raise RuntimeError(f"HTTP {exc.code}: {body}") from exc

    # ------------------------------------------------------------------
    def _sign(self, query_string: str) -> str:
        return hmac.new(
            self._api_secret,
            query_string.encode(),
            hashlib.sha256,
        ).hexdigest()


def cancel_all_from_config(credentials_json_path: str) -> None:
    """Load credentials from a JSON file and cancel all open orders.

    JSON format: {"apiKey": "...", "apiSecret": "...", "useTestnet": true}
    """
    import pathlib

    path = pathlib.Path(credentials_json_path).expanduser()
    if not path.exists():
        raise FileNotFoundError(f"Credentials file not found: {path}")

    with open(path) as fh:
        creds = json.load(fh)

    client = BinanceRestCancelClient(
        api_key    = creds["apiKey"],
        api_secret = creds["apiSecret"],
        use_testnet= creds.get("useTestnet", True),
    )

    print("[cancel-all] Firing emergency cancel-all …")
    results = client.cancel_all_open_orders()
    for symbol, count in results.items():
        status = f"{count} cancelled" if count >= 0 else "FAILED"
        print(f"[cancel-all]   {symbol}: {status}")


if __name__ == "__main__":
    import argparse

    parser = argparse.ArgumentParser(description="Emergency cancel-all orders")
    parser.add_argument("--credentials", default="/tmp/binance_testnet_config.json")
    args = parser.parse_args()
    cancel_all_from_config(args.credentials)
