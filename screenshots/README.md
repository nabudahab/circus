# Screenshots

The view page of minisoc and spectrum-soc over the real engine, at 1600×940, each in a light
and a dark version. `viewer/test/screenshots.py` writes them (see
`viewer/README.md`).

The system pages are fitted to the window. The datapath pages are shown at
1:1, scrolled to the trace's last step: fitted, they are at 62% (minisoc) and
55% (spectrum-soc), where a value is about 6 pixels tall. Press `1` in the
view for 1:1 and `0` to fit.

- `minisoc-system-midrun-{light,dark}.png`: the system page of the clean run at its busiest cycle, changed wires lit, values on blocks and wires.
- `minisoc-datapath-trace-{light,dark}.png`: alu-op, a trace from `gpio_out` in progress on the core datapath, at `wb_data`.
- `minisoc-source-reset-{light,dark}.png`: reset-polarity, the trace's last step `idex_op` with its source line marked as the reset branch.
- `minisoc-findings-swapped-bundle-{light,dark}.png`: swapped-bundle, the `unconnected` finding on `e_xbar_gpio` clicked and its edge highlighted.
- `spectrum-soc-system-midrun-{light,dark}.png`: the spectrum-soc system page of the clean run, values on blocks and wires.
- `spectrum-soc-datapath-trace-{light,dark}.png`: forward-ex-disconnected, the trace from `gpio_out` ending at the forwarding mux `fwd_a` (`rtl/core.sv:147`) on the core datapath.
- `spectrum-soc-source-reset-{light,dark}.png`: ex-reset-polarity, the trace's last step at `u_ex.n_rst`, the source panel on the `u_ex` instance whose reset is wired `!rst_n`.
- `spectrum-soc-findings-cdc-bridge-bypassed-{light,dark}.png`: cdc-bridge-bypassed, the `unbound` finding on the bridge clicked, with the undrawn bundles listed.
