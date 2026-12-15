# Draw a design with text only

You draw boxes and arrows in draw.io, type what each one is, and Circus writes
the SystemVerilog interfaces, module skeletons, top module and testbench. You
fill in the modules, and one command simulates the design and opens the run on
your diagram. No shape needs Edit Data.

You need `circus`, `slang` and Verilator 5 on `PATH` (see Build in the
top-level README). The finished design is `examples/pipe`.

## 1. The manifest

Make an empty directory with a `diagrams` directory in it, and write
`circus.toml`. `rtl/` does not exist yet; Circus writes it.

```toml
[design]
sources = ["rtl/*.sv"]
top = "pipe"

[diagrams]
paths = ["diagrams/*.drawio"]
```

## 2. The page

In draw.io, make `diagrams/pipe.drawio` and **rename the page to `pipe`**: the
page's name is the module it describes. Then draw this, with any shapes:

| Draw | Text |
| --- | --- |
| Box | `module producer` |
| Box | `module filter`, and on the next line `Passes even bytes` |
| Box | `module consumer` |
| Box | `output logic [15:0] total` |
| Box | `interface stream`, then one line each: `out valid`, `in ready`, `out logic [7:0] data` |
| Arrow from producer to filter | `stream out -> in` |
| Arrow from filter to consumer | `stream out -> in` |
| Arrow from consumer to the output | none |

Glue both ends of each arrow: the box turns blue when the end is on it.

### Boxes

The first line says what a box is. A box whose text starts with none of these
words is a note.

| First line | Means |
| --- | --- |
| `module NAME` | One instance of module NAME, called `u_NAME` |
| `module NAME INSTANCE` | The same, with your instance name. Needed when a module is drawn twice. |
| `sync NAME` | A module that synchronizes a signal between clocks |
| `interface NAME` | An interface type. Its signals follow, one per line. |
| `input logic [7:0] NAME`, `output NAME` | A port of the page's module. Without a range it is 1 bit. |
| `omit NAMES` | RTL names you leave out on purpose. The reason follows on the next line. |

Lines after the first on a `module` box are yours to describe it with.

### Interface lines

| Line | Means |
| --- | --- |
| `out logic [7:0] data` | A signal driven by the block the arrow starts at |
| `in ready` | A signal driven by the block the arrow points to |
| `clock clk` | The interface's clock. Default: `clk`. |
| `reset rst_n` | The interface's reset. Default: `rst_n`. It is active low when its name ends in `_n`, `rstn` or `resetn`, and active high otherwise. |

`logic` may be left out, `a, b` declares two signals, and `//` starts a
comment. A range is numbers and ends at 0: parameters are not read.

### SystemVerilog interfaces

An interface type may live in a SystemVerilog file in `[design] sources`
instead of an `interface` box on the page (`examples/pipe` keeps `stream` in
`rtl/stream.sv` with no `interface` box on `diagrams/pipe.drawio`). Circus
reads every `interface ... endinterface` in the design's sources that fits
this subset:

```systemverilog
interface stream (input logic clk, input logic rst_n);
  logic valid;
  logic ready;
  logic [7:0] data;
  modport initiator (input clk, rst_n, output valid, input ready, output data);
  modport target (input clk, rst_n, input valid, output ready, input data);
endinterface
```

- Header ports: either no ports (clock `clk`, reset `rst_n`) or two inputs
  (`input logic|wire|bit NAME`, clock first and reset second). Reset polarity
  comes from the reset name (`_n`, `rstn` or `resetn` is active low).
- Signals: `logic`, `wire` or `bit`, optional numeric `[msb:0]` range, one or
  more comma-separated names per line. Role is `valid` or `ready` by name,
  else `data`. `//` and `/* */` comments are accepted.
- Modports: exactly two. The first modport is the initiator side (where an
  arrow starts), and its names may be anything (`source`/`sink`,
  `manager`/`subordinate`); `scaffold` uses them in module ports. Each modport
  lists every signal once, with complementary directions, plus clock and reset
  as inputs.
- Interfaces outside this subset (parameters, procedural logic, clocking
  blocks, arrays, other modport counts) are skipped unless a diagram names one,
  in which case Circus reports the file and the reason it is outside the
  subset.
- Stating the same interface identically in a `.sv` file and on a text page or
  TOML file is fine; stating it two ways is an error naming both places.
  `scaffold` does not write a `.sv` file for an interface already defined in a
  design source file.

### Arrows

An arrow points the way values flow. Its text says what it carries:

| Text | Means |
| --- | --- |
| `stream` | An interface. The port is called `stream` on both blocks. |
| `stream bytes` | The port is called `bytes` on both blocks. |
| `stream out -> in` | The port is called `out` where the arrow starts and `in` where it ends. |
| `logic [3:0] level` | A wire, with port names written the same way |
| none, or a name | On an `input` or `output` box. The block's port has the box's name, or the name you write. |

An interface joins two blocks. A wire may go from one block to several.

Every module gets the clock and reset. The interface carries them, so the page
does not draw them.

## 3. Write the SystemVerilog

```sh
circus scaffold circus.toml --diagram pipe --out rtl
```

Expected output, exit status 0:

```text
rtl/stream.sv
rtl/consumer.sv
rtl/filter.sv
rtl/producer.sv
rtl/pipe.sv
rtl/tb_pipe.sv
```

`rtl/filter.sv` has its ports and an empty body:

```systemverilog
module filter (
  input  logic clk,
  input  logic rst_n,
  stream.initiator out,
  stream.target in
);

endmodule
```

The files are yours now. `scaffold` never overwrites a file.

## 4. Fill in the modules and run

Write the bodies and the testbench's checks (`examples/pipe/rtl` has both).
Then:

```sh
circus run circus.toml --open
```

Circus builds `tb_pipe` with Verilator, runs it, and opens the run on the
diagram. Expected output, exit status 0:

```text
building tb_pipe with Verilator
running tb_pipe
- rtl/tb_pipe.sv:31: Verilog $finish
waveform: ./tb_pipe.vcd
view: ./build/run/view.html
```

When the testbench ends with `$fatal`, the page is still written, so you can
trace the failure, and the exit status is 1. A testbench that only prints
`FAIL` exits 0: Circus does not read its messages.

After an edit, run the same command again.

### A testbench somewhere else

`circus run` simulates `tb_<top>` from the design's sources. Name another
testbench, or files only it needs, in the manifest:

```toml
[run]
bench = "tb_soc"
sources = ["tb/*.sv"]
```

Verilator reads the files in the order the globs are listed, so list a package
before the files that use it. The testbench runs in the manifest's directory.

## 5. Keep the diagram honest

```sh
circus check circus.toml
```

It reports where the RTL has left the diagram: a missing connection, a swapped
interface, a signal of another width. Change the diagram or the RTL yourself;
Circus changes neither.

## Limits

- A text page is a system page. For a register level page, use shape data
  ([authoring.md](authoring.md)).
- A page uses text or shape data, not both. One Circus data key on the page,
  and its text is only a label.
- An interface joins two modules on the page. The page's own module has plain
  `input` and `output` wires.
