#!/usr/bin/env bash
# Simulate minisoc with Icarus Verilog.
#
#   ./run.sh             simulate the design in rtl/, write run.vcd here
#   ./run.sh bug NAME    copy the example to build/bug-NAME/, apply
#                        bugs/NAME.patch there, simulate it, and write
#                        build/bug-NAME/run.vcd
#
# Exits 0 when the testbench prints PASS and 1 when it prints FAIL.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"

# simulate DIR: compile DIR/rtl and the testbench, run it in DIR.
simulate() {
  local dir="$1"
  iverilog -g2012 -o "$dir/sim.vvp" "$dir"/rtl/*.sv "$dir/tb/tb_soc.sv"
  (cd "$dir" && vvp -n sim.vvp) | tee "$dir/sim.log"
  rm -f "$dir/sim.vvp"
  grep -qx PASS "$dir/sim.log"
}

case "${1:-}" in
  "")
    simulate "$here"
    ;;
  bug)
    name="${2:?usage: ./run.sh bug NAME (one of: $(cd "$here/bugs" && ls *.patch | sed 's/\.patch$//' | tr '\n' ' '))}"
    patch_file="$here/bugs/$name.patch"
    [ -f "$patch_file" ] || { echo "no such bug: $patch_file" >&2; exit 2; }
    # Apply the patch outside any Git work tree, so git apply reads its
    # paths relative to the copy.
    tmp="$(mktemp -d)"
    trap 'rm -rf "$tmp"' EXIT
    cp -r "$here/circus.toml" "$here/rtl" "$here/tb" "$here/diagrams" "$tmp/"
    (cd "$tmp" && git apply "$patch_file")
    out="$here/build/bug-$name"
    rm -rf "$out"
    mkdir -p "$here/build"
    cp -r "$tmp" "$out"
    echo "bug $name applied in build/bug-$name"
    simulate "$out"
    ;;
  *)
    echo "usage: ./run.sh [bug NAME]" >&2
    exit 2
    ;;
esac
