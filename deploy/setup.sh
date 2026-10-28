#!/usr/bin/env bash
# deploy/setup.sh — one-time setup for the Arbitrage Engine Python stack.
#
# Run as the system user that will own the engine process:
#   sudo -u arbitrage bash deploy/setup.sh
#
# What this does:
#   1. Creates a Python venv at deploy/venv/
#   2. Installs Python dependencies from python/requirements.txt
#   3. Creates ~/.arbitrage/ for encrypted credentials
#   4. Creates /tmp alert/heartbeat files with correct permissions
#   5. Copies systemd service files (optional — pass --install-services)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(dirname "$SCRIPT_DIR")"
REQUIREMENTS="$PROJECT_ROOT/python/requirements.txt"

# ---------------------------------------------------------------------------
# Python venv MUST live in the WSL2 Linux filesystem, NOT on /mnt/c/.
# NTFS mounts (/mnt/c/) don't support the symlinks/permissions venv needs.
# Default: ~/arbitrage_venv  (in your Linux home directory)
# ---------------------------------------------------------------------------
VENV_DIR="${ARBITRAGE_VENV:-$HOME/arbitrage_venv}"

log() { echo "[setup] $*"; }

# ---------------------------------------------------------------------------
# 1. Python venv (in Linux filesystem, not /mnt/c/)
# ---------------------------------------------------------------------------
log "Creating Python venv at $VENV_DIR …"

# Ensure python3-venv is installed.
if ! python3 -m venv --help &>/dev/null 2>&1 || \
   ! python3 -c "import ensurepip" &>/dev/null 2>&1; then
    log "python3-venv not found — installing …"
    sudo apt-get install -y python3-venv python3-pip
fi

python3 -m venv "$VENV_DIR"
"$VENV_DIR/bin/pip" install --upgrade pip --quiet
"$VENV_DIR/bin/pip" install -r "$REQUIREMENTS" --quiet
log "Python dependencies installed into $VENV_DIR"

# ---------------------------------------------------------------------------
# 2. Credential directory
# ---------------------------------------------------------------------------
CRED_DIR="$HOME/.arbitrage"
mkdir -p "$CRED_DIR"
chmod 700 "$CRED_DIR"
log "Credential directory: $CRED_DIR"

# ---------------------------------------------------------------------------
# 3. Pre-create /tmp IPC files with correct permissions
# ---------------------------------------------------------------------------
for fname in \
    arbitrage_heartbeat.bin \
    arbitrage_aborted_alert.bin \
    arbitrage_engine_config.json \
    arbitrage_telemetry.json
do
    touch "/tmp/$fname"
    chmod 644 "/tmp/$fname"
done
log "/tmp IPC files created."

# ---------------------------------------------------------------------------
# 4. Build the C++ engine (if cmake + make are available)
# ---------------------------------------------------------------------------
if command -v cmake &>/dev/null && command -v make &>/dev/null; then
    log "Building C++ engine …"
    mkdir -p "$PROJECT_ROOT/build"
    (cd "$PROJECT_ROOT/build" && \
        cmake .. -DCMAKE_BUILD_TYPE=Release -DCMAKE_VERBOSE_MAKEFILE=OFF > /dev/null && \
        make live_validation -j"$(nproc)" > /dev/null)
    log "C++ engine built: $PROJECT_ROOT/build/live_validation"
else
    log "cmake/make not found — skipping C++ build"
fi

# ---------------------------------------------------------------------------
# 5. Optional: install systemd services
# ---------------------------------------------------------------------------
if [[ "${1:-}" == "--install-services" ]]; then
    SYSTEMD_DIR="/etc/systemd/system"
    if [[ -d "$SYSTEMD_DIR" ]]; then
        sudo cp "$SCRIPT_DIR/engine.service"    "$SYSTEMD_DIR/arbitrage-engine.service"
        sudo cp "$SCRIPT_DIR/dashboard.service" "$SYSTEMD_DIR/arbitrage-dashboard.service"
        sudo systemctl daemon-reload
        sudo systemctl enable arbitrage-engine.service arbitrage-dashboard.service
        log "systemd services installed and enabled."
        log "Start with: sudo systemctl start arbitrage-engine arbitrage-dashboard"
    fi
fi

# ---------------------------------------------------------------------------
log ""
log "Setup complete!  Next steps:"
log "  1. Store your API credentials:"
log "       $VENV_DIR/bin/python python/config/config_builder.py --store-credentials"
log "  2. Start the watchdog:"
log "       $VENV_DIR/bin/python python/watchdog/engine_watchdog.py"
log "  3. Open the dashboard:"
log "       $VENV_DIR/bin/streamlit run python/dashboard/streamlit_app.py"
log "     → http://localhost:8501"
log ""
log "  Venv is at: $VENV_DIR"
log "  Add to your shell: export ARBITRAGE_VENV=$VENV_DIR"
