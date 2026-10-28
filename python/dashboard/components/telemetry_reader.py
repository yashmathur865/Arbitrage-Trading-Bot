"""
telemetry_reader.py — reads /tmp/arbitrage_telemetry.json safely.

Handles: file not found, JSON parse errors, stale data detection.
Returns None when the engine is offline or data is unavailable.
"""
from __future__ import annotations

import json
import pathlib
import time
from typing import Optional


TELEMETRY_PATH  = "/tmp/arbitrage_telemetry.json"
STALE_THRESHOLD = 5.0   # seconds — consider engine offline if older than this


class TelemetryReader:
    """Thread-safe reader for the engine telemetry JSON file."""

    def __init__(self, path: str = TELEMETRY_PATH) -> None:
        self._path = pathlib.Path(path)

    # ------------------------------------------------------------------
    def read(self) -> Optional[dict]:
        """Return the latest telemetry dict, or None on any error."""
        try:
            text = self._path.read_text()
            return json.loads(text)
        except FileNotFoundError:
            return None
        except json.JSONDecodeError:
            return None   # partial write — will be valid next cycle
        except Exception:
            return None

    # ------------------------------------------------------------------
    def is_engine_running(self, stale_threshold_s: float = STALE_THRESHOLD) -> bool:
        """True if the telemetry file was updated within the last N seconds."""
        try:
            mtime = self._path.stat().st_mtime
            return (time.time() - mtime) <= stale_threshold_s
        except FileNotFoundError:
            return False

    # ------------------------------------------------------------------
    def read_live(self) -> tuple[Optional[dict], bool]:
        """Return (telemetry_dict, is_running) together."""
        return self.read(), self.is_engine_running()
