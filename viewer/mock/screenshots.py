"""Screenshots of the mock view page in light and dark themes.

    python3 viewer/mock/screenshots.py viewer/dist/mock.html OUT_DIR

Needs Playwright for Python with Chromium. Build the page first with
`node viewer/build.mjs`. Writes one PNG per scene and theme into OUT_DIR and
exits non-zero when the page logs an error.
"""

import sys
from pathlib import Path

from playwright.sync_api import sync_playwright

FETCH = "diagrams/core.drawio#fetch"


def open_wave(page):
    page.set_input_files("#wave-file", files=[{"name": "tb.vcd", "mimeType": "text/plain", "buffer": b"$mock\n"}])
    page.wait_for_selector("#scope-dialog[open]")


def use_scope(page):
    page.click("#scope-dialog button[value=ok]")
    page.wait_for_function("window.circus && window.circus.times.length > 0")


def to_cycle(page, n):
    page.evaluate("window.circus.setCycle(0, false)")
    page.locator("#stage .stage").focus()
    for _ in range(n):
        page.keyboard.press("ArrowRight")


def show_fetch(page):
    page.click(f'.page-link[data-key="{FETCH}"]')
    page.wait_for_selector(".diagram.level-register")


def step_back(page, path):
    page.click(f'button.step-back[title^="Step back to {path} "]')


def settle(page):
    # Let the flow pulses and the stage's smooth scrolling finish.
    page.wait_for_timeout(1400)


def scenes(page, shot):
    open_wave(page)
    shot("scope-prompt")
    use_scope(page)

    # The system page mid-run: the jump at cycle 6 changes most wires.
    to_cycle(page, 6)
    settle(page)
    shot("system-midrun")

    # A register page with a trace in progress: why did the PC jump to 0x30?
    show_fetch(page)
    to_cycle(page, 7)
    page.click('g.badge[data-path="soc.u_core.pc_q"]')
    step_back(page, "soc.u_core.pc_next")
    step_back(page, "soc.u_core.jump_target")
    settle(page)
    shot("register-trace")

    # X reaching the PC: the fetch ran past the end of the ROM.
    to_cycle(page, 13)
    page.click('g.badge[data-path="soc.u_core.instr_q"]')
    settle(page)
    shot("register-x")

    # The reset branch: the PC in reset at cycle 1.
    to_cycle(page, 1)
    page.click('g.badge[data-path="soc.u_core.pc_q"]')
    settle(page)
    shot("source-reset")

    # Findings: click one to highlight its element.
    page.keyboard.press("Escape")
    page.click(".finding:has-text('unbound')")
    page.wait_for_timeout(500)
    shot("findings")


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: screenshots.py MOCK_HTML OUT_DIR")
    url = Path(sys.argv[1]).resolve().as_uri()
    out = Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)
    errors = []
    with sync_playwright() as p:
        browser = p.chromium.launch()
        for theme in ("light", "dark"):
            ctx = browser.new_context(viewport={"width": 1600, "height": 940}, color_scheme=theme)
            page = ctx.new_page()
            page.on("pageerror", lambda e: errors.append(str(e)))
            page.on("console", lambda m: errors.append(m.text) if m.type == "error" else None)
            page.goto(url)
            page.wait_for_selector("svg.diagram")

            def shot(name, page=page, theme=theme):
                path = out / f"{name}-{theme}.png"
                page.screenshot(path=str(path))
                print(path)

            scenes(page, shot)
            ctx.close()
        browser.close()
    if errors:
        print("page errors:\n" + "\n".join(errors), file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
