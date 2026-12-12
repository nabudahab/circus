#!/usr/bin/env bash
# Builds the view and the CLI, simulates an example and writes one view page
# per run into OUT_DIR:
#
#   viewer/test/pages.sh OUT_DIR [--example minisoc|spectrum-soc] [--no-build]
#
# minisoc writes clean.html, one page per bug in BUGS (default: alu-op
# reset-polarity swapped-bundle) and edges.html, the small design in
# viewer/test/fixtures/edges with its recorded waveform. spectrum-soc writes clean.html and one page
# per bug in BUGS (default: forward-ex-disconnected ex-reset-polarity
# cdc-bridge-bypassed).
# Needs what scripts/build-view.sh needs, plus Icarus Verilog (minisoc) or
# Verilator (spectrum-soc).
set -euo pipefail
cd "$(dirname "$0")/../.."
root="$PWD"

out="${1:?usage: viewer/test/pages.sh OUT_DIR [--example minisoc|spectrum-soc] [--no-build]}"
shift
example=minisoc
build=1
while [ $# -gt 0 ]; do
  case "$1" in
    --example) example="${2:?--example needs a name}"; shift 2 ;;
    --no-build) build=0; shift ;;
    *) echo "pages.sh: unknown option $1" >&2; exit 2 ;;
  esac
done
mkdir -p "$out"
out="$(cd "$out" && pwd)"

if [ "$build" = 1 ]; then
  scripts/build-view.sh
  cargo build -q -p circus-cli
fi
circus="$root/target/debug/circus"

case "$example" in
  minisoc)
    dir="$root/examples/minisoc"
    (cd "$dir" && ./run.sh > /dev/null)
    "$circus" view "$dir/circus.toml" --wave "$dir/run.vcd" --out "$out/clean.html"
    for bug in ${BUGS:-alu-op reset-polarity swapped-bundle}; do
      # A bug's testbench prints FAIL and run.sh exits 1; the run is still written.
      (cd "$dir" && ./run.sh bug "$bug" > /dev/null) || true
      [ -f "$dir/build/bug-$bug/run.vcd" ] || { echo "pages.sh: bug $bug wrote no run.vcd" >&2; exit 1; }
      "$circus" view "$dir/build/bug-$bug/circus.toml" --wave "$dir/build/bug-$bug/run.vcd" --out "$out/$bug.html"
    done
    edges="$root/viewer/test/fixtures/edges"
    "$circus" view "$edges/circus.toml" --wave "$edges/run.vcd" --out "$out/edges.html"
    ;;
  spectrum-soc)
    dir="$root/examples/spectrum-soc"
    (cd "$dir" && ./run.sh > /dev/null)
    "$circus" view "$dir/circus.toml" --wave "$dir/out/clean/tb_soc.vcd" --out "$out/clean.html"
    for bug in ${BUGS:-forward-ex-disconnected ex-reset-polarity cdc-bridge-bypassed}; do
      # run.sh keeps the patched copy in out/BUG/; the view shows its source.
      # A bug's bench prints FAIL and run.sh exits 1; the run is still written.
      (cd "$dir" && ./run.sh bug "$bug" > /dev/null) || true
      [ -f "$dir/out/$bug/tb_soc.vcd" ] || { echo "pages.sh: bug $bug wrote no tb_soc.vcd" >&2; exit 1; }
      "$circus" view "$dir/out/$bug/circus.toml" --wave "$dir/out/$bug/tb_soc.vcd" --out "$out/$bug.html"
    done
    ;;
  *)
    echo "pages.sh: unknown example $example; examples are minisoc and spectrum-soc" >&2
    exit 2
    ;;
esac
ls "$out"/*.html
