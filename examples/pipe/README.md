# pipe: a design drawn with text only

Three modules pass a byte stream: `producer` counts, `filter` drops odd bytes
and `consumer` adds up the rest. `diagrams/pipe.drawio` holds no shape data;
`circus scaffold` wrote `rtl/` from its text, and the module bodies and the
testbench's check were then filled in. [docs/text-pages.md](../../docs/text-pages.md)
walks through it.

```sh
cd examples/pipe
circus check circus.toml        # 0 findings on 1 page
circus run circus.toml --open   # simulates tb_pipe and opens the run
```

To see a failure, change `!in.data[0]` to `in.data[0]` in `rtl/filter.sv` and
run again. The testbench stops at an odd total, `circus run` exits 1, and the
page shows the wrong `total` to trace back.
