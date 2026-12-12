"""End-to-end test of the view page over the real engine, in headless Chrome.

    python viewer/test/e2e.py PAGES_DIR [--example minisoc|spectrum-soc]

PAGES_DIR holds the pages viewer/test/pages.sh writes for the same example:
for minisoc clean.html, alu-op.html, reset-polarity.html,
swapped-bundle.html and edges.html (the small design in fixtures/edges); for spectrum-soc clean.html, forward-ex-disconnected.html,
ex-reset-polarity.html and cdc-bridge-bypassed.html. The test drives the
pages through their visible controls (clicks, keys, file input) and reads the
DOM. It reads `window.circus` only to inspect state: the engine's values, the
clean run's values for the trace oracle, and the current trace step. Any page
error or console error fails the test. scripts/test-view.sh builds the pages
and runs this test for both examples.

The small waveforms in viewer/test/fixtures stand for files a reader might
open by mistake: another design (wrong-scope.vcd), two matching scopes
(ambiguous.vcd), a bit range and a width that differ from the design
(range.vcd), and x/z values with internal signals missing (sparse.vcd).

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
LAPTOP = {"width": 1280, "height": 800}
FIXTURES = Path(__file__).resolve().parent / "fixtures"

failures = []


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


class Browser:
    """One Chrome with a page per view file; collects every page error."""

    def __init__(self, pw, pages_dir, theme="light", viewport=VIEWPORT):
        self.dir = Path(pages_dir)
        # CIRCUS_BROWSER_CHANNEL= (empty) uses Playwright's own Chromium.
        self.browser = pw.chromium.launch(channel=os.environ.get("CIRCUS_BROWSER_CHANNEL", "chrome") or None)
        self.ctx = self.browser.new_context(viewport=viewport, color_scheme=theme)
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
    width = rec.get("recorded_width") or rec.get("width")
    if width == 1 and v.lower() in ("0x0", "0x1"):
        v = v[2:]
    if rec.get("recorded_width") and rec.get("width") and rec["recorded_width"] != rec["width"]:
        v += " ⚠"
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
    """[(path, text, kind)] of every value drawn on the diagram (hidden slots hold none)."""
    return page.eval_on_selector_all(
        "svg.diagram g.badge:not(.empty):not(.unplaced), svg.diagram g.wire-value:not(.empty):not(.unplaced)",
        "gs => gs.map(g => [g.dataset.path, g.querySelector('text').textContent, g.classList.contains('badge') ? 'badge' : 'wire'])",
    )


# A known hex value (`0x1`) is never styled as x or z; an `x`, `z` or a
# binary value with x or z digits always is.
STYLE_PROBLEMS = """() => [...document.querySelectorAll('svg.diagram g.badge, svg.diagram g.wire-value')].flatMap((g) => {
  const t = g.querySelector('text').textContent.replace(' \u26a0', '').split(' +')[0].split(' ').pop();
  const xz = g.classList.contains('v-x') || g.classList.contains('v-z');
  const unknown = t === 'x' || t === 'z' || (/^0b/.test(t) && /[xz]/.test(t.slice(2)));
  return xz === unknown || /^no$|^data$/.test(t) ? [] : [`${g.dataset.path} "${t}" is ${xz ? '' : 'not '}styled x/z`];
})"""


def check_values(page, where, time=None):
    """The drawn values are the engine's at `time` (default: the diagram's time)."""
    shown = shown_values(page)
    check(shown, f"{where}: no values drawn")
    bad = page.evaluate(STYLE_PROBLEMS)
    check(not bad, f"{where}: value styles: " + "; ".join(bad[:5]))
    if time is None:
        time = page.evaluate("window.circus.shownTime")
    paths = sorted({p for p, _, _ in shown})
    recs = page.evaluate("([ps, t]) => window.circus.engine.values(ps, t)", [paths, time])
    want = {r["path"]: fmt(r) for r in recs}
    for path, text, kind in shown:
        v = want.get(path)
        check(v is not None, f"{where}: engine has no value for {path}")
        short = path.split(".")[-1]
        ok = text == v or text.startswith(v + " +") if kind == "wire" else text == v or text.split(" +")[0] == f"{short} {v}"
        check(ok, f"{where}: {path} shows {text!r}, engine says {v!r} at {time}")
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
    """(c) The findings panel: none for the clean run, two for swapped-bundle;
    a canvas mark selects its finding; the selection does not outlive its page."""
    page = br.open("clean")
    check(page.inner_text("#findings-count") == "0", "clean: findings count is not 0")
    check(page.locator("#findings .finding").count() == 0, "clean: findings listed")
    check("No findings." in page.inner_text("#findings"), "clean: no 'No findings.' text")
    nc = page.locator("#findings details.not-checked")
    if nc.count():
        check(nc.get_attribute("open") is None, "clean: the not-checked list is open by default")
        check("not checked" in page.inner_text("#not-checked-count"), "clean: no not-checked count in the heading")
    # Rules with nothing to compare on are a collapsed count per rule, never "not checked".
    na = page.locator("#findings details.not-applicable")
    expected = sum(len(n["elements"]) for n in page.evaluate("window.circus.design.check.not_applicable || []"))
    check(expected > 0, "clean: the engine reports no not-applicable elements to show")
    check(na.count() == 1 and na.get_attribute("open") is None, "clean: not-applicable list missing or open")
    check(f"crossing {expected}" in na.inner_text().replace("\n", " ") or f"crossing {expected}" in na.text_content(), "clean: not-applicable crossing count missing")
    nc_text = page.inner_text("#not-checked-count")
    nc_n = int(nc_text.split()[0]) if nc_text.strip() else 0
    check(nc_n == len(page.evaluate("window.circus.design.check.not_checked || []")), "clean: not-applicable elements counted as not checked")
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
        item.locator(".finding-go").click()
        check("cur" in item.get_attribute("class"), f"swapped-bundle: {edge} finding not marked current")
        check(view_key(page) == SYSTEM, f"swapped-bundle: {edge} finding opened {view_key(page)}")
        picked = page.eval_on_selector_all("svg.diagram g.focus.picked path.ln", "ps => ps.map(p => p.getAttribute('d'))")
        wire = page.get_attribute(f'svg.diagram g.wire[data-id="{edge}"] path.hit', "d")
        check(len(picked) == 1, f"swapped-bundle: {len(picked)} highlighted edges after clicking {edge}")
        # The highlight follows the edge's route; its last point stops short for the arrowhead.
        route = lambda d: d.split(" L")[:-1]
        check(route(picked[0]) == route(wire), f"swapped-bundle: highlighted edge is not {edge}")
        over = page.evaluate("""(id) => {
          const hl = document.querySelector('svg.diagram g.focus.picked');
          return [...document.querySelectorAll(`svg.diagram g.finding-mark[data-element="${id}"], svg.diagram text.wire-label[data-edge="${id}"]`)]
            .map((n) => Boolean(hl.compareDocumentPosition(n) & Node.DOCUMENT_POSITION_FOLLOWING));
        }""", edge)
        check(len(over) == 2 and all(over), f"swapped-bundle: the highlight of {edge} paints over its label or finding mark")
        check(page.locator("svg.diagram g.finding-mark").count() == 2, "swapped-bundle: finding marks missing on the diagram")
        check(item.locator("details.evidence[open]").count() == 1, f"swapped-bundle: {edge} evidence not expanded")
    # A mark on the canvas selects its finding.
    page.click("#findings .finding:has-text('e_xbar_ram') .finding-go")
    mark = page.locator('svg.diagram g.finding-mark[data-element="e_xbar_gpio"]')
    check(mark.count() == 1, "swapped-bundle: no finding mark names e_xbar_gpio")
    mark.dispatch_event("click")
    check("cur" in found["e_xbar_gpio"].get_attribute("class"), "swapped-bundle: clicking the e_xbar_gpio mark did not select its finding")
    check("cur" not in found["e_xbar_ram"].get_attribute("class"), "swapped-bundle: the previous finding stays selected")
    mark.focus()
    page.keyboard.press("Enter")
    check(page.locator("#findings .finding.cur").count() == 1, "swapped-bundle: Enter on a mark")
    # Another page: the selection is cleared.
    page.click(f'.page-link[data-key="{DATAPATH}"]')
    check(page.locator("#findings .finding.cur").count() == 0, "swapped-bundle: a finding stays selected on another page")
    page.close()
    print("ok   findings: clean has none; swapped-bundle lists, highlights and selects from the canvas; selection cleared on page change")


def current_step(page):
    return page.evaluate("window.circus.current().step")


def at(page):
    return page.evaluate("window.circus.at")


def hist_len(page):
    return page.evaluate("window.circus.history.length")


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


def click_step_back(page, inp, where):
    """Click the "step back" button of one input; the history grows by one."""
    scope = "#trace-body .held-box ul.inputs" if where == "held" else "#trace-body .tr-body > ul.inputs"
    title = f"Step back to {inp['path']} at {inp['time']}"
    buttons = page.locator(f'{scope} button.step-back[title="{title}"]')
    check(buttons.count() >= 1, f"no step-back button for {inp['path']} @{inp['time']} in {where}")
    n = at(page)
    buttons.first.click()
    page.wait_for_function("(n) => window.circus.at === n + 1 && window.circus.history.length === n + 2", arg=n)
    step = current_step(page)
    check(step["path"] == inp["path"] and step["time"] == inp["time"], f"stepped to {step['path']} @{step['time']}, clicked {inp['path']} @{inp['time']}")
    return step


def inspect_at(page, time):
    """Inspect the current step's signal at `time` through the time field and Go."""
    factor = page.evaluate("(() => { const m = /^\\s*(\\d+)/.exec(window.circus.wave.timescale || ''); return m ? Number(m[1]) : 1; })()")
    n = at(page)
    page.fill("#trace-body .time-in", str(time * factor))
    page.click('#trace-body button.insp[data-how="time"]')
    page.wait_for_function("(n) => window.circus.at === n + 1", arg=n)
    step = current_step(page)
    check(step["time"] == time, f"inspected at {step['time']}, asked for {time}")
    return step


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
        step = click_step_back(page, inp, where)
        walk.append(step)
        if entered is None and step["path"].startswith("soc.u_core.") and view_key(page) == DATAPATH:
            entered = step["path"]
        check(len(walk) < 60, "trace did not end within 60 steps")
    return walk, entered


def check_trace_time(page, bug):
    """(B2) The diagram shows the selected step's time, says so when it is not
    the run cursor, and can show the run cursor instead, saying so."""
    step = current_step(page)
    run_time = page.evaluate("window.circus.time")
    check(page.evaluate("window.circus.shownTime") == step["time"], f"{bug}: the diagram is not at the step's time")
    note = page.locator("#time-note")
    if step["time"] == run_time:
        check(note.is_hidden(), f"{bug}: time note shown with one time")
        return False
    check(note.is_visible(), f"{bug}: diagram at {step['time']}, run at {run_time}, and no note says so")
    check_values(page, f"{bug} at the trace step", step["time"])
    note.locator("button").click()
    check(page.evaluate("window.circus.shownTime") == run_time, f"{bug}: 'Show run cursor' left the diagram at {page.evaluate('window.circus.shownTime')}")
    check("highlight is hidden" in note.inner_text(), f"{bug}: the note does not say the trace highlight is hidden: {note.inner_text()!r}")
    check(page.locator("svg.diagram g.trace, svg.diagram g.node.tr").count() == 0, f"{bug}: trace highlight drawn over the run cursor's values")
    check_values(page, f"{bug} at the run cursor", run_time)
    note.locator("button").click()
    check(page.evaluate("window.circus.shownTime") == step["time"], f"{bug}: 'Show trace step time' did not return")
    return True


def check_guards(page, bug):
    """Each guard of the taken branch is marked in the source text at the
    range the engine gives it, and none is listed as not located."""
    step = current_step(page)
    check(step["branch"], f"{bug}: the last step has no guards to mark")
    check(page.locator("#source-body .src-guards").count() == 0, f"{bug}: guards listed outside the text")
    text = page.evaluate("(f) => window.circus.design.graph.files[f]", step["source"]["file"]).split("\n")
    for b in step["branch"]:
        g = b["source"]
        check(g["line"] == g["end_line"], f"{bug}: guard {b['expr']} spans lines; extend this check")
        want = text[g["line"] - 1][g["column"] - 1:g["end_column"] - 1]
        line = page.locator("#source-body .src-line").nth(g["line"] - 1)
        side = "taken" if b["taken"] else "not-taken"
        check(want.replace(" ", "") in line.locator(f".in-guard.{side}").evaluate_all("ns => ns.map((n) => n.textContent.trim()).join('')"), f"{bug}: {want!r} is not marked {side} on line {g['line']}")
        check(any(b["expr"] in c for c in line.locator(".chip").all_inner_texts()), f"{bug}: no chip for {b['expr']} on line {g['line']}")
    # Without a range from the engine the guard is listed, not dropped.
    page.evaluate("""() => { const a = window.circus, s = structuredClone(a.current().step);
      s.branch = [{ expr: 'not_in_the_text', value: '0x1', taken: true }];
      a.sourcePanel.render(s, null, a.wave.timescale); }""")
    check(page.locator("#source-body .src-guards li").count() == 1, f"{bug}: a guard without a range is dropped")
    page.evaluate("window.circus.sourcePanel.render(window.circus.current().step, (p, t) => window.circus.engine.values(p, t), window.circus.wave.timescale)")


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
    check(last["source"]["file"] == "rtl/core.sv" and last["source"]["line"] == expect["line"], f"{bug}: last step source {last.get('source')}")
    check(view_key(page) == DATAPATH, f"{bug}: trace ended on {view_key(page)}, not the datapath")
    check(entered is not None, f"{bug}: the view never switched to the datapath inside u_core")
    check(page.locator('svg.diagram g.node.tr-now, svg.diagram g.trace.now, svg.diagram g.trace.reset').count() >= 1, f"{bug}: the current step is not highlighted on the datapath")
    check(page.inner_text("#trace-body .tr-count") == f"Step {len(walk)} of {len(walk)}", f"{bug}: header says {page.inner_text('#trace-body .tr-count')!r}")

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
    check_guards(page, bug)
    # Every inline value names its own sample.
    for a in page.locator("#source-body .src-line.hit .ann").all():
        prov = a.get_attribute("data-prov") or ""
        check(" at " in prov and ("[" in prov or "Not recorded" in prov), f"{bug}: source annotation without waveform name, range and time: {prov!r}")
    differs = check_trace_time(page, bug)
    page.close()
    path = " -> ".join(s["path"].replace("soc.", "", 1) for s in walk)
    print(f"ok   trace {bug}: {len(walk) - 1} steps back, {len(walk)} steps in all; entered the datapath at {entered}" + ("; diagram follows the step's time" if differs else ""))
    print(f"     {path}")
    print(f"     ends at {last['path']} @{last['time']} ({last['element']}), {last['source']['file']}:{last['source']['line']}: {code.strip()}")
    return len(walk)


def test_history(br, clean):
    """(B6, B3) Back and forward keep the whole history; following a new input
    from an earlier step drops the later ones; inspecting the same signal at
    another time is its own entry; selecting a module leaves the trace."""
    page = br.open("alu-op")
    goto_cycle(page, first_difference(page, clean, "soc.gpio_out"))
    page.click('svg.diagram g.badge[data-path="soc.gpio_out"]')
    page.wait_for_selector("#trace-body .tr-head")
    walk, _ = walk_back(page, clean, until="soc.u_core.wb_data")
    n = hist_len(page)
    check(n >= 4, f"history: only {n} steps to soc.u_core.wb_data")
    page.click("#trace-back")
    check(at(page) == n - 2 and hist_len(page) == n, f"history: back gave at {at(page)} of {hist_len(page)}")
    check(page.locator("#trace-forward").is_enabled(), "history: forward disabled after back")
    check(current_step(page)["path"] == walk[-2]["path"], "history: back did not select the previous step")
    page.click("#trace-forward")
    check(at(page) == n - 1, f"history: forward gave at {at(page)}")
    check(page.locator("#trace-forward").is_disabled(), "history: forward enabled at the last step")
    page.locator("#trace-body ol.history li").nth(1).locator("button.hist-go").click()
    check(at(page) == 1 and hist_len(page) == n, f"history: jumping to entry 1 gave at {at(page)} of {hist_len(page)}")
    check(page.locator("#trace-body ol.history li.later").count() == n - 2, "history: later entries not kept")
    # The history list is bounded and scrolls; the header stays in view.
    box = page.locator("#trace-body ol.history").bounding_box()
    cap = page.evaluate("parseFloat(getComputedStyle(document.querySelector('#trace-body ol.history')).maxHeight)")
    check(cap and box["height"] <= cap + 1, f"history: list is {box['height']}px tall, max {cap}")
    # A new input from entry 1 drops the later entries.
    step = current_step(page)
    click_step_back(page, step["inputs"][0], "inputs")
    check(hist_len(page) == 3 and at(page) == 2, f"history: following a new input gave {hist_len(page)} entries, at {at(page)}")

    # Inspect the same signal at other times: each is a history entry.
    step = current_step(page)
    times = page.evaluate("window.circus.times")
    before = max(t - 1 for t in times if 0 < t and t - 1 < step["time"])
    page.click('#trace-body button.insp[data-how="prev-edge"]')
    page.wait_for_function("() => window.circus.at === 3")
    s = current_step(page)
    check(s["path"] == step["path"] and s["time"] == before, f"inspect: previous edge gave {s['path']} @{s['time']}, want @{before}")
    check(page.evaluate("window.circus.history[3].kind") == "time", "inspect: the entry is not marked as a time inspection")
    check(page.evaluate("window.circus.shownTime") == before, "inspect: the diagram is not at the inspected time")
    ch = page.evaluate("([p, t]) => window.circus.engine.changes(p, t)", [s["path"], s["time"]])
    if ch["last"]:
        page.click('#trace-body button.insp[data-how="prev-change"]')
        page.wait_for_function("() => window.circus.at === 4")
        s2 = current_step(page)
        check(s2["time"] == ch["last"] - 1, f"inspect: previous change gave @{s2['time']}, want @{ch['last'] - 1}")
    target = times[2]
    s3 = inspect_at(page, target)
    check(s3["path"] == step["path"], "inspect: the time field changed the signal")

    # Selecting a module keeps the trace, its source and its highlight.
    page.click(f'.page-link[data-key="{SYSTEM}"]')
    page.click('svg.diagram g.node[data-id="core"]')
    page.wait_for_selector("#trace-body .tr-card")
    check(page.locator("#trace-body .tr-head").count() == 1, "module selection removed the trace")
    check(page.locator("#source-body .src-line.hit").count() >= 1, "module selection removed the source")
    page.click("#trace-body .tr-card .card-close")
    check(page.locator("#trace-body .tr-card").count() == 0, "the instance card did not close")
    # The source wraps on request; its line numbers stay in view when it scrolls sideways.
    page.click("#source-body .src-wrap")
    check(page.locator("#source-body .src-code.wrap").count() == 1, "source: wrap toggle")
    page.click("#source-body .src-wrap")
    sticky = page.evaluate("getComputedStyle(document.querySelector('#source-body .src-line .ln')).position")
    check(sticky == "sticky", f"source: line numbers are {sticky}")
    page.close()
    print(f"ok   history: back, forward, jump keep {n} entries; a new branch drops later ones; time inspections are entries")


def test_wave_replacement(br):
    """(B1) Opening a waveform is one transaction: a refused file leaves the
    old run; a file whose scope does not resolve, or whose scope choice is
    cancelled, leaves no value, time or trace of the old run on screen."""
    page = br.open("clean")
    old_name = page.inner_text("#wave-name")
    goto_cycle(page, 8)
    page.click('svg.diagram g.badge[data-path="soc.gpio_out"]')
    page.wait_for_selector("#trace-body .tr-head")
    n_times = page.evaluate("window.circus.times.length")

    page.set_input_files("#wave-file", files=[{"name": "junk.vcd", "mimeType": "text/plain", "buffer": b"not a waveform"}])
    page.wait_for_function("document.querySelector('#status').textContent.includes('stays open')")
    check(page.inner_text("#wave-name") == old_name, "junk: the file name changed")
    check(page.evaluate("window.circus.times.length") == n_times and cycle_of(page) == 8, "junk: the old run was not kept")
    check_values(page, "junk: old run")

    page.set_input_files("#wave-file", str(FIXTURES / "wrong-scope.vcd"))
    page.wait_for_function("document.querySelector('#wave-name').textContent === 'wrong-scope.vcd'")
    check(page.evaluate("window.circus.times.length") == 0, "wrong scope: old times kept")
    check(not shown_values(page), f"wrong scope: old values still drawn: {shown_values(page)[:3]}")
    check(page.locator("#next").is_disabled() and page.locator("#play").is_disabled(), "wrong scope: stepping still enabled")
    check(readout(page) == "no scope", f"wrong scope: readout {readout(page)!r}")
    check(page.locator("#trace-body .tr-head").count() == 0 and page.locator("#source-body .src-line").count() == 0, "wrong scope: old trace kept")
    check("no scope" in page.inner_text("#status"), f"wrong scope: status {page.inner_text('#status')!r}")
    page.focus("#stage .stage")
    page.keyboard.press("ArrowRight")
    check(readout(page) == "no scope" and not shown_values(page), "wrong scope: ArrowRight stepped the old run")
    page.close()

    page = br.open("clean")
    goto_cycle(page, 8)
    page.click('svg.diagram g.badge[data-path="soc.gpio_out"]')
    page.set_input_files("#wave-file", str(FIXTURES / "ambiguous.vcd"))
    page.wait_for_selector("#scope-dialog[open]")
    page.click('#scope-dialog button[value="cancel"]')
    page.wait_for_function("!document.querySelector('#scope-dialog').open")
    check(not shown_values(page), "ambiguous cancelled: old values still drawn")
    check(page.evaluate("window.circus.times.length") == 0 and readout(page) == "no scope", "ambiguous cancelled: old times kept")
    check(page.locator("#trace-body .tr-head").count() == 0, "ambiguous cancelled: old trace kept")
    choose = page.locator("#status button.status-action")
    check(choose.inner_text() == "Choose scope", "ambiguous cancelled: no 'Choose scope' action")
    choose.click()
    page.wait_for_selector("#scope-dialog[open]")
    page.click('#scope-dialog input[value="tb.dut_b"]')
    page.click('#scope-dialog button[value="ok"]')
    page.wait_for_function("window.circus.times.length > 0")
    check_values(page, "ambiguous: scope tb.dut_b")
    gpio = [t for p, t, _ in shown_values(page) if p == "soc.gpio_out"]
    check(gpio and all(t.endswith("0xb2") for t in gpio), f"ambiguous: gpio_out shows {gpio}, not dut_b's 0xb2")
    page.close()
    print("ok   waveform replacement: refused file keeps the run; wrong or cancelled scope leaves nothing of it; Choose scope works")


def test_provenance(br):
    """(B4, B9) Values name the waveform variable, its declared range and the
    time; a width mismatch is said, not padded; x/z in a vector is styled."""
    page = br.open("clean")
    page.set_input_files("#wave-file", str(FIXTURES / "range.vcd"))
    page.wait_for_function("window.circus.times.length > 0")
    check("width mismatch" in page.inner_text("#status") and "btn_async" in page.inner_text("#status"), f"range: status {page.inner_text('#status')!r}")
    check_values(page, "range.vcd")
    btn = [t for p, t, _ in shown_values(page) if p == "soc.btn_async"]
    check(btn and all("⚠" in t and t.startswith("0x2") for t in btn), f"range: btn_async shows {btn}, want the 2 recorded bits 0x2 marked")
    page.click('svg.diagram g.badge[data-path="soc.gpio_out"]')
    page.wait_for_selector("#trace-body .tr-head")
    prov = page.inner_text("#trace-body .tr-head .prov")
    check("tb.dut.gpio_out[31:16]" in prov, f"range: trace says {prov!r}, not the waveform's [31:16]")
    # Focus shows the provenance, not only hover.
    page.focus("#trace-body .tr-head button.val")
    pop = page.locator("#prov-pop")
    check(pop.is_visible() and "gpio_out[31:16]" in pop.inner_text(), f"range: focus shows {pop.inner_text()!r}")
    page.keyboard.press("Escape")
    page.close()

    page = br.open("clean")
    page.set_input_files("#wave-file", str(FIXTURES / "sparse.vcd"))
    page.wait_for_function("window.circus.times.length > 0")
    cls = page.get_attribute('svg.diagram g.badge[data-path="soc.gpio_out"]', "class")
    check("v-x" in cls, f"sparse: gpio_out 0b...xz is styled {cls!r}")
    check("v-z" in page.get_attribute('svg.diagram g.badge[data-path="soc.btn_async"]', "class"), "sparse: btn_async z not styled")
    page.click(f'.page-link[data-key="{DATAPATH}"]')
    nd = page.locator("svg.diagram g.v-nd").count()
    check(nd > 0, "sparse: internal signals not shown as no data")
    tag = page.locator("svg.diagram g.v-nd").first
    tag.focus()
    check("Not recorded" in page.inner_text("#prov-pop") or "no signal" in page.inner_text("#prov-pop"), f"sparse: missing value says {page.inner_text('#prov-pop')!r}")
    page.close()
    print("ok   provenance: waveform range [31:16] shown, width mismatch marked and stated, x/z vectors styled, missing values say not recorded")


def test_bundle(br):
    """(B5) A bundle tag lists its members, each traceable; a drawn connection
    the RTL does not make is never lit as a transfer."""
    page = br.open("clean")
    goto_cycle(page, 8)
    tag = page.locator("svg.diagram g.wire-value").filter(has_text="+").first
    check(tag.count() == 1, "bundle: no multi-signal tag on the system page")
    tag.click()
    page.wait_for_selector("#trace-body .tr-card .members")
    rows = page.locator("#trace-body .tr-card .members li")
    check(rows.count() >= 2, f"bundle: {rows.count()} members listed")
    name = rows.nth(1).locator(".mem-name").inner_text()
    for r in rows.all():
        check(r.locator("button.val").get_attribute("data-prov"), "bundle: a member value has no provenance")
    rows.nth(1).locator("button.mem-trace").click()
    page.wait_for_selector("#trace-body .tr-head")
    check(current_step(page)["path"].endswith(name), f"bundle: traced {current_step(page)['path']}, clicked {name}")
    page.close()

    page = br.open("swapped-bundle")
    goto_cycle(page, 0)
    for n in range(0, 20):
        f = page.evaluate("window.circus.frame().edges['e_xbar_gpio']")
        check(f["broken"] and not f["lit"], f"swapped-bundle: e_xbar_gpio lit at cycle {n}")
        page.keyboard.press("ArrowRight")
    # A routed wire's box centre is often off the wire: dispatch the click on it.
    page.dispatch_event('svg.diagram g.wire[data-id="e_xbar_gpio"] path.hit', "click")
    page.wait_for_selector("#trace-body .tr-card .members")
    check(page.locator("#trace-body .tr-card .broken").count() >= 1, "swapped-bundle: member list does not say the RTL does not connect it")
    check(page.locator("#trace-body .tr-card .members li.unpaired").count() >= 1, "swapped-bundle: no unpaired member marked")
    page.close()
    print("ok   bundle: member list with values and trace buttons; unconnected edge never lit")


def click_all_values(page, where):
    """Click every value the diagram shows, and every Trace button of the
    member lists that open. Each opens a trace of that signal at the time and
    with the value it showed. Returns how many were clicked."""
    opened = 0

    def same_step(path, text, time):
        step = current_step(page)
        check((step["path"], step["time"]) == (path, time), f"{where}: clicked {path} {text!r} shown at {time}, opened {step['path']} at {step['time']}")
        rec = page.evaluate("([p, t]) => window.circus.engine.values([p], t)[0]", [path, time])
        check(text.split(" +")[0].split(" ", 1)[-1] == fmt(rec) or text.split(" +")[0] == fmt(rec), f"{where}: {path} showed {text!r}, the engine has {fmt(rec)!r} at {time}")
        check(step["value"] == rec["value"], f"{where}: clicked {path} {text!r}, opened a step with {step['value']}")
        check(page.evaluate("window.circus.shownTime") == time, f"{where}: the diagram left {time} for {page.evaluate('window.circus.shownTime')}")

    time = page.evaluate("window.circus.shownTime")
    slots = page.locator("svg.diagram g.badge:not(.empty):not(.unplaced):not(.v-nd), svg.diagram g.wire-value:not(.empty):not(.unplaced):not(.v-nd)")
    for i in range(slots.count()):
        slot = slots.nth(i)
        path, text = slot.get_attribute("data-path"), slot.locator("text").first.text_content()
        slot.locator("rect").first.click()
        if page.locator("#trace-body .tr-card .members").count():
            for k in range(page.locator("#trace-body .tr-card .members li").count()):
                row = page.locator("#trace-body .tr-card .members li").nth(k)
                button = row.locator("button.mem-trace")
                title, value = button.get_attribute("title"), row.locator("button.val")
                if "v-nd" in value.get_attribute("class"):
                    continue
                member, shown = title.removeprefix("Trace ").split(" at ")
                check(int(shown) == time, f"{where}: the member list of {path} is at {shown}, the diagram at {time}")
                text = value.inner_text()
                button.click()
                same_step(member, text, time)
                opened += 1
                # A trace may open another page or close the list: open it again.
                if not page.locator("#trace-body .tr-card .members").count():
                    slot.locator("rect").first.click()
            page.click("#trace-body .tr-card .card-close")
        else:
            same_step(path, text, time)
            opened += 1
    return opened


def test_clicked_time(br):
    """A click on a value traces the value it shows at the time it shows it,
    at the run cursor and while the diagram is at an earlier trace step."""
    page = br.open("alu-op")
    goto_cycle(page, 10)
    run_time = page.evaluate("window.circus.time")
    counts = []
    for key in (SYSTEM, DATAPATH):
        page.click(f'.page-link[data-key="{key}"]')
        page.evaluate("window.circus.clearTrace()")
        counts.append(click_all_values(page, f"{key} at the run cursor"))
        check(page.evaluate("window.circus.shownTime") == run_time, "clicked time: the diagram left the run cursor")

    # The review's case: wb_data shows 0x4 just before the edge at 95,000 ps,
    # while the run cursor is at 105,000 ps, where it is 0x10.
    page.evaluate("window.circus.clearTrace()")
    page.click(f'.page-link[data-key="{SYSTEM}"]')
    page.click('svg.diagram g.badge[data-path="soc.gpio_out"]')
    page.wait_for_selector("#trace-body .tr-head")
    inspect_at(page, 94999)
    check(page.evaluate("window.circus.time") == run_time, "clicked time: inspecting moved the run cursor")
    page.click(f'.page-link[data-key="{DATAPATH}"]')
    if page.evaluate("window.circus.shownTime") != 94999:
        page.click("#time-note button")
    wb = page.locator('svg.diagram [data-path="soc.u_core.wb_data"]:not(.empty):not(.unplaced)').first
    check(wb.locator("text").first.text_content() == "0x4", f"clicked time: wb_data shows {wb.locator('text').first.text_content()!r} at 94,999 ps, want 0x4")
    wb.locator("rect").first.click()
    step = current_step(page)
    check((step["path"], step["time"], int(step["value"], 16)) == ("soc.u_core.wb_data", 94999, 4), f"clicked time: wb_data 0x4 at 94999 opened {step['path']} {step['value']} at {step['time']}")
    counts.append(click_all_values(page, f"{DATAPATH} at 94999"))
    # Back to the run cursor with the note's button: its values are traced there.
    page.click("#time-note button")
    check(page.evaluate("window.circus.shownTime") == run_time, "clicked time: 'Show run cursor' did not")
    wb.locator("rect").first.click()
    step = current_step(page)
    check((step["time"], int(step["value"], 16)) == (run_time, 16), f"clicked time: wb_data at the run cursor opened {step['value']} at {step['time']}")
    page.close()
    print(f"ok   clicked time: {counts[0]} + {counts[1]} values at the run cursor and {counts[2]} at 94,999 ps open the step they show")


def test_tooltip_follows(br):
    """A provenance tooltip that stays open while the run steps shows the
    value's current record, and closes when its value goes away."""
    page = br.open("clean")
    goto_cycle(page, 8)
    pop = page.locator("#prov-pop")
    for selector in ('svg.diagram g.badge[data-path="soc.gpio_out"]', "svg.diagram g.wire-value:not(.empty)"):
        page.focus(selector)
        for k in ("ArrowRight", "ArrowRight", "ArrowLeft"):
            page.keyboard.press(k)
            check(pop.is_visible(), f"tooltip: {k} closed it")
            want = page.evaluate("document.activeElement.dataset.prov")
            check(pop.inner_text().strip() == want.strip(), f"tooltip: after {k} it says {pop.inner_text()!r}, the value has {want!r}")
            now = f"{page.evaluate('window.circus.time'):,}"
            check(now in pop.inner_text().replace("\u202f", ","), f"tooltip: after {k} it does not name the time {now}: {pop.inner_text()!r}")
    # Another waveform ends the value it described.
    page.set_input_files("#wave-file", str(FIXTURES / "wrong-scope.vcd"))
    page.wait_for_function("document.querySelector('#wave-name').textContent === 'wrong-scope.vcd'")
    check(pop.is_hidden(), f"tooltip: still open over a run without the value: {pop.inner_text()!r}")
    page.close()
    print("ok   tooltip: follows its value over steps in both directions, closes with it")


def test_source_panel(br):
    """Wrapped code keeps the selected line in view and the panel's width, and
    a guard's value names the waveform record of what it reads."""
    page = br.open("alu-op")
    goto_cycle(page, 10)
    page.click(f'.page-link[data-key="{DATAPATH}"]')
    page.locator('svg.diagram g.badge[data-path="soc.u_core.alu_y"]').first.click()
    page.wait_for_selector("#source-body .src-line.hit")
    in_view = """() => {
      const r = document.querySelector('#source-body .src-line.hit').getBoundingClientRect();
      const b = document.querySelector('#source-body .src-code').getBoundingClientRect();
      return r.top >= b.top - 1 && r.bottom <= b.bottom + 1;
    }"""
    for state in ("wrapped", "unwrapped"):
        page.click("#source-body .src-wrap")
        page.wait_for_timeout(50)
        check(page.evaluate(in_view), f"source: {state}, the selected line is out of view")
        if state == "wrapped":
            narrow = page.evaluate("""() => {
              const b = document.querySelector('#source-body .src-code').clientWidth;
              return [...document.querySelectorAll('#source-body .src-line .code')].filter((c) => c.getBoundingClientRect().width < 0.7 * b).length;
            }""")
            check(narrow == 0, f"source: {narrow} wrapped lines use under 70% of the panel")
    guard = page.locator("#source-body .chip.guard").first
    guard.focus()
    text = page.inner_text("#prov-pop")
    check("Guard " in text and "tb_soc.dut.u_core." in text and " ps" in text, f"source: a guard's tooltip says {text!r}")
    page.close()
    print("ok   source: wrapping keeps the selected line and the width; guards name their signals' records")


def trace_port(page, name, time):
    """Trace a port of the edges fixture at `time`, with the visible controls."""
    page.click(f'svg.diagram g.badge[data-path="edges.{name}"]')
    page.wait_for_selector("#trace-body .tr-head")
    step = inspect_at(page, time)
    check(step["path"] == f"edges.{name}", f"edges: traced {step['path']}, want {name}")
    return step


def test_candidate_edges(br):
    """A register that no edge certainly loaded whole lists its candidate
    edges and claims no load. The sources beside the one candidate with a time
    are sampled just before it; with two, nothing but the step's time is known."""
    page = br.open("edges")

    def candidates(name, time, want):
        step = trace_port(page, name, time)
        check(step["load"] is None, f"edges: the engine names a load of {name}")
        heads = page.locator("#trace-body .tr-body > h4").all_inner_texts()
        body = page.inner_text("#trace-body")
        check("Load" not in heads and "load branch applied" not in body, f"edges: {name} has no certain load, the panel says {heads}")
        got = [" | ".join(t.split("\n")) for t in page.locator("#trace-body .load-candidates li").all_inner_texts()]
        check(got == want, f"edges: candidates of {name} at {time}: {got}, want {want}")

    def sources_at(name, time, value):
        a = page.locator("#source-body .src-line.hit .ann[aria-label^='clk_a = ']")
        prov = a.get_attribute("data-prov")
        check(a.inner_text() == value and f"tb.dut.clk_a at {time} ns" in prov, f"edges: beside {name}, clk_a is {a.inner_text()} from {prov!r}, want {value} at {time} ns")

    candidates("two", 20, [
        "candidate edge posedge clk_a at 5 ns | Signal edges.clk_a",
        "candidate edge posedge clk_b at 15 ns | Signal edges.clk_b",
    ])
    sources_at("two", 20, "0")
    candidates("part", 8, ["candidate edge posedge clk_a at 5 ns | Signal edges.clk_a | Certainly loaded bits [0]"])
    sources_at("part", 4, "0")
    check("Written in parts" in page.inner_text("#trace-body"), "edges: part is certain in the bits it names, the panel does not say so")
    candidates("gated", 28, ["candidate edge posedge clk_a iff en: time not known"])
    page.close()
    print("ok   candidate edges: two, one with its bits, and one without a time, none shown as the load; sources just before the only one")


def test_source_columns(br):
    """The engine's columns count UTF-8 bytes: the exact guard and statement
    are marked after a comment outside ASCII, which is shown whole."""
    page = br.open("edges")
    step = trace_port(page, "kept", 28)
    hit = page.locator("#source-body .src-line.hit")
    for what, want, src in ((".in-guard", "en && !hold", step["branch"][0]["source"]), (".in-span", "kept <= a;", step["source"])):
        line = page.evaluate("(f) => window.circus.design.graph.files[f]", src["file"]).split("\n")[src["line"] - 1]
        check(line.encode()[src["column"] - 1:src["end_column"] - 1].decode() == want, f"edges: the engine's range of {want!r} moved")
        got = "".join(hit.locator(what).all_text_contents())
        check(got == want, f"edges: {what} marks {got!r}, want {want!r}")
    split = hit.locator(".code span").evaluate_all("ns => ns.filter((n) => !n.textContent.isWellFormed()).length")
    check(split == 0, f"edges: {split} halves of a character are drawn apart")
    page.close()
    print("ok   source columns: guard and statement marked exactly after non-ASCII text")


def test_no_wave_hint(br):
    """Without a waveform, the hint to open one covers no part of the diagram."""
    page = br.open("clean")
    page.evaluate("document.body.classList.add('no-wave')")
    hint, stage = page.locator(".wave-hint").bounding_box(), page.locator("#stage .stage").bounding_box()
    check(hint and hint["y"] >= stage["y"] + stage["height"] - 1, f"no waveform: the hint at {hint} covers the stage {stage}")
    page.close()
    print("ok   no waveform: the hint lies below the diagram")


def test_keyboard(br):
    """(B10) Space and Enter act; arrows step only on the stage or stepper and
    keep focus on the same value; "open" opens in one click; panels collapse."""
    page = br.open("clean")
    goto_cycle(page, 5)
    badge = 'svg.diagram g.badge[data-path="soc.gpio_out"]'
    page.focus(badge)
    page.keyboard.press("ArrowRight")
    check(cycle_of(page) == 6, f"keyboard: ArrowRight on a value gave {readout(page)!r}")
    check(page.evaluate("document.activeElement.dataset.path") == "soc.gpio_out", "keyboard: focus lost across the redraw")
    page.keyboard.press("Space")
    page.wait_for_selector("#trace-body .tr-head")
    check(current_step(page)["path"] == "soc.gpio_out", "keyboard: Space did not trace the focused value")
    page.focus("#trace-body .tr-clear")
    page.keyboard.press("ArrowRight")
    check(cycle_of(page) == 6, "keyboard: ArrowRight in the trace panel stepped the run")
    page.keyboard.press("Enter")
    check(hist_len(page) == 0, "keyboard: Enter on Clear trace")
    page.click('svg.diagram g.node[data-id="core"] .open-chip')
    page.wait_for_selector("svg.diagram.level-register")
    check(view_key(page) == DATAPATH, "keyboard: one click on open did not open the datapath")
    w0 = page.locator(".stage").bounding_box()["width"]
    page.click("#collapse-inspect")
    page.click("#collapse-side")
    w1 = page.locator(".stage").bounding_box()["width"]
    check(w1 > w0 + 400, f"panels: collapsing both gave the diagram {w1:.0f}px (was {w0:.0f})")
    page.click("#collapse-inspect")
    page.click("#collapse-side")
    page.focus("#resize-inspect")
    page.keyboard.press("ArrowRight")
    w2 = page.locator(".inspect").bounding_box()["width"]
    page.keyboard.press("ArrowLeft")
    page.keyboard.press("ArrowLeft")
    check(page.locator(".inspect").bounding_box()["width"] > w2, "panels: the inspector resize handle does not resize")
    page.close()
    print(f"ok   keyboard: Space, Enter, arrows scoped and focus kept, one-click open; panels collapse ({w0:.0f} -> {w1:.0f}px) and resize")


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


# ---------- spectrum-soc ----------

def samples(page, path, times):
    return page.evaluate("([p, ts]) => ts.map(t => window.circus.engine.values([p], t)[0].value)", [path, times])


def first_wrong(page, clean, path, until):
    """The first sample, just before a cycle's edge, at which path differs
    from the clean run, up to until."""
    ts = [t - 1 for t in page.evaluate("window.circus.times") if 0 < t <= until] + [until]
    ts = sorted(set(ts))
    for t, a, b in zip(ts, samples(page, path, ts), samples(clean, path, ts)):
        if a != b:
            return t
    return None


def walk_first_wrong(page, clean, until=None, limit=120):
    """Follow the trace back with the visible controls only, as
    tests/spectrum.rs does: of the inputs that differ from the clean run, step
    back to the one that went wrong first, and when it went wrong earlier than
    the step shows, inspect it at that time with the time field. The clean
    run only decides what to click. Returns the steps of the causal walk."""
    step = current_step(page)
    walk = [step]
    while step["path"] != until:
        cands = [("held", i) for i in (step.get("held") or {}).get("inputs", [])] + [("inputs", i) for i in step.get("inputs") or []]
        wrong = [(w, i) for w, i in cands if clean_value(clean, i["path"], i["time"]) != i["value"]]
        picks = sorted((t, i["path"], w, k) for k, (w, i) in enumerate(wrong) if (t := first_wrong(page, clean, i["path"], i["time"])) is not None)
        if not picks:
            break
        t, path, where, k = picks[0]
        step = click_step_back(page, wrong[k][1], where)
        if t != step["time"]:
            step = inspect_at(page, t)
        walk.append(step)
        check(at(page) < limit, f"walk did not end within {limit} history entries")
    return walk


def spectrum_walk(br, clean, bug, expect):
    """(B3) The documented Spectrum walks, through visible controls only."""
    page = br.open(bug)
    goto_cycle(page, first_difference(page, clean, "soc.gpio_out"))
    page.click('svg.diagram g.badge[data-path="soc.gpio_out"]')
    page.wait_for_selector("#trace-body .tr-head")
    walk = walk_first_wrong(page, clean)
    last = walk[-1]
    check((last["path"], last["element"]) == (expect["path"], expect["element"]), f"{bug}: walk ended at {last['path']} ({last['element']}) @{last['time']}")
    check(last["source"]["file"] == "rtl/core.sv", f"{bug}: last source {last['source']}")
    check(page.inner_text("#source-body .src-file").startswith("rtl/core.sv:"), f"{bug}: source panel {page.inner_text('#source-body .src-file')!r}")
    entries = hist_len(page)
    page.close()
    print(f"ok   spectrum {bug}: {len(walk)} causal steps, {entries} history entries; ends at {last['path']} {last['source']['file']}:{last['source']['line']}")


def test_clock_switch(br):
    """(B2) Changing the clock keeps the physical time and restarts the trace there, saying so."""
    page = br.open("clean")
    clocks = page.evaluate("window.circus.clocks.map(c => c.path)")
    check(len(clocks) >= 2, f"clock switch: only clocks {clocks}")
    goto_cycle(page, 45)
    t0 = page.evaluate("window.circus.time")
    page.click('svg.diagram g.badge[data-path="soc.gpio_out"]')
    page.wait_for_selector("#trace-body .tr-head")
    page.select_option("#clock", clocks[1])
    t1 = page.evaluate("window.circus.time")
    io_edges = page.evaluate("window.circus.times")
    check(t1 <= t0 and not any(t1 < e <= t0 for e in io_edges), f"clock switch: {t0} became {t1}, not the latest {clocks[1]} edge at or before it")
    step = current_step(page)
    check(step["time"] == t1 and step["path"] == "soc.gpio_out", f"clock switch: trace at {step['path']} @{step['time']}, run at {t1}")
    check(page.evaluate("window.circus.shownTime") == t1, "clock switch: diagram and trace at different times")
    if t1 != t0:
        check("started again" in page.inner_text("#status"), f"clock switch: status {page.inner_text('#status')!r}")
    check_values(page, "clock switch", t1)
    page.select_option("#clock", clocks[0])
    t2 = page.evaluate("window.circus.time")
    check(t2 <= t1, f"clock switch back: {t1} became {t2}")
    page.close()
    print(f"ok   clock switch: {t0} on {clocks[0]} -> {t1} on {clocks[1]} -> {t2}; trace restarted at the run time")


def test_spectrum_findings(br):
    """(B8) Not-checked and not-applicable entries are collapsed and grouped
    per rule, each listed only when the engine reports some; findings stay listed."""
    page = br.open("clean")
    for cls, key in (("not-checked", "not_checked"), ("not-applicable", "not_applicable")):
        n = page.evaluate(f"(window.circus.design.check.{key} || []).length")
        box = page.locator(f"#findings details.{cls}")
        if n:
            check(box.count() == 1 and box.get_attribute("open") is None, f"spectrum clean: {cls} list missing or open")
            check(box.locator("details.nc-rule").count() >= 1, f"spectrum clean: {cls} not grouped by rule")
        else:
            check(box.count() == 0, f"spectrum clean: an empty {cls} list is shown")
    check(page.evaluate("(window.circus.design.check.not_applicable || []).length") > 0, "spectrum clean: no not-applicable entries to show")
    page.close()
    page = br.open("cdc-bridge-bypassed")
    n = int(page.inner_text("#findings-count"))
    check(n >= 1, "cdc-bridge-bypassed: no findings")
    first = page.locator("#findings .finding").first
    check(first.is_visible(), "cdc-bridge-bypassed: first finding not visible")
    # An element with several findings has one mark that counts them all.
    per = {}
    for f in page.evaluate("window.circus.design.check.findings"):
        if f["element"]:
            per[f["element"]] = per.get(f["element"], 0) + 1
    many = [e for e, k in per.items() if k > 1]
    check(many, "cdc-bridge-bypassed: no element has several findings")
    for el, k in sorted(per.items()):
        mark = page.locator(f'svg.diagram g.finding-mark[data-element="{el}"]')
        check(mark.count() == 1, f"cdc-bridge-bypassed: {mark.count()} marks on {el}")
        check(mark.locator("text").text_content() == (str(k) if k > 1 else "!"), f"cdc-bridge-bypassed: the mark on {el} does not count its {k} findings")
        check(mark.locator("title").text_content().count("\n") == k - 1, f"cdc-bridge-bypassed: the mark on {el} does not name its {k} findings")
        mark.click()
        cur = page.locator("#findings .finding.cur")
        check(cur.count() == k and set(cur.evaluate_all("ns => ns.map((n) => n.dataset.element)")) == {el}, f"cdc-bridge-bypassed: the mark on {el} selected {cur.count()} findings, want {k}")
        check(cur.first.is_visible(), f"cdc-bridge-bypassed: {el}'s first finding is not shown")
    page.close()
    print(f"ok   spectrum findings: not checked and not applicable collapsed and grouped; {n} findings listed; one mark per element, {', '.join(f'{per[e]} on {e}' for e in sorted(many))}")


SPECTRUM_BUGS = {
    "forward-ex-disconnected": {"path": "soc.u_core.fwd_a", "element": "comb"},
    "ex-reset-polarity": {"path": "soc.u_core.u_ex.n_rst", "element": "port"},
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
    args = sys.argv[1:]
    example = "minisoc"
    if "--example" in args:
        i = args.index("--example")
        example = args[i + 1]
        del args[i:i + 2]
    if len(args) != 1 or example not in ("minisoc", "spectrum-soc"):
        sys.exit("usage: e2e.py PAGES_DIR [--example minisoc|spectrum-soc]")
    steps = {}
    errors = []
    with sync_playwright() as pw:
        br = Browser(pw, args[0])
        if example == "minisoc":
            for name in ("clean", "alu-op", "reset-polarity", "swapped-bundle"):
                run(f"render {name}", test_render, br, name)
            run("stepping", test_stepping, br)
            run("findings", test_findings, br)
            run("waveform replacement", test_wave_replacement, br)
            run("provenance", test_provenance, br)
            run("bundle", test_bundle, br)
            clean = br.open("clean")
            for bug, expect in BUGS.items():
                steps[bug] = run(f"trace {bug}", trace_bug, br, clean, bug, expect)
            run("history", test_history, br, clean)
            run("clicked time", test_clicked_time, br)
            run("tooltip", test_tooltip_follows, br)
            run("source panel", test_source_panel, br)
            run("candidate edges", test_candidate_edges, br)
            run("source columns", test_source_columns, br)
            run("no-waveform hint", test_no_wave_hint, br)
        else:
            run("clock switch", test_clock_switch, br)
            run("spectrum findings", test_spectrum_findings, br)
            clean = br.open("clean")
            for bug, expect in SPECTRUM_BUGS.items():
                run(f"spectrum {bug}", spectrum_walk, br, clean, bug, expect)
        br.close()
        errors += br.errors
        if example == "minisoc":
            # The laptop screen, dark: keyboard, focus and panels.
            br = Browser(pw, args[0], "dark", LAPTOP)
            run("keyboard 1280x800", test_keyboard, br)
            br.close()
            errors += br.errors
    for e in errors:
        failures.append(e)
        print(f"FAIL {e}")
    if steps:
        print("steps per bug: " + ", ".join(f"{b} {n if n else 'not run to the end'}" for b, n in steps.items()))
    if failures:
        print(f"{len(failures)} failure(s)")
        sys.exit(1)
    print("all checks passed")


if __name__ == "__main__":
    main()
