"""
key_manager.py — AES-256-GCM encrypted credential storage.

Credentials are encrypted at rest using AES-256-GCM with a key derived from a
user-supplied passphrase via PBKDF2-HMAC-SHA256 (480,000 iterations, OWASP 2024).

File format (binary):
    [16 bytes salt] [12 bytes nonce] [ciphertext + 16-byte GCM tag]

Usage:
    km = KeyManager()
    km.store("my_api_key", "my_api_secret", use_testnet=True, passphrase="hunter2")
    creds = km.load("hunter2")
    km.write_engine_credentials("hunter2", "/tmp/binance_testnet_config.json")
"""
from __future__ import annotations

import json
import os
import pathlib
import stat
from typing import Optional


_PBKDF2_ITERATIONS = 480_000
_SALT_LEN  = 16
_NONCE_LEN = 12
_KEY_LEN   = 32  # AES-256


def _derive_key(passphrase: str, salt: bytes) -> bytes:
    import hashlib
    return hashlib.pbkdf2_hmac(
        "sha256",
        passphrase.encode(),
        salt,
        _PBKDF2_ITERATIONS,
        dklen=_KEY_LEN,
    )


class KeyManager:
    """Encrypt and decrypt Binance API credentials."""

    DEFAULT_PATH = pathlib.Path("~/.arbitrage/credentials.enc")

    def __init__(self, credentials_path: Optional[str] = None) -> None:
        self._path = pathlib.Path(
            credentials_path or self.DEFAULT_PATH
        ).expanduser()

    # ------------------------------------------------------------------
    def store(
        self,
        api_key:    str,
        api_secret: str,
        use_testnet: bool,
        passphrase: str,
    ) -> None:
        """Encrypt credentials and write to disk."""
        try:
            from cryptography.hazmat.primitives.ciphers.aead import AESGCM
        except ImportError:
            raise ImportError("Install: pip install cryptography")

        plaintext = json.dumps({
            "apiKey":     api_key,
            "apiSecret":  api_secret,
            "useTestnet": use_testnet,
        }).encode()

        salt  = os.urandom(_SALT_LEN)
        nonce = os.urandom(_NONCE_LEN)
        key   = _derive_key(passphrase, salt)

        ciphertext = AESGCM(key).encrypt(nonce, plaintext, None)

        self._path.parent.mkdir(parents=True, exist_ok=True)
        with open(self._path, "wb") as fh:
            fh.write(salt + nonce + ciphertext)

        # Owner read-only.
        os.chmod(self._path, stat.S_IRUSR | stat.S_IWUSR)
        print(f"[KeyManager] Credentials stored at {self._path}")

    # ------------------------------------------------------------------
    def load(self, passphrase: str) -> dict:
        """Decrypt and return credentials dict.

        Raises FileNotFoundError if not stored yet.
        Raises ValueError on wrong passphrase (AESGCM tag mismatch).
        """
        try:
            from cryptography.hazmat.primitives.ciphers.aead import AESGCM
            from cryptography.exceptions import InvalidTag
        except ImportError:
            raise ImportError("Install: pip install cryptography")

        with open(self._path, "rb") as fh:
            raw = fh.read()

        salt       = raw[:_SALT_LEN]
        nonce      = raw[_SALT_LEN: _SALT_LEN + _NONCE_LEN]
        ciphertext = raw[_SALT_LEN + _NONCE_LEN:]

        key = _derive_key(passphrase, salt)
        try:
            plaintext = AESGCM(key).decrypt(nonce, ciphertext, None)
        except InvalidTag as exc:
            raise ValueError("Wrong passphrase or corrupted credentials file") from exc

        return json.loads(plaintext.decode())

    # ------------------------------------------------------------------
    def write_engine_credentials(
        self,
        passphrase: str,
        dest: str = "/tmp/binance_testnet_config.json",
    ) -> None:
        """Decrypt and write plaintext credentials for the C++ engine.

        The output file is created with mode 0600 (owner read-only).
        Delete it after the engine exits.
        """
        creds = self.load(passphrase)
        dest_path = pathlib.Path(dest)
        with open(dest_path, "w") as fh:
            json.dump(creds, fh, indent=2)
        os.chmod(dest_path, stat.S_IRUSR | stat.S_IWUSR)
        print(f"[KeyManager] Engine credentials written to {dest_path}")

    # ------------------------------------------------------------------
    def write_watchdog_credentials(
        self,
        passphrase: str,
        dest: str = "/tmp/watchdog_credentials.json",
    ) -> None:
        """Write watchdog credentials (may be same or different key pair)."""
        self.write_engine_credentials(passphrase, dest)

    # ------------------------------------------------------------------
    def exists(self) -> bool:
        return self._path.exists()
