#!/usr/bin/env bash
# build.sh — run this from WSL2 inside /mnt/c/ArbitrageTradingBot/
#
# Usage:
#   ./build.sh          — build (configure once, then incremental builds)
#   ./build.sh clean    — wipe build directory and reconfigure from scratch
#   ./build.sh san      — build the sanitized target (ASan + UBSan)
#   ./build.sh run      — build and run the validation binary
#   ./build.sh clean run — clean, rebuild, and run

set -euo pipefail

readonly projectRoot="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
readonly buildDirectory="${projectRoot}/build"
readonly validationBinary="${buildDirectory}/engine_harness_validation"
readonly sanitizedBinary="${buildDirectory}/engine_harness_sanitized"

cleanBuildDirectory() {
    echo "--- Removing build directory ---"
    rm -rf "${buildDirectory}"
}

configureBuildSystem() {
    if [[ ! -f "${buildDirectory}/CMakeCache.txt" ]]; then
        echo "--- Configuring (first time or after clean) ---"
        cmake -B "${buildDirectory}" -DCMAKE_BUILD_TYPE=Release "${projectRoot}"
    fi
}

buildAllTargets() {
    echo "--- Building ---"
    cmake --build "${buildDirectory}" --parallel "$(nproc)"
}

buildSanitizedTarget() {
    echo "--- Building sanitized target ---"
    cmake --build "${buildDirectory}" --target engine_harness_sanitized --parallel "$(nproc)"
}

runValidationBinary() {
    echo "--- Running harness validation ---"
    "${validationBinary}"
}

# --- Parse arguments ---
shouldClean=false
shouldRunSanitized=false
shouldRun=false

for argument in "$@"; do
    case "${argument}" in
        clean) shouldClean=true ;;
        san)   shouldRunSanitized=true ;;
        run)   shouldRun=true ;;
    esac
done

[[ "${shouldClean}" == true ]] && cleanBuildDirectory
configureBuildSystem

if [[ "${shouldRunSanitized}" == true ]]; then
    buildSanitizedTarget
    echo "--- Running sanitized binary ---"
    "${sanitizedBinary}"
else
    buildAllTargets
    [[ "${shouldRun}" == true ]] && runValidationBinary
fi

echo "--- Done ---"
