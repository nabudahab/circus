# Screenshots

The view page of minisoc over the real engine, at 1600×940, each in a light
and a dark version. `viewer/test/screenshots.py` writes them (see
`viewer/README.md`).

- `minisoc-system-midrun-{light,dark}.png`: the system page of the clean run at its busiest cycle, changed wires lit, values on blocks and wires.
- `minisoc-datapath-trace-{light,dark}.png`: alu-op, a trace from `gpio_out` in progress on the core datapath, at `wb_data`.
- `minisoc-source-reset-{light,dark}.png`: reset-polarity, the trace's last step `idex_op` with its source line marked as the reset branch.
- `minisoc-findings-swapped-bundle-{light,dark}.png`: swapped-bundle, the `unconnected` finding on `e_xbar_gpio` clicked and its edge highlighted.
