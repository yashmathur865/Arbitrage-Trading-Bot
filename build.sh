#!/usr/bin/env bash
# build.sh — run from WSL2 inside /mnt/c/ArbitrageTradingBot/
#
# Usage:
#   ./build.sh          — incremental build
#   ./build.sh clean    — wipe build directory and reconfigure from scratch
#   ./build.sh test     — build and run all GTest tests via ctest
#   ./build.sh san      — build and run the sanitized test target (ASan + UBSan)
#   ./build.sh clean test — clean rebuild then run tests

set -euo pipefail

readonly projectRoot="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
readonly buildDirectory="${projectRoot}/build"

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

runAllTests() {
    echo "--- Running tests ---"
    ctest --test-dir "${buildDirectory}" \
          --output-on-failure \
          --parallel "$(nproc)"
}

runSanitizedTests() {
    echo "--- Building sanitized target ---"
    cmake --build "${buildDirectory}" \
          --target engine_tests_sanitized \
          --parallel "$(nproc)"
    echo "--- Running sanitized tests ---"
    ctest --test-dir "${buildDirectory}" \
          --output-on-failure \
          --tests-regex "_sanitized$"
}

# --- Parse arguments ---
shouldClean=false
shouldTest=false
shouldSan=false

for argument in "$@"; do
    case "${argument}" in
        clean) shouldClean=true ;;
        test)  shouldTest=true  ;;
        san)   shouldSan=true   ;;
    esac
done

[[ "${shouldClean}" == true ]] && cleanBuildDirectory
configureBuildSystem
buildAllTargets

if   [[ "${shouldSan}"  == true ]]; then runSanitizedTests
elif [[ "${shouldTest}" == true ]]; then runAllTests
fi

echo "--- Done ---"
