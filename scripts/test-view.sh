#!/usr/bin/env bash
# Tests the view page end to end: builds the view and the CLI, simulates
# minisoc and spectrum-soc clean and with their bugs, writes the pages to a
# temporary directory and drives them in headless Chrome (viewer/test/e2e.py).
#   scripts/test-view.sh
# Needs what viewer/test/pages.sh needs, plus Playwright for Python and Chrome.
# Set PYTHON to the interpreter that has Playwright (default: python3) and
# CIRCUS_CHROME_CHANNEL="" to use Playwright's own Chromium.
set -euo pipefail
cd "$(dirname "$0")/.."
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
status=0
viewer/test/pages.sh "$out/minisoc" > /dev/null
"${PYTHON:-python3}" viewer/test/e2e.py "$out/minisoc" || status=1
viewer/test/pages.sh "$out/spectrum-soc" --example spectrum-soc --no-build > /dev/null
"${PYTHON:-python3}" viewer/test/e2e.py "$out/spectrum-soc" --example spectrum-soc || status=1
exit $status
