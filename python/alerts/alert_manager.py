"""
alert_manager.py — send alerts via Telegram, email, and console.

Supports three channels (all optional):
  • Console (stderr) — always active
  • Telegram Bot API — requires bot token + chat ID
  • Email via SMTP   — requires host, from, to addresses

Duplicate suppression: the same message is not re-sent for 30 seconds.
"""
from __future__ import annotations

import json
import os
import smtplib
import sys
import time
import urllib.error
import urllib.request
from datetime import datetime
from email.mime.text import MIMEText
from typing import Optional


_DEDUP_WINDOW_S = 30


class AlertManager:
    """Route alerts to configured channels."""

    def __init__(
        self,
        telegram_token:   Optional[str] = None,
        telegram_chat_id: Optional[str] = None,
        email_smtp_host:  Optional[str] = None,
        email_from:       Optional[str] = None,
        email_to:         Optional[str] = None,
        email_password:   Optional[str] = None,
    ) -> None:
        self._telegram_token    = telegram_token
        self._telegram_chat_id  = telegram_chat_id
        self._email_smtp_host   = email_smtp_host
        self._email_from        = email_from
        self._email_to          = email_to
        self._email_password    = email_password
        self._sent_cache: dict[str, float] = {}   # message → last sent time

    # ------------------------------------------------------------------
    def critical(self, message: str) -> None:
        self._send("🔴 CRITICAL", message)

    def high(self, message: str) -> None:
        self._send("🟠 HIGH", message)

    def info(self, message: str) -> None:
        self._send("ℹ️  INFO", message)

    # ------------------------------------------------------------------
    def _send(self, severity: str, message: str) -> None:
        full_message = f"[Arbitrage] {severity}: {message}"

        # Duplicate suppression.
        now = time.monotonic()
        last_sent = self._sent_cache.get(full_message, 0)
        if now - last_sent < _DEDUP_WINDOW_S:
            return
        self._sent_cache[full_message] = now

        # Console always.
        ts = datetime.now().strftime("%H:%M:%S")
        print(f"[alert {ts}] {full_message}", file=sys.stderr, flush=True)

        # Telegram (non-blocking best-effort).
        if self._telegram_token and self._telegram_chat_id:
            self._send_telegram(full_message)

        # Email (non-blocking best-effort).
        if self._email_smtp_host and self._email_from and self._email_to:
            self._send_email(severity, message, full_message)

    # ------------------------------------------------------------------
    def _send_telegram(self, text: str) -> None:
        url     = (f"https://api.telegram.org/bot{self._telegram_token}"
                   f"/sendMessage")
        payload = json.dumps({
            "chat_id": self._telegram_chat_id,
            "text":    text,
        }).encode()
        req = urllib.request.Request(
            url,
            data=payload,
            method="POST",
            headers={"Content-Type": "application/json"},
        )
        try:
            with urllib.request.urlopen(req, timeout=5) as _:
                pass
        except Exception as exc:
            print(f"[alert] Telegram delivery failed: {exc}", file=sys.stderr)

    # ------------------------------------------------------------------
    def _send_email(self, severity: str, body: str, full_message: str) -> None:
        try:
            msg = MIMEText(full_message)
            msg["Subject"] = f"[Arbitrage] {severity}"
            msg["From"]    = self._email_from
            msg["To"]      = self._email_to

            with smtplib.SMTP(self._email_smtp_host, 587, timeout=10) as server:
                server.ehlo()
                server.starttls()
                if self._email_password:
                    server.login(self._email_from, self._email_password)
                server.sendmail(self._email_from, [self._email_to], msg.as_string())
        except Exception as exc:
            print(f"[alert] Email delivery failed: {exc}", file=sys.stderr)

    # ------------------------------------------------------------------
    @classmethod
    def from_env(cls) -> "AlertManager":
        """Create an AlertManager from environment variables."""
        return cls(
            telegram_token   = os.environ.get("TELEGRAM_TOKEN"),
            telegram_chat_id = os.environ.get("TELEGRAM_CHAT_ID"),
            email_smtp_host  = os.environ.get("EMAIL_SMTP_HOST"),
            email_from       = os.environ.get("EMAIL_FROM"),
            email_to         = os.environ.get("EMAIL_TO"),
            email_password   = os.environ.get("EMAIL_PASSWORD"),
        )
