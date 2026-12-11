# Spectrum components used by this example

These files are unmodified copies of components from Spectrum, a library of
parameterized synthesizable SystemVerilog components by nabudahab. They were
copied on 2026-12-10 from the Spectrum working tree (the repository's only
commit, `b889d99`, predates them, so no commit identifies them). The SHA-256
prefix identifies each copied file's content.

Each component keeps its Spectrum path, its `component.toml` manifest and the
files under its `rtl/` directory. Benches, checks and guides are not copied;
`storage/register_file/component.toml` names a `tb` include directory that is
therefore absent. Dependencies follow the manifests: the ALU needs
`arithmetic/common`; the CDC bridge needs `clocking/synchronizer`.

| Copied file | Spectrum path | SHA-256 (first 12) |
| --- | --- | --- |
| `arithmetic/alu/component.toml` | `spectrum/arithmetic/alu/component.toml` | `eb025fcba445` |
| `arithmetic/alu/rtl/alu_ops_pkg.sv` | `spectrum/arithmetic/alu/rtl/alu_ops_pkg.sv` | `171a1e1cbb20` |
| `arithmetic/alu/rtl/alu.sv` | `spectrum/arithmetic/alu/rtl/alu.sv` | `466cc80c7388` |
| `arithmetic/common/component.toml` | `spectrum/arithmetic/common/component.toml` | `f12edaf1b6e6` |
| `arithmetic/common/rtl/arithmetic_stage_control.sv` | `spectrum/arithmetic/common/rtl/arithmetic_stage_control.sv` | `230c8d0da485` |
| `buffers/pipeline_register/component.toml` | `spectrum/buffers/pipeline_register/component.toml` | `503ca5fd7f67` |
| `buffers/pipeline_register/rtl/pipeline_register.sv` | `spectrum/buffers/pipeline_register/rtl/pipeline_register.sv` | `22b0edec0927` |
| `clocking/cdc_bridge/component.toml` | `spectrum/clocking/cdc_bridge/component.toml` | `cca382d972b8` |
| `clocking/cdc_bridge/rtl/cdc_bridge.sv` | `spectrum/clocking/cdc_bridge/rtl/cdc_bridge.sv` | `dc16cede69d7` |
| `clocking/reset_synchronizer/component.toml` | `spectrum/clocking/reset_synchronizer/component.toml` | `a7b600c358f5` |
| `clocking/reset_synchronizer/rtl/reset_synchronizer.sv` | `spectrum/clocking/reset_synchronizer/rtl/reset_synchronizer.sv` | `85941da8d8b7` |
| `clocking/synchronizer/component.toml` | `spectrum/clocking/synchronizer/component.toml` | `72f2b0818acf` |
| `clocking/synchronizer/rtl/synchronizer.sv` | `spectrum/clocking/synchronizer/rtl/synchronizer.sv` | `6ea31f4807aa` |
| `interconnect/address_decoder/component.toml` | `spectrum/interconnect/address_decoder/component.toml` | `d67daf88cb6c` |
| `interconnect/address_decoder/rtl/address_decoder.sv` | `spectrum/interconnect/address_decoder/rtl/address_decoder.sv` | `2cf109dfad63` |
| `microarchitecture/forwarding/component.toml` | `spectrum/microarchitecture/forwarding/component.toml` | `490d714d9bb1` |
| `microarchitecture/forwarding/rtl/forwarding.sv` | `spectrum/microarchitecture/forwarding/rtl/forwarding.sv` | `e2c89aeedf7d` |
| `microarchitecture/hazard_detection/component.toml` | `spectrum/microarchitecture/hazard_detection/component.toml` | `af34eda43754` |
| `microarchitecture/hazard_detection/rtl/hazard_detection.sv` | `spectrum/microarchitecture/hazard_detection/rtl/hazard_detection.sv` | `9f1dcfd545bb` |
| `storage/ram/component.toml` | `spectrum/storage/ram/component.toml` | `5a39580652f9` |
| `storage/ram/rtl/ram.sv` | `spectrum/storage/ram/rtl/ram.sv` | `5f7f219d223e` |
| `storage/register_file/component.toml` | `spectrum/storage/register_file/component.toml` | `1a498f2fe48d` |
| `storage/register_file/rtl/register_file_if.vh` | `spectrum/storage/register_file/rtl/register_file_if.vh` | `45fd2bd630d3` |
| `storage/register_file/rtl/register_file.sv` | `spectrum/storage/register_file/rtl/register_file.sv` | `cb56d4d22e4d` |
| `storage/rom/component.toml` | `spectrum/storage/rom/component.toml` | `de0bb379e3f4` |
| `storage/rom/rtl/rom.sv` | `spectrum/storage/rom/rtl/rom.sv` | `224e65f3c40d` |

## Terms

Spectrum has no licence file of its own. Its components are extracted from
[Prism](https://github.com/nabudahab/Prism-Legacy) (each component guide names
the Prism source file at commit `51132ece0645530d440d3ba3b305da474a542a2d`),
which is distributed under the Apache License 2.0. That licence is copied
beside these files as [LICENSE-Prism-Apache-2.0](LICENSE-Prism-Apache-2.0)
and applies to the derived components. Spectrum's README credits Ellis
Selznick with co-designing Prism's original Base pipeline, including
forwarding and hazard detection.
