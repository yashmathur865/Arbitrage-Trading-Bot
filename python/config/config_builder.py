"""
config_builder.py — interactive CLI to configure the arbitrage engine.

Generates /tmp/arbitrage_engine_config.json (engine parameters) and
/tmp/binance_testnet_config.json (decrypted credentials for C++ engine).

Usage:
    python python/config/config_builder.py [--store-credentials] [--show-config]
"""
from __future__ import annotations

import argparse
import getpass
import json
import os
import pathlib
import sys

_ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(_ROOT))

from python.config.key_manager import KeyManager

ENGINE_CONFIG_PATH      = "/tmp/arbitrage_engine_config.json"
CREDENTIALS_PATH        = "/tmp/binance_testnet_config.json"
WATCHDOG_CREDS_PATH     = "/tmp/watchdog_credentials.json"


def _prompt(label: str, default, validator=None):
    """Prompt with a default value; loop until input is valid."""
    while True:
        raw = input(f"  {label} [{default}]: ").strip()
        value = raw if raw else default
        if validator is None:
            return value
        try:
            return validator(value)
        except (ValueError, TypeError) as exc:
            print(f"    Invalid: {exc}. Try again.")


def _positive_int(v) -> int:
    n = int(v)
    if n < 0:
        raise ValueError("must be non-negative")
    return n


def _positive_float(v) -> float:
    f = float(v)
    if f < 0:
        raise ValueError("must be non-negative")
    return f


def _core_index(v) -> int:
    n = int(v)
    if not (0 <= n <= 63):
        raise ValueError("core index must be 0-63")
    return n


# ---------------------------------------------------------------------------
def store_credentials_flow(key_manager: KeyManager) -> None:
    """Interactive flow to encrypt and store API credentials."""
    print("\n── API Credentials ─────────────────────────────────────────────")
    print("  Credentials are encrypted with AES-256-GCM and stored at")
    print(f"  {key_manager._path}")
    print("  They are never written to disk in plaintext.\n")

    api_key    = input("  Binance API key:    ").strip()
    api_secret = getpass.getpass("  Binance API secret: ").strip()
    use_testnet_s = input("  Use testnet? [y/N]: ").strip().lower()
    use_testnet   = use_testnet_s in ("y", "yes")

    passphrase  = getpass.getpass("  Encryption passphrase (new): ")
    passphrase2 = getpass.getpass("  Confirm passphrase:          ")
    if passphrase != passphrase2:
        print("  Passphrases do not match. Aborting.")
        sys.exit(1)

    key_manager.store(api_key, api_secret, use_testnet, passphrase)
    print("  ✓ Credentials encrypted and stored.")


def write_credentials_flow(key_manager: KeyManager) -> tuple[str, bool]:
    """Decrypt credentials and write plaintext files for C++ engine."""
    print("\n── Decrypting Credentials ───────────────────────────────────────")
    passphrase = getpass.getpass("  Passphrase: ")
    try:
        creds = key_manager.load(passphrase)
    except FileNotFoundError:
        print("  No stored credentials found. Run --store-credentials first.")
        sys.exit(1)
    except ValueError as exc:
        print(f"  {exc}")
        sys.exit(1)

    key_manager.write_engine_credentials(passphrase, CREDENTIALS_PATH)
    key_manager.write_watchdog_credentials(passphrase, WATCHDOG_CREDS_PATH)
    return passphrase, creds.get("useTestnet", True)


def build_engine_config() -> dict:
    """Interactive prompts for engine parameters."""
    print("\n── Engine Parameters ────────────────────────────────────────────")

    print("\n  Core pinning (check `nproc` for available cores):")
    io_core    = _prompt("I/O thread core index",  2,   _core_index)
    hot_core   = _prompt("Hot thread core index",  4,   _core_index)
    order_core = _prompt("Order I/O thread core",  6,   _core_index)

    print("\n  Strategy:")
    max_notional = _prompt("Max notional per trade (USDT)", 100.0, _positive_float)
    fee_bps      = _prompt("Fee per leg (basis points)",    10,     _positive_int)

    print("\n  Risk limits:")
    max_eth  = _prompt("Max ETH inventory (lots, 10000=1 ETH)", 10_000, _positive_int)
    max_btc  = _prompt("Max BTC inventory (lots, 100000=1 BTC)", 10_000, _positive_int)
    drawdown = _prompt("Max drawdown (USDT)",                     100.0, _positive_float)
    max_tpm  = _prompt("Max trades per minute (0=unlimited)",     6,     _positive_int)

    print("\n  Networking:")
    rest_timeout = _prompt("REST timeout (ms)", 5_000, _positive_int)

    return {
        "logOutputPath":             "/tmp/arbitrage.log",
        "recordingOutputDirectory":  "/tmp/",
        "ioThreadCoreIndex":         io_core,
        "hotThreadCoreIndex":        hot_core,
        "orderIoThreadCoreIndex":    order_core,
        "maximumNotionalUsdt":       max_notional,
        "feePerLegBasisPoints":      fee_bps,
        "maximumEthInventoryLots":   max_eth,
        "maximumBtcInventoryLots":   max_btc,
        "maximumDrawdownUsdt":       drawdown,
        "maximumTradesPerMinute":    max_tpm,
        "restTimeoutMs":             rest_timeout,
        "outputPath":                "/tmp/arbitrage_telemetry.json",
        "intervalMs":                1000,
    }


def write_engine_config(config: dict) -> None:
    with open(ENGINE_CONFIG_PATH, "w") as fh:
        json.dump(config, fh, indent=2)
    print(f"\n  ✓ Engine config written to {ENGINE_CONFIG_PATH}")


# ---------------------------------------------------------------------------
def main() -> None:
    parser = argparse.ArgumentParser(
        description="Configure the arbitrage engine"
    )
    parser.add_argument(
        "--store-credentials", action="store_true",
        help="Encrypt and store new API credentials",
    )
    parser.add_argument(
        "--show-config", action="store_true",
        help="Print the current engine config and exit",
    )
    parser.add_argument(
        "--credentials-store",
        default=None,
        help="Override path to encrypted credentials store",
    )
    args = parser.parse_args()

    key_manager = KeyManager(args.credentials_store)

    print("═" * 60)
    print("  Arbitrage Engine Configuration Builder")
    print("═" * 60)

    if args.show_config:
        cfg_path = pathlib.Path(ENGINE_CONFIG_PATH)
        if cfg_path.exists():
            print(cfg_path.read_text())
        else:
            print(f"No config file found at {ENGINE_CONFIG_PATH}")
        return

    # Store credentials if requested or if not yet stored.
    if args.store_credentials or not key_manager.exists():
        store_credentials_flow(key_manager)

    # Decrypt and write plaintext credentials for C++ engine.
    _passphrase, _use_testnet = write_credentials_flow(key_manager)

    # Build and write engine config.
    config = build_engine_config()
    write_engine_config(config)

    print("\n" + "═" * 60)
    print("  Configuration complete!")
    print(f"  Engine credentials: {CREDENTIALS_PATH}")
    print(f"  Engine config:      {ENGINE_CONFIG_PATH}")
    print(f"  Run: ./build/live_validation {CREDENTIALS_PATH}")
    print(f"  Or:  python python/watchdog/engine_watchdog.py")
    print("═" * 60)


if __name__ == "__main__":
    main()
