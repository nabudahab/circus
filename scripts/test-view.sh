#!/usr/bin/env bash
# Tests the view page end to end: builds the view and the CLI, simulates
# minisoc clean and with its bugs, writes the pages to a temporary directory
# and drives them in headless Chrome (viewer/test/e2e.py).
#   scripts/test-view.sh
# Needs what viewer/test/pages.sh needs, plus Playwright for Python and Google
# Chrome. Set PYTHON to the interpreter that has Playwright (default: python3).
set -euo pipefail
cd "$(dirname "$0")/.."
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
viewer/test/pages.sh "$out" > /dev/null
"${PYTHON:-python3}" viewer/test/e2e.py "$out"
