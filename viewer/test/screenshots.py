"""Screenshots of the view page over the real engine, light and dark.

    python viewer/test/screenshots.py PAGES_DIR OUT_DIR [--example minisoc|spectrum-soc]

PAGES_DIR holds the pages viewer/test/pages.sh writes for the same example.
Writes one PNG per scene and theme into OUT_DIR and exits non-zero when a
page logs an error. Scenes for minisoc:

  minisoc-system-midrun          the system page at its busiest cycle
  minisoc-datapath-trace         alu-op: a trace from gpio_out in progress on the datapath
  minisoc-source-reset           reset-polarity: the trace's last step in the reset branch
  minisoc-findings-swapped-bundle  swapped-bundle: a finding clicked, its edge highlighted

spectrum-soc writes one mid-run shot of every page of the clean run.
Needs Playwright for Python and Google Chrome (channel "chrome").
"""

import sys
from pathlib import Path

from playwright.sync_api import sync_playwright

from e2e import SYSTEM, Browser, cycle_of, first_difference, goto_cycle, walk_back

THEMES = ("light", "dark")


def settle(page):
    # Let the flow pulses, the flash ring and smooth scrolling finish; leave
    # no hover or keyboard focus ring on the controls.
    page.mouse.move(800, 935)
    page.evaluate("document.activeElement && document.activeElement.blur()")
    page.wait_for_timeout(2200)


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
    settle(page)
    shot(page, "minisoc-datapath-trace")
    page.close()

    page = br.open("reset-polarity")
    trace_from_gpio_out(page, clean)
    settle(page)
    shot(page, "minisoc-source-reset")
    page.close()

    page = br.open("swapped-bundle")
    goto_cycle(page, n)
    page.click(".finding:has-text('e_xbar_gpio')")
    page.wait_for_selector("svg.diagram g.focus.picked")
    settle(page)
    shot(page, "minisoc-findings-swapped-bundle")
    page.close()
    clean.close()


def spectrum(br, shot):
    page = br.open("clean")
    views = page.evaluate("window.circus.design.views().map(v => [v.key, v.inst, v.page.page])")
    for key, inst, name in views:
        page.click(f'.page-link[data-key="{key}"][data-inst="{inst}"]')
        n = busiest_cycle(page, 1, min(40, page.evaluate("window.circus.times.length") - 1))
        goto_cycle(page, n)
        settle(page)
        shot(page, f"spectrum-soc-{name}")
    page.close()


def main():
    args = sys.argv[1:]
    example = "minisoc"
    if "--example" in args:
        i = args.index("--example")
        example = args[i + 1]
        del args[i:i + 2]
    if len(args) != 2 or example not in ("minisoc", "spectrum-soc"):
        sys.exit("usage: screenshots.py PAGES_DIR OUT_DIR [--example minisoc|spectrum-soc]")
    out = Path(args[1])
    out.mkdir(parents=True, exist_ok=True)
    errors = []
    with sync_playwright() as pw:
        for theme in THEMES:
            br = Browser(pw, args[0], theme)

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
