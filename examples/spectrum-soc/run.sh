#!/usr/bin/env bash
# Build and run tb_soc with Verilator, writing a VCD and an FST waveform.
#   ./run.sh              clean design        -> out/clean/
#   ./run.sh bug <name>   bugs/<name>.patch applied to a temporary copy -> out/<name>/
# Exits 0 when the bench prints PASS, 1 when it prints FAIL.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
src=$here
name=clean

if [ "${1:-}" = bug ]; then
    name=${2:?usage: run.sh bug <name>}
    patch=$here/bugs/$name.patch
    if [ ! -f "$patch" ]; then
        echo "unknown bug '$name'; choose one of:" $(cd "$here/bugs" && ls *.patch | sed 's/\.patch$//') >&2
        exit 2
    fi
    src=$(mktemp -d)
    trap 'rm -rf "$src"' EXIT
    cp -r "$here/rtl" "$here/tb" "$src/"
    (cd "$src" && git apply "$patch")
elif [ $# -gt 0 ]; then
    echo "usage: run.sh [bug <name>]" >&2
    exit 2
fi

out=$here/out/$name
rm -rf "$out"
mkdir -p "$out"

spectrum=$src/rtl/spectrum
sources=(
    "$spectrum/arithmetic/alu/rtl/alu_ops_pkg.sv"
    "$spectrum/arithmetic/common/rtl/arithmetic_stage_control.sv"
    "$spectrum/arithmetic/alu/rtl/alu.sv"
    "$spectrum/storage/register_file/rtl/register_file.sv"
    "$spectrum/storage/rom/rtl/rom.sv"
    "$spectrum/storage/ram/rtl/ram.sv"
    "$spectrum/buffers/pipeline_register/rtl/pipeline_register.sv"
    "$spectrum/microarchitecture/forwarding/rtl/forwarding.sv"
    "$spectrum/microarchitecture/hazard_detection/rtl/hazard_detection.sv"
    "$spectrum/interconnect/address_decoder/rtl/address_decoder.sv"
    "$spectrum/clocking/synchronizer/rtl/synchronizer.sv"
    "$spectrum/clocking/cdc_bridge/rtl/cdc_bridge.sv"
    "$spectrum/clocking/reset_synchronizer/rtl/reset_synchronizer.sv"
    "$src/rtl/core.sv"
    "$src/rtl/dbus.sv"
    "$src/rtl/gpio.sv"
    "$src/rtl/soc.sv"
    "$src/tb/tb_soc.sv"
)

for format in vcd fst; do
    trace=--trace
    [ $format = fst ] && trace=--trace-fst
    verilator --binary --timing --timescale 1ns/1ps $trace --top-module tb_soc \
        -Wno-PINCONNECTEMPTY -Wno-TIMESCALEMOD \
        -I"$spectrum/storage/register_file/rtl" \
        -DPROGRAM_HEX="\"$src/tb/program.hex\"" \
        -Mdir "$out/obj_$format" -o tb_soc "${sources[@]}" > "$out/build_$format.log" 2>&1 \
        || { cat "$out/build_$format.log" >&2; exit 2; }
done

"$out/obj_fst/tb_soc" +wave="$out/tb_soc.fst" > /dev/null
"$out/obj_vcd/tb_soc" +wave="$out/tb_soc.vcd" | tee "$out/sim.log"
echo "waveforms: $out/tb_soc.vcd $out/tb_soc.fst"
grep -q '^PASS' "$out/sim.log"
