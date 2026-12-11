"""End-to-end test of the view page over the real engine, in headless Chrome.

    python viewer/test/e2e.py PAGES_DIR

PAGES_DIR holds the minisoc pages viewer/test/pages.sh writes: clean.html,
alu-op.html, reset-polarity.html and swapped-bundle.html. The test drives the
pages through their controls (clicks and keys) and reads the DOM. It reads
`window.circus` only to inspect state: the engine's values, the clean run's
values for the trace oracle, and the current trace step. Any page error or
console error fails the test. Scripts/test-view.sh builds the pages and runs
this test.

Needs Playwright for Python and Google Chrome (channel "chrome"), or
Playwright's own Chromium with CIRCUS_BROWSER_CHANNEL set to an empty string.
"""

import os
import sys
from pathlib import Path

from playwright.sync_api import sync_playwright

SYSTEM = "diagrams/soc.drawio#soc"
DATAPATH = "diagrams/core.drawio#datapath"
VIEWPORT = {"width": 1600, "height": 940}

failures = []


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


class Browser:
    """One Chrome with a page per view file; collects every page error."""

    def __init__(self, pw, pages_dir, theme="light"):
        self.dir = Path(pages_dir)
        # CIRCUS_BROWSER_CHANNEL= (empty) uses Playwright's own Chromium.
        self.browser = pw.chromium.launch(channel=os.environ.get("CIRCUS_BROWSER_CHANNEL", "chrome") or None)
        self.ctx = self.browser.new_context(viewport=VIEWPORT, color_scheme=theme)
        self.errors = []

    def open(self, name):
        page = self.ctx.new_page()
        page.on("pageerror", lambda e: self.errors.append(f"{name}: page error: {e}"))
        page.on("console", lambda m: self.errors.append(f"{name}: console {m.type}: {m.text}") if m.type == "error" else None)
        page.goto((self.dir / f"{name}.html").resolve().as_uri())
        page.wait_for_selector("svg.diagram")
        page.wait_for_function("window.circus && window.circus.times.length > 0", timeout=30000)
        return page

    def close(self):
        self.browser.close()


def view_key(page):
    return page.evaluate("window.circus.view.key")


def readout(page):
    return page.inner_text("#cycle-readout")


def cycle_of(page):
    # "cycle 10 / 69 · 105,000 ps"
    return int(readout(page).split()[1])


def fmt(rec):
    """The text the view shows for a value record (util.js formatValue)."""
    v = rec["value"]
    if v in (None, "no-data"):
        return "no data"
    if rec.get("width") == 1 and v.lower() in ("0x0", "0x1"):
        return v[2:]
    return v


# Every drawn label must fit its box and not overlap another label or the
# synchronizer glyph of its block.
LAYOUT_PROBLEMS = """() => {
  const out = [];
  const svg = document.querySelector('svg.diagram');
  for (const t of svg.querySelectorAll('text[data-fit]')) {
    const len = t.getComputedTextLength();
    const max = Number(t.dataset.fit);
    if (len > max + 1) out.push(`label "${t.textContent}" is ${len.toFixed(1)} wide in a ${max} box`);
  }
  const hit = (a, b) => a.x < b.x + b.width - 0.5 && b.x < a.x + a.width - 0.5 && a.y < b.y + b.height - 0.5 && b.y < a.y + a.height - 0.5;
  for (const g of svg.querySelectorAll('g.node')) {
    // A line's box without the font's internal leading: its middle 70%.
    const ink = (b) => ({ x: b.x, y: b.y + b.height * 0.15, width: b.width, height: b.height * 0.7 });
    const texts = [...g.querySelectorAll(':scope > text')].map((t) => [t.textContent, ink(t.getBBox())]);
    for (let i = 0; i < texts.length; i++)
      for (let j = i + 1; j < texts.length; j++)
        if (hit(texts[i][1], texts[j][1])) out.push(`${g.dataset.id}: "${texts[i][0]}" overlaps "${texts[j][0]}"`);
    const shape = g.querySelector('.shape').getBBox();
    for (const t of g.querySelectorAll(':scope > text:not([transform])')) {
      const b = ink(t.getBBox());
      if (b.x < shape.x - 1 || b.y < shape.y - 1 || b.x + b.width > shape.x + shape.width + 1 || b.y + b.height > shape.y + shape.height + 1)
        out.push(`${g.dataset.id}: "${t.textContent}" runs outside its block`);
    }
    for (const bar of g.querySelectorAll('.syncbar')) {
      const b = bar.getBBox();
      const r = { x: b.x - 1, y: b.y, width: b.width + 2, height: b.height };
      for (const [s, box] of texts) if (hit(r, box)) out.push(`${g.dataset.id}: "${s}" overlaps the sync glyph`);
    }
  }
  return out;
}"""


def check_layout(page, where):
    problems = page.evaluate(LAYOUT_PROBLEMS)
    check(not problems, f"{where}: label layout: " + "; ".join(problems))


def test_render(br, name):
    """(a) The system page renders; double-clicking u_core opens its datapath."""
    page = br.open(name)
    check(view_key(page) == SYSTEM, f"{name}: first page is {view_key(page)}, not {SYSTEM}")
    page.wait_for_selector("svg.diagram.level-system")
    ids = set(page.eval_on_selector_all("svg.diagram g.node", "gs => gs.map(g => g.dataset.id)"))
    for want in ("core", "xbar", "ram", "gpio", "sync", "gpio_out", "btn_async"):
        check(want in ids, f"{name}: system page has no block {want}")
    check("system" in page.inner_text("#page-head"), f"{name}: page head does not name the system level")
    check_layout(page, f"{name} system page")

    page.dblclick('svg.diagram g.node[data-id="core"]')
    page.wait_for_selector("svg.diagram.level-register")
    check(view_key(page) == DATAPATH, f"{name}: drill-down from u_core opened {view_key(page)}")
    crumbs = page.inner_text("#page-head .crumbs")
    check("u_core" in crumbs and "soc" in crumbs, f"{name}: breadcrumbs are {crumbs!r}")
    check(page.locator(f'.page-link.cur[data-key="{DATAPATH}"]').count() == 1, f"{name}: page list does not mark datapath")
    check(page.locator("svg.diagram g.node").count() >= 15, f"{name}: datapath draws too few blocks")
    check_layout(page, f"{name} datapath page")

    page.click(f'.page-link[data-key="{SYSTEM}"]')
    page.wait_for_selector("svg.diagram.level-system")
    page.close()
    print(f"ok   render {name}: system page, drill-down to datapath")


def shown_values(page):
    """[(path, text, kind)] of every value drawn on the diagram."""
    return page.eval_on_selector_all(
        "svg.diagram g.badge, svg.diagram g.wire-value",
        "gs => gs.map(g => [g.dataset.path, g.querySelector('text').textContent, g.classList.contains('badge') ? 'badge' : 'wire'])",
    )


def check_values(page, where):
    shown = shown_values(page)
    check(shown, f"{where}: no values drawn")
    paths = sorted({p for p, _, _ in shown})
    recs = page.evaluate("(ps) => window.circus.engine.values(ps, window.circus.time)", paths)
    want = {r["path"]: fmt(r) for r in recs}
    for path, text, kind in shown:
        v = want.get(path)
        check(v is not None, f"{where}: engine has no value for {path}")
        short = path.split(".")[-1]
        ok = text == v or text.startswith(v + " +") if kind == "wire" else text == v or text.split(" +")[0] == f"{short} {v}"
        check(ok, f"{where}: {path} shows {text!r}, engine says {v!r}")
    return {(p, k): t for p, t, k in shown}


def test_stepping(br):
    """(b) Buttons and arrow keys step the cycle; drawn values follow the engine."""
    page = br.open("clean")
    for key in (SYSTEM, DATAPATH):
        page.click(f'.page-link[data-key="{key}"]')
        page.click("#first")
        check(cycle_of(page) == 0, f"{key}: first button left cycle {cycle_of(page)}")
        seen = [check_values(page, f"{key} cycle 0")]
        page.click("#next")
        check(cycle_of(page) == 1, f"{key}: next button gave {readout(page)!r}")
        seen.append(check_values(page, f"{key} cycle 1"))
        page.focus("#stage .stage")
        for n in range(2, 13):
            page.keyboard.press("ArrowRight")
            check(cycle_of(page) == n, f"{key}: ArrowRight gave {readout(page)!r}, want cycle {n}")
            seen.append(check_values(page, f"{key} cycle {n}"))
        page.keyboard.press("ArrowLeft")
        check(cycle_of(page) == 11, f"{key}: ArrowLeft gave {readout(page)!r}")
        check_values(page, f"{key} cycle 11")
        page.click("#prev")
        check(cycle_of(page) == 10, f"{key}: previous button gave {readout(page)!r}")
        check(check_values(page, f"{key} cycle 10") == seen[10], f"{key}: values at cycle 10 differ on the way back")
        changed = sum(1 for a, b in zip(seen, seen[1:]) if a != b)
        check(changed >= 5, f"{key}: drawn values changed in only {changed} of 12 steps")
        print(f"ok   stepping {key}: values match the engine at cycles 0-12, changed in {changed} steps")
    page.close()


def test_findings(br):
    """(c) The findings panel: none for the clean run, two for swapped-bundle."""
    page = br.open("clean")
    check(page.inner_text("#findings-count") == "0", "clean: findings count is not 0")
    check(page.locator("#findings .finding").count() == 0, "clean: findings listed")
    check("No findings." in page.inner_text("#findings"), "clean: no 'No findings.' text")
    page.close()

    page = br.open("swapped-bundle")
    check(page.inner_text("#findings-count") == "2", f"swapped-bundle: findings count {page.inner_text('#findings-count')}")
    items = page.locator("#findings .finding")
    check(items.count() == 2, f"swapped-bundle: {items.count()} findings listed")
    found = {}
    for i in range(2):
        rule = items.nth(i).locator(".rule").inner_text()
        where = items.nth(i).locator(".where").inner_text()
        check(rule == "unconnected", f"swapped-bundle: finding rule {rule}")
        found[where.split("·")[-1].strip()] = items.nth(i)
    check(set(found) == {"e_xbar_gpio", "e_xbar_ram"}, f"swapped-bundle: findings on {sorted(found)}")
    # The long findings list leaves the page list whole.
    for key in (SYSTEM, DATAPATH):
        link = page.locator(f'.page-link[data-key="{key}"]')
        box, panel = link.bounding_box(), page.locator(".side .panel").first.bounding_box()
        check(box and box["y"] + box["height"] <= panel["y"] + panel["height"], f"swapped-bundle: page link {key} is cut off by the findings")
    # Start from the datapath so the click must switch page.
    page.click(f'.page-link[data-key="{DATAPATH}"]')
    for edge, item in sorted(found.items()):
        item.click()
        check("cur" in item.get_attribute("class"), f"swapped-bundle: {edge} finding not marked current")
        check(view_key(page) == SYSTEM, f"swapped-bundle: {edge} finding opened {view_key(page)}")
        picked = page.eval_on_selector_all("svg.diagram g.focus.picked path.ln", "ps => ps.map(p => p.getAttribute('d'))")
        wire = page.get_attribute(f'svg.diagram g.wire[data-id="{edge}"] path.hit', "d")
        check(len(picked) == 1, f"swapped-bundle: {len(picked)} highlighted edges after clicking {edge}")
        # The highlight follows the edge's route; its last point stops short for the arrowhead.
        route = lambda d: d.split(" L")[:-1]
        check(route(picked[0]) == route(wire), f"swapped-bundle: highlighted edge is not {edge}")
        check(page.locator("svg.diagram g.finding-mark").count() == 2, "swapped-bundle: finding marks missing on the diagram")
    page.close()
    print("ok   findings: clean has none; swapped-bundle lists e_xbar_gpio and e_xbar_ram and highlights each edge")


def current_step(page):
    return page.evaluate("window.circus.trail[window.circus.trail.length - 1].step")


def clean_value(clean, path, time):
    return clean.evaluate("([p, t]) => window.circus.engine.values([p], t)[0]", [path, time])["value"]


def first_difference(page, clean, path):
    """The first cycle at which path differs from the clean run, or None."""
    for i, t in enumerate(page.evaluate("window.circus.times")):
        if page.evaluate("([p, t]) => window.circus.engine.values([p], t)[0].value", [path, t]) != clean_value(clean, path, t):
            return i
    return None


def goto_cycle(page, n):
    """Step to cycle n with the first-cycle button and the right arrow key."""
    page.click("#first")
    page.focus("#stage .stage")
    for _ in range(n):
        page.keyboard.press("ArrowRight")
    check(cycle_of(page) == n, f"stepped to {readout(page)!r}, want cycle {n}")


def walk_back(page, clean, until=None):
    """Follow the trace back from its current step: at each step click the
    "step back" button of the first input whose value differs from the clean
    run (a register's held conditions first, then its inputs), until no input
    differs or the step's path is `until`. Returns the steps and the first
    u_core path shown on the datapath."""
    step = current_step(page)
    walk = [step]
    entered = None
    while step["path"] != until:
        cands = [("held", i) for i in (step.get("held") or {}).get("inputs", [])] + [("inputs", i) for i in step.get("inputs") or []]
        pick = next(((w, i) for w, i in cands if clean_value(clean, i["path"], i["time"]) != i["value"]), None)
        if not pick:
            break
        where, inp = pick
        scope = "#trace-body .held-box ul.inputs" if where == "held" else "#trace-body > ul.inputs"
        title = f"Step back to {inp['path']} at {inp['time']}"
        buttons = page.locator(f'{scope} button.step-back[title="{title}"]')
        check(buttons.count() >= 1, f"no step-back button for {inp['path']} @{inp['time']} in {where}")
        n = len(walk)
        buttons.first.click()
        page.wait_for_function("(n) => window.circus.trail.length === n + 1", arg=n)
        step = current_step(page)
        check(step["path"] == inp["path"], f"stepped to {step['path']}, clicked {inp['path']}")
        walk.append(step)
        if entered is None and step["path"].startswith("soc.u_core.") and view_key(page) == DATAPATH:
            entered = step["path"]
        check(len(walk) < 60, "trace did not end within 60 steps")
    return walk, entered


def trace_bug(br, clean, bug, expect):
    """(d) Trace gpio_out back to the seeded line, choosing inputs that differ from the clean run."""
    page = br.open(bug)
    first = first_difference(page, clean, "soc.gpio_out")
    check(first is not None, f"{bug}: gpio_out never differs from the clean run")
    start = page.evaluate("window.circus.times")[first]
    check(start == expect["start"], f"{bug}: gpio_out first differs at {start}, want {expect['start']}")
    goto_cycle(page, first)
    check(view_key(page) == SYSTEM, f"{bug}: not on the system page")
    page.click('svg.diagram g.badge[data-path="soc.gpio_out"]')
    page.wait_for_selector("#trace-body .tr-head")
    step = current_step(page)
    check(step["path"] == "soc.gpio_out" and step["time"] == expect["start"], f"{bug}: first step is {step['path']} @{step['time']}")

    walk, entered = walk_back(page, clean)
    last = walk[-1]
    for k, v in expect["last"].items():
        got = last.get(k) if k != "reset" else (last.get("load") or {}).get("reset")
        check(got == v, f"{bug}: last step {k} is {got!r}, want {v!r} (step {last['path']} @{last['time']})")
    check(last["source"] == {"file": "rtl/core.sv", "line": expect["line"]}, f"{bug}: last step source {last.get('source')}")
    check(view_key(page) == DATAPATH, f"{bug}: trace ended on {view_key(page)}, not the datapath")
    check(entered is not None, f"{bug}: the view never switched to the datapath inside u_core")
    check(page.locator(f'svg.diagram g.node.tr-now, svg.diagram g.trace.now, svg.diagram g.trace.reset').count() >= 1, f"{bug}: the current step is not highlighted on the datapath")

    src_file = page.inner_text("#source-body .src-file")
    check(src_file == f"rtl/core.sv:{expect['line']}", f"{bug}: source panel shows {src_file!r}")
    hit = page.locator("#source-body .src-line.hit")
    check(hit.count() == 1, f"{bug}: {hit.count()} highlighted source lines")
    check(hit.locator(".ln").inner_text() == str(expect["line"]), f"{bug}: highlighted line is {hit.locator('.ln').inner_text()}")
    shown = page.evaluate("""() => {
      const r = document.querySelector('#source-body .src-line.hit').getBoundingClientRect();
      const b = document.querySelector('#source-body .src-code').getBoundingClientRect();
      return r.top >= b.top && r.bottom <= b.bottom;
    }""")
    check(shown, f"{bug}: the highlighted source line is scrolled out of view")
    code = hit.locator(".code").inner_text()
    check(expect["code"] in code, f"{bug}: highlighted line {code!r} lacks {expect['code']!r}")
    if expect.get("reset"):
        check("reset" in hit.get_attribute("class"), f"{bug}: the highlighted line is not marked as the reset branch")
        check(hit.locator(".chip.reset").inner_text() == "reset branch", f"{bug}: no reset branch chip on the line")
        check(page.locator("#trace-body .tr-head.is-reset .chip.reset").count() == 1, f"{bug}: trace panel does not mark the reset branch")
    page.close()
    path = " -> ".join(s["path"].replace("soc.", "", 1) for s in walk)
    print(f"ok   trace {bug}: {len(walk) - 1} steps back, {len(walk)} steps in all; entered the datapath at {entered}")
    print(f"     {path}")
    print(f"     ends at {last['path']} @{last['time']} ({last['element']}), {last['source']['file']}:{last['source']['line']}: {code.strip()}")
    return len(walk)


BUGS = {
    "alu-op": {
        "start": 105000, "line": 149, "code": "OP_SUB:",
        "last": {"path": "soc.u_core.alu_y", "element": "comb"},
    },
    "reset-polarity": {
        "start": 85000, "line": 128, "code": "idex_op", "reset": True,
        "last": {"path": "soc.u_core.idex_op", "element": "register", "time": 84999, "reset": True},
    },
}


def run(name, fn, *args):
    try:
        return fn(*args)
    except AssertionError as e:
        failures.append(f"{name}: {e}")
        print(f"FAIL {name}: {e}")
    except Exception as e:  # a Playwright timeout or a page that did not load
        failures.append(f"{name}: {type(e).__name__}: {e}")
        print(f"FAIL {name}: {type(e).__name__}: {e}")
    return None


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: e2e.py PAGES_DIR")
    steps = {}
    with sync_playwright() as pw:
        br = Browser(pw, sys.argv[1])
        for name in ("clean", "alu-op", "reset-polarity", "swapped-bundle"):
            run(f"render {name}", test_render, br, name)
        run("stepping", test_stepping, br)
        run("findings", test_findings, br)
        clean = br.open("clean")
        for bug, expect in BUGS.items():
            steps[bug] = run(f"trace {bug}", trace_bug, br, clean, bug, expect)
        br.close()
    for e in br.errors:
        failures.append(e)
        print(f"FAIL {e}")
    print("steps per bug: " + ", ".join(f"{b} {n if n else 'not run to the end'}" for b, n in steps.items()))
    if failures:
        print(f"{len(failures)} failure(s)")
        sys.exit(1)
    print("all checks passed")


if __name__ == "__main__":
    main()
