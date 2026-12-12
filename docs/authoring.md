# Draw a diagram and check it

You draw a register level diagram of a small module, bind it to the RTL, and
`circus check` confirms that the diagram and the RTL agree. Then you see what
a misspelled data key and a wrong binding look like.

You need `circus` and `slang` on `PATH` (see Build in the top-level
README). draw.io is optional: the diagram below is a plain `.drawio` file,
and each step says what to do in draw.io to draw the same thing.

## 1. The RTL and the manifest

Make an empty directory and work in it:

```sh
mkdir circus-counter && cd circus-counter
mkdir rtl diagrams
```

`rtl/counter.sv`:

```systemverilog
// A 4-bit counter that counts while en is high.
module counter (
    input  logic       clk,
    input  logic       rst_n,
    input  logic       en,
    output logic [3:0] count
);
    logic [3:0] count_q;
    logic [3:0] count_next;

    assign count_next = en ? count_q + 4'd1 : count_q;
    assign count = count_q;

    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) count_q <= 4'd0;
        else        count_q <= count_next;
endmodule
```

`circus.toml`, the manifest. Paths in it are relative to its directory:

```toml
[design]
sources = ["rtl/*.sv"]
top = "counter"

[diagrams]
paths = ["diagrams/*.drawio"]
```

## 2. The page

A diagram is one page of a `.drawio` file. The page's data names the module
it describes and its level:

| Page data | Value | Meaning |
| --- | --- | --- |
| `module` | `counter` | The module the page describes |
| `level` | `register` | Blocks stand for registers and logic, matched 1:1 with the RTL; `system` blocks stand for instances |

In draw.io: add a page named `datapath`; with nothing selected, Edit Data
(Ctrl+M) and add `module` and `level`.

## 3. Blocks, edges and an omission

Every block is a shape with `kind` and `rtl` data. `rtl` lists the names the
block binds, separated by spaces: module-local signals at register level, one
instance at system level. The legal kinds depend on the level:

| Level | Kinds |
| --- | --- |
| `system` | `module`, `port`, `sync`, `omit` |
| `register` | `reg`, `bar`, `mux`, `add`, `alu`, `logic`, `mem`, `port`, `sync`, `omit` |

The page has four blocks:

| Block | `kind` | `rtl` |
| --- | --- | --- |
| en | `port` | `en` |
| +1 when en | `logic` | `count_next` |
| count_q | `reg` | `count_q` |
| count | `port` | `count` |

An edge is a connector glued at both ends to blocks. Its `rtl` names the
source signal and the destination signal; leave it out when each block binds
one signal, as on `e_next` below. Such an edge always means that pair: if
the RTL does not connect it, `check` reports `unconnected`. At register level an edge holds when the
source reaches the destination within one clock cycle.

| Edge | From | To | `rtl` |
| --- | --- | --- | --- |
| `e_en` | en | +1 when en | `en count_next` |
| `e_next` | +1 when en | count_q | left out: `count_next count_q` |
| `e_fb` | count_q | +1 when en | `count_q count_next` |
| `e_out` | count_q | count | `count_q count` |

Every register and every path of the module must be drawn or omitted. The
clock and reset are not drawn, so an omission note of kind `omit` lists them
in `rtl` and says why in `reason`.

In draw.io: open the Circus library (File > Open Library,
`library/circus-shapes.xml` in this repository), drag one shape per block and
fill in `rtl` with Edit Data; draw each connector from the source block to the
target block so both ends are glued (the block outline turns blue).

`diagrams/counter.drawio`:

```xml
<mxfile>
  <diagram id="p1" name="datapath">
    <mxGraphModel>
      <root>
        <object id="0" label="" module="counter" level="register">
          <mxCell />
        </object>
        <mxCell id="1" parent="0" />
        <object id="en" label="en" kind="port" rtl="en">
          <mxCell style="shape=hexagon;perimeter=hexagonPerimeter2;fixedSize=1;size=10;whiteSpace=wrap;html=1;" vertex="1" parent="1">
            <mxGeometry x="40" y="80" width="100" height="40" as="geometry" />
          </mxCell>
        </object>
        <object id="next" label="+1 when en" kind="logic" rtl="count_next">
          <mxCell style="rounded=1;whiteSpace=wrap;html=1;" vertex="1" parent="1">
            <mxGeometry x="240" y="70" width="120" height="60" as="geometry" />
          </mxCell>
        </object>
        <object id="q" label="count_q" kind="reg" rtl="count_q">
          <mxCell style="rounded=0;whiteSpace=wrap;html=1;" vertex="1" parent="1">
            <mxGeometry x="460" y="60" width="60" height="80" as="geometry" />
          </mxCell>
        </object>
        <object id="out" label="count" kind="port" rtl="count">
          <mxCell style="shape=hexagon;perimeter=hexagonPerimeter2;fixedSize=1;size=10;whiteSpace=wrap;html=1;" vertex="1" parent="1">
            <mxGeometry x="620" y="80" width="100" height="40" as="geometry" />
          </mxCell>
        </object>
        <object id="n_clk" label="clk, rst_n" kind="omit" rtl="clk rst_n" reason="Clock and reset of count_q; the RTL states them.">
          <mxCell style="shape=note;size=14;whiteSpace=wrap;html=1;align=left;spacingLeft=6;" vertex="1" parent="1">
            <mxGeometry x="240" y="200" width="200" height="60" as="geometry" />
          </mxCell>
        </object>
        <object id="e_en" label="" rtl="en count_next">
          <mxCell edge="1" parent="1" source="en" target="next" style="edgeStyle=orthogonalEdgeStyle;html=1;endArrow=block;">
            <mxGeometry relative="1" as="geometry" />
          </mxCell>
        </object>
        <object id="e_next" label="">
          <mxCell edge="1" parent="1" source="next" target="q" style="edgeStyle=orthogonalEdgeStyle;html=1;endArrow=block;">
            <mxGeometry relative="1" as="geometry" />
          </mxCell>
        </object>
        <object id="e_fb" label="" rtl="count_q count_next">
          <mxCell edge="1" parent="1" source="q" target="next" style="edgeStyle=orthogonalEdgeStyle;html=1;endArrow=block;exitX=0.5;exitY=1;entryX=0.5;entryY=1;">
            <mxGeometry relative="1" as="geometry">
              <Array as="points">
                <mxPoint x="490" y="170" />
                <mxPoint x="300" y="170" />
              </Array>
            </mxGeometry>
          </mxCell>
        </object>
        <object id="e_out" label="" rtl="count_q count">
          <mxCell edge="1" parent="1" source="q" target="out" style="edgeStyle=orthogonalEdgeStyle;html=1;endArrow=block;">
            <mxGeometry relative="1" as="geometry" />
          </mxCell>
        </object>
      </root>
    </mxGraphModel>
  </diagram>
</mxfile>
```

## 4. Check

```sh
circus check circus.toml
```

Expected output, exit status 0:

```text
not checked (2):
  diagrams/counter.drawio#datapath: stage: no blocks of kind bar on this page
  diagrams/counter.drawio#datapath e_en: crossing: en is an input of the design top, so its launch clock is unknown; it is captured on clk with no block of kind sync
not applicable (1):
  diagrams/counter.drawio#datapath e_out: crossing: no register launches a value onto the edge and captures it within one cycle in the design; what is outside the design top is not compared
0 findings on 1 page
```

`not checked` lists checks that could not run; they are never counted as
passed. Here the `stage` rule has no pipeline bar (kind `bar`) to compare
with. `en` enters the design from outside, so Circus cannot say whether its
source runs on `clk`: check that yourself, or synchronize it. `not applicable`
lists edges a rule has nothing to compare on: `e_out` leaves the design. When
another module instantiates `counter`, that module's page compares the clocks
at its ports instead.

To see the page, write a view and open `view.html` in a browser:

```sh
circus view circus.toml --out view.html
```

## 5. A misspelled data key

Circus rejects data keys it does not know before it reads the RTL. Change
`rtl="count_next"` on the `next` block to `rlt="count_next"` and check again:

```sh
circus check circus.toml
```

Expected output, exit status 2:

```text
circus: diagrams/counter.drawio: page "datapath": cell "next" ("+1 when en"): unknown data key "rlt"; Circus reads kind, rtl, module and reason
```

Change it back.

## 6. A binding the RTL does not have

Change the `rtl` of `e_out` from `count_q count` to `count_next count`. The
edge leaves the block count_q, which binds `count_q`, not `count_next`.

```sh
circus check circus.toml
```

Expected output, exit status 1:

```text
diagrams/counter.drawio#datapath e_out: unbound: edge source count_next is not bound by the source block "count_q" (q)
not checked (2):
  diagrams/counter.drawio#datapath: stage: no blocks of kind bar on this page
  diagrams/counter.drawio#datapath e_en: crossing: en is an input of the design top, so its launch clock is unknown; it is captured on clk with no block of kind sync
1 finding on 1 page
```

The finding names the page, the edge's cell id and the rule. Fix the diagram
or the RTL, whichever is wrong; Circus never edits either. Change it back.
