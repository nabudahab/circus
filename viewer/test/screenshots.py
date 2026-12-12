"""Screenshots of the view page over the real engine, light and dark.

    python viewer/test/screenshots.py PAGES_DIR OUT_DIR [--example minisoc|spectrum-soc] [--viewport WxH]

PAGES_DIR holds the pages viewer/test/pages.sh writes for the same example.
Writes one PNG per scene and theme into OUT_DIR and exits non-zero when a
page logs an error. Scenes for minisoc:

  minisoc-system-midrun          the system page at its busiest cycle
  minisoc-datapath-trace         alu-op: a trace from gpio_out in progress on the datapath
  minisoc-source-reset           reset-polarity: the trace's last step in the reset branch
  minisoc-findings-swapped-bundle  swapped-bundle: a finding clicked, its edge highlighted

spectrum-soc, the same kinds of scene:

  spectrum-soc-system-midrun     the system page at its busiest cycle
  spectrum-soc-datapath-trace    forward-ex-disconnected: the trace from gpio_out at the forwarding mux
  spectrum-soc-source-reset      ex-reset-polarity: the trace's last step at u_ex's reset port
  spectrum-soc-findings-cdc-bridge-bypassed  cdc-bridge-bypassed: the unbound bridge finding clicked

The trace scenes end on a datapath page. A whole datapath page fits the window
at about 60%, where an 11-pixel value is about 6 pixels tall, so these scenes
show the page at 1:1, scrolled to the trace's last step. The others are fitted.
The trace walks use only the page's visible controls (e2e.py); the clean run
decides what to click. --viewport sets the window (default 1600x940, the size
of the tracked shots). Needs what e2e.py needs.
"""

import sys
from pathlib import Path

from playwright.sync_api import sync_playwright

from e2e import VIEWPORT, Browser, first_difference, goto_cycle, walk_back, walk_first_wrong

THEMES = ("light", "dark")


def settle(page):
    # Let the flow pulses, the flash ring and smooth scrolling finish; leave
    # no hover or keyboard focus ring on the controls.
    page.mouse.move(800, 935)
    page.evaluate("document.activeElement && document.activeElement.blur()")
    page.wait_for_timeout(2200)


def read_at_end(page):
    """Actual size (the 1:1 button), with the last trace step drawn on the
    page in the middle of the stage."""
    page.click('.stage-controls button:text-is("1:1")')
    page.evaluate("""() => {
      const app = window.circus, here = (h) => h.key === app.view.key && h.inst === app.view.inst;
      const hits = app.trail.map((t) => app.design.locate(t.step.path).find(here)).filter(Boolean);
      const hit = hits[hits.length - 1];
      if (!hit) throw new Error('no trace step is drawn on this page');
      const c = app.diagram.center(hit.type, hit.id);
      const p = app.stage.toClient(c.x, c.y), mid = app.stage.middle(), sc = app.stage.scroller;
      sc.scrollLeft += p[0] - mid[0];
      sc.scrollTop += p[1] - mid[1];
    }""")


def busiest_cycle(page, lo, hi):
    """The cycle in [lo, hi] with the most edges lit on the current page."""
    best, most = lo, -1
    goto_cycle(page, lo)
    for n in range(lo, hi + 1):
        if n > lo:
            page.keyboard.press("ArrowRight")
        lit = page.locator("svg.diagram .lit-wires g.lit").count()
        if lit > most:
            best, most = n, lit
    return best


def trace_from_gpio_out(page, clean, until=None):
    goto_cycle(page, first_difference(page, clean, "soc.gpio_out"))
    page.click('svg.diagram g.badge[data-path="soc.gpio_out"]')
    page.wait_for_selector("#trace-body .tr-head")
    return walk_back(page, clean, until)


def minisoc(br, shot):
    clean = br.open("clean")
    n = busiest_cycle(clean, 4, 30)
    goto_cycle(clean, n - 1)
    clean.keyboard.press("ArrowRight")
    settle(clean)
    shot(clean, "minisoc-system-midrun")

    page = br.open("alu-op")
    trace_from_gpio_out(page, clean, until="soc.u_core.wb_data")
    read_at_end(page)
    settle(page)
    shot(page, "minisoc-datapath-trace")
    page.close()

    page = br.open("reset-polarity")
    trace_from_gpio_out(page, clean)
    read_at_end(page)
    settle(page)
    shot(page, "minisoc-source-reset")
    page.close()

    page = br.open("swapped-bundle")
    goto_cycle(page, n)
    page.click(".finding:has-text('e_xbar_gpio') .finding-go")
    page.wait_for_selector("svg.diagram g.focus.picked")
    settle(page)
    shot(page, "minisoc-findings-swapped-bundle")
    page.close()
    clean.close()


def spectrum(br, shot):
    clean = br.open("clean")
    n = busiest_cycle(clean, 4, 40)
    goto_cycle(clean, n)
    settle(clean)
    shot(clean, "spectrum-soc-system-midrun")

    page = br.open("forward-ex-disconnected")
    goto_cycle(page, first_difference(page, clean, "soc.gpio_out"))
    page.click('svg.diagram g.badge[data-path="soc.gpio_out"]')
    page.wait_for_selector("#trace-body .tr-head")
    step = walk_first_wrong(page, clean)[-1]
    print(f"forward-ex-disconnected: ends at {step['path']} @{step['time']}")
    read_at_end(page)
    settle(page)
    shot(page, "spectrum-soc-datapath-trace")
    page.close()

    page = br.open("ex-reset-polarity")
    goto_cycle(page, first_difference(page, clean, "soc.gpio_out"))
    page.click('svg.diagram g.badge[data-path="soc.gpio_out"]')
    page.wait_for_selector("#trace-body .tr-head")
    step = walk_first_wrong(page, clean)[-1]
    print(f"ex-reset-polarity: ends at {step['path']} @{step['time']}")
    read_at_end(page)
    settle(page)
    shot(page, "spectrum-soc-source-reset")
    page.close()

    page = br.open("cdc-bridge-bypassed")
    goto_cycle(page, n)
    page.click(".finding:has-text('bridge') .finding-go")
    settle(page)
    shot(page, "spectrum-soc-findings-cdc-bridge-bypassed")
    page.close()
    clean.close()


def main():
    args = sys.argv[1:]
    example = "minisoc"
    viewport = VIEWPORT
    if "--example" in args:
        i = args.index("--example")
        example = args[i + 1]
        del args[i:i + 2]
    if "--viewport" in args:
        i = args.index("--viewport")
        w, h = args[i + 1].split("x")
        viewport = {"width": int(w), "height": int(h)}
        del args[i:i + 2]
    if len(args) != 2 or example not in ("minisoc", "spectrum-soc"):
        sys.exit("usage: screenshots.py PAGES_DIR OUT_DIR [--example minisoc|spectrum-soc] [--viewport WxH]")
    out = Path(args[1])
    out.mkdir(parents=True, exist_ok=True)
    errors = []
    with sync_playwright() as pw:
        for theme in THEMES:
            br = Browser(pw, args[0], theme, viewport)

            def shot(page, name, theme=theme):
                path = out / f"{name}-{theme}.png"
                page.screenshot(path=str(path))
                print(f"{path} {path.stat().st_size // 1024} KB")

            (minisoc if example == "minisoc" else spectrum)(br, shot)
            br.close()
            errors += br.errors
    if errors:
        print("page errors:\n" + "\n".join(errors), file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
