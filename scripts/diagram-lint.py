#!/usr/bin/env python3
"""Geometry lint for Circus .drawio pages.

    python3 scripts/diagram-lint.py [--quiet] [--json] FILE.drawio...

Routes every connector the way the Circus loader does
(crates/circus-core/src/diagram/route.rs) and reports, per page:

  overlap    two blocks, or a block and a note, overlap (a pipeline bar
             is a block: nothing may be drawn on it)
  through    a wire runs through a block that is not one of its ends; a
             wire may cross a pipeline bar (kind bar) straight through in
             the direction of flow (left to right, or top to bottom for a
             horizontal bar), which is how a page shows a register boundary
  collinear  two wires of different source signals share a stretch of line
  gap        two blocks closer than 60 units vertically or 40 horizontally
  tagroom    none of the wires that carry one signal out of one block has a
             spot beside it for an 84x18 value tag that is clear of blocks,
             notes and wires of other signals
  font       a labelled cell uses a font smaller than 12

The clearances are what the view needs to place its values. 60 units hold the
three value rows a block shows above or below itself. Side by side, 40 units
hold two wire lanes; whether a value also fits there is tagroom's question,
which an 84-unit gap (a whole 32-bit tag on every wire) answered by spreading
the page until no value could be read. Wires of one signal from one block show
the same value, so one spot is enough; the view shows the value once for wires
that leave the block at the same point.
viewer/test/layout.py checks the placement itself: no value may be left
without a place.

A wire's source signal is the first name of its rtl data. Wires of the same
signal may share a trunk. Crossings are counted (once per point and pair
of signals) but are not errors.
Prints one line per problem and a count per check; exits 1 when any check
fails. The lint reads geometry only and never changes a file. It is a
layout aid for the examples and drafts, not part of `circus check`.
"""

import base64
import json
import re
import sys
import urllib.parse
import xml.etree.ElementTree as ET
import zlib

VGAP = 60.0  # vertical clearance between stacked blocks: three value rows
HGAP = 40.0  # horizontal clearance between side-by-side blocks: two wire lanes
TAG_W, TAG_H, TAG_OFF = 84.0, 18.0, 4.0
MIN_FONT = 12.0
STUB = 20.0
EPS = 1e-6


# ------------------------------------------------------------ reading


def style_map(s):
    out = {}
    for part in (s or "").split(";"):
        if not part:
            continue
        k, _, v = part.partition("=")
        out[k.strip()] = v.strip() if _ else ""
    return out


def models(path):
    root = ET.parse(path).getroot()
    for d in root.iter("diagram"):
        m = d.find("mxGraphModel")
        if m is None and (d.text or "").strip():
            raw = zlib.decompress(base64.b64decode(d.text.strip()), -15)
            m = ET.fromstring(urllib.parse.unquote(raw.decode()))
        if m is not None:
            yield d.get("name") or d.get("id") or "?", m


class Cell:
    def __init__(self, el):
        if el.tag in ("object", "UserObject"):
            inner = el.find("mxCell")
            inner = el if inner is None else inner
            self.data = dict(el.attrib)
            self.label = el.get("label", "")
        else:
            inner = el
            self.data = {}
            self.label = el.get("value", "")
        self.id = el.get("id") or inner.get("id") or ""
        self.parent = inner.get("parent")
        self.style = style_map(inner.get("style"))
        self.vertex = inner.get("vertex") == "1"
        self.edge = inner.get("edge") == "1"
        self.source = inner.get("source")
        self.target = inner.get("target")
        g = inner.find("mxGeometry")
        f = lambda e, k: float(e.get(k, 0) or 0)
        self.x = self.y = self.w = self.h = 0.0
        self.relative = False
        self.points, self.spoint, self.tpoint = [], None, None
        if g is not None:
            self.x, self.y, self.w, self.h = f(g, "x"), f(g, "y"), f(g, "width"), f(g, "height")
            self.relative = g.get("relative") == "1"
            for c in g:
                if c.tag == "mxPoint" and c.get("as") == "sourcePoint":
                    self.spoint = (f(c, "x"), f(c, "y"))
                elif c.tag == "mxPoint" and c.get("as") == "targetPoint":
                    self.tpoint = (f(c, "x"), f(c, "y"))
                elif c.tag == "Array" and c.get("as") == "points":
                    self.points = [(f(p, "x"), f(p, "y")) for p in c if p.tag == "mxPoint"]


# ------------------------------------------------------------ routing (route.rs)


def center(r):
    return (r[0] + r[2] / 2, r[1] + r[3] / 2)


def num(style, k):
    try:
        return float(style[k])
    except (KeyError, ValueError):
        return None


SIDES = {"N": (0, -1), "S": (0, 1), "E": (1, 0), "W": (-1, 0)}


def horiz(s):
    return s in "EW"


def anchor_style(style, source, target):
    """route.rs anchor_style: fixed points turn with a shape's direction
    unless the shape's style sets anchorPointDirection=0."""
    out = dict(style)
    for prefix, shape in (("exit", source), ("entry", target)):
        if shape is None or shape.get("anchorPointDirection") == "0":
            continue
        fx, fy = num(style, prefix + "X"), num(style, prefix + "Y")
        if fx is None or fy is None:
            continue
        dx = num(style, prefix + "Dx") or 0.0
        dy = num(style, prefix + "Dy") or 0.0
        turned = {
            "south": (1 - fy, fx, -dy, dx),
            "west": (1 - fx, 1 - fy, -dx, -dy),
            "north": (fy, 1 - fx, dy, -dx),
        }.get(shape.get("direction"))
        if turned is None:
            continue
        for k, v in zip(("X", "Y", "Dx", "Dy"), turned):
            out[prefix + k] = str(v)
    return out


def fixed(style, prefix, r):
    fx, fy = num(style, prefix + "X"), num(style, prefix + "Y")
    if fx is None or fy is None:
        return None
    dx = num(style, prefix + "Dx") or 0.0
    dy = num(style, prefix + "Dy") or 0.0
    p = (r[0] + fx * r[2] + dx, r[1] + fy * r[3] + dy)
    cands = [(fx, "W"), (1 - fx, "E"), (fy, "N"), (1 - fy, "S")]
    best = cands[0]
    for c in cands[1:]:
        if c[0] < best[0]:
            best = c
    return p, best[1]


def border(r, toward):
    c = center(r)
    dx, dy = toward[0] - c[0], toward[1] - c[1]
    if dx == 0 and dy == 0:
        return c
    tx = (r[2] / 2) / abs(dx) if dx else float("inf")
    ty = (r[3] / 2) / abs(dy) if dy else float("inf")
    t = min(tx, ty, 1.0)
    return (c[0] + dx * t, c[1] + dy * t)


def facing(r, toward):
    c = center(r)
    dx = (toward[0] - c[0]) / max(r[2], 1)
    dy = (toward[1] - c[1]) / max(r[3], 1)
    if abs(dx) >= abs(dy):
        return "E" if dx >= 0 else "W"
    return "S" if dy >= 0 else "N"


def side_mid(r, s):
    c = center(r)
    return {"N": (c[0], r[1]), "S": (c[0], r[1] + r[3]), "E": (r[0] + r[2], c[1]), "W": (r[0], c[1])}[s]


def term_center(t):
    return center(t[1]) if t[0] == "shape" else t[1]


def port(style, prefix, t, toward, align):
    if t[0] == "point":
        p = t[1]
        dx, dy = toward[0] - p[0], toward[1] - p[1]
        if abs(dx) >= abs(dy):
            return p, ("E" if dx >= 0 else "W")
        return p, ("S" if dy >= 0 else "N")
    r = t[1]
    f = fixed(style, prefix, r)
    if f:
        return f
    s = facing(r, toward)
    p = list(side_mid(r, s))
    if align is not None:
        if horiz(s) and r[1] <= align[1] <= r[1] + r[3]:
            p[1] = align[1]
        elif not horiz(s) and r[0] <= align[0] <= r[0] + r[2]:
            p[0] = align[0]
    return tuple(p), s


def add(a, s, k):
    d = SIDES[s]
    return (a[0] + d[0] * k, a[1] + d[1] * k)


def ahead(p, s, c):
    d = SIDES[s]
    return (c[0] - p[0]) * d[0] + (c[1] - p[1]) * d[1] >= 0


def orth_direct(style, src, dst):
    sc, tc = term_center(src), term_center(dst)
    sf = src[0] == "shape" and fixed(style, "exit", src[1]) is not None
    df = dst[0] == "shape" and fixed(style, "entry", dst[1]) is not None
    if src[0] == "shape" and dst[0] == "shape" and not sf and not df:
        a, b = src[1], dst[1]
        lo, hi = max(a[1], b[1]), min(a[1] + a[3], b[1] + b[3])
        if lo <= hi and (a[0] + a[2] <= b[0] or b[0] + b[2] <= a[0]):
            y = (lo + hi) / 2
            return [(a[0] + a[2], y), (b[0], y)] if a[0] + a[2] <= b[0] else [(a[0], y), (b[0] + b[2], y)]
        lo, hi = max(a[0], b[0]), min(a[0] + a[2], b[0] + b[2])
        if lo <= hi and (a[1] + a[3] <= b[1] or b[1] + b[3] <= a[1]):
            x = (lo + hi) / 2
            return [(x, a[1] + a[3]), (x, b[1])] if a[1] + a[3] <= b[1] else [(x, a[1]), (x, b[1] + b[3])]
    p0, s0 = port(style, "exit", src, tc, None)
    p1, s1 = port(style, "entry", dst, sc, None)
    q0, q1 = add(p0, s0, STUB), add(p1, s1, STUB)
    bottom = lambda t: t[1][1] + t[1][3] if t[0] == "shape" else t[1][1]
    right = lambda t: t[1][0] + t[1][2] if t[0] == "shape" else t[1][0]
    if horiz(s0) and horiz(s1):
        fac = (s0 == "E" and s1 == "W" and q0[0] <= q1[0]) or (s0 == "W" and s1 == "E" and q0[0] >= q1[0])
        if fac:
            mx = (p0[0] + p1[0]) / 2
            return [p0, (mx, p0[1]), (mx, p1[1]), p1]
        if s0 == s1:
            x = max(q0[0], q1[0]) if s0 == "E" else min(q0[0], q1[0])
            return [p0, (x, p0[1]), (x, p1[1]), p1]
        y = max(bottom(src), bottom(dst)) + STUB
        return [p0, q0, (q0[0], y), (q1[0], y), q1, p1]
    if not horiz(s0) and not horiz(s1):
        fac = (s0 == "S" and s1 == "N" and q0[1] <= q1[1]) or (s0 == "N" and s1 == "S" and q0[1] >= q1[1])
        if fac:
            my = (p0[1] + p1[1]) / 2
            return [p0, (p0[0], my), (p1[0], my), p1]
        if s0 == s1:
            y = max(q0[1], q1[1]) if s0 == "S" else min(q0[1], q1[1])
            return [p0, (p0[0], y), (p1[0], y), p1]
        x = max(right(src), right(dst)) + STUB
        return [p0, q0, (x, q0[1]), (x, q1[1]), q1, p1]
    if horiz(s0):
        c = (p1[0], p0[1])
        if ahead(p0, s0, c) and ahead(p1, s1, c):
            return [p0, c, p1]
        return [p0, q0, (q0[0], q1[1]), q1, p1]
    c = (p0[0], p1[1])
    if ahead(p0, s0, c) and ahead(p1, s1, c):
        return [p0, c, p1]
    return [p0, q0, (q1[0], q0[1]), q1, p1]


def orthogonal(style, src, dst, wps):
    if not wps:
        return orth_direct(style, src, dst)
    p0, s0 = port(style, "exit", src, wps[0], wps[0])
    p1, s1 = port(style, "entry", dst, wps[-1], wps[-1])
    pts = [p0]
    h = horiz(s0)
    targets = list(wps) + [p1]
    n = len(targets)
    for i, b in enumerate(targets):
        a = pts[-1]
        if a[0] != b[0] and a[1] != b[1]:
            hf = (not horiz(s1)) if i == n - 1 else h
            pts.append((b[0], a[1]) if hf else (a[0], b[1]))
            h = hf
        else:
            h = a[0] == b[0]
        pts.append(b)
    return pts


def straight(style, src, dst, wps):
    sf = fixed(style, "exit", src[1])[0] if src[0] == "shape" and fixed(style, "exit", src[1]) else (src[1] if src[0] == "point" else None)
    df = fixed(style, "entry", dst[1])[0] if dst[0] == "shape" and fixed(style, "entry", dst[1]) else (dst[1] if dst[0] == "point" else None)
    nxt = wps[0] if wps else (df if df else term_center(dst))
    start = sf if sf else border(src[1], nxt)
    prev = wps[-1] if wps else start
    if not wps and sf is None:
        prev = term_center(src)
    end = df if df else border(dst[1], prev)
    return [start] + list(wps) + [end]


def simplify(pts):
    out = []
    for p in pts:
        if out and out[-1] == p:
            continue
        if len(out) >= 2:
            a, b = out[-2], out[-1]
            col = (a[0] == b[0] == p[0]) or (a[1] == b[1] == p[1])
            between = (b[0] - a[0]) * (p[0] - b[0]) >= 0 and (b[1] - a[1]) * (p[1] - b[1]) >= 0
            if col and between:
                out.pop()
        out.append(p)
    return out


def route(style, src, dst, wps):
    if style.get("edgeStyle") == "orthogonalEdgeStyle":
        return simplify(orthogonal(style, src, dst, wps))
    return simplify(straight(style, src, dst, wps))


# ------------------------------------------------------------ page model


# The kind a text page's box has by the first word of its text (docs/text-pages.md).
TEXT_KINDS = {"module": "module", "sync": "sync", "input": "port", "output": "port", "interface": "omit", "omit": "omit"}


def read_text_kinds(cells):
    """On a text page, gives each cell the kind its text states."""
    words = {c.id: re.sub(r"<[^>]*>", " ", c.label).split() for c in cells if c.vertex}
    if any("kind" in c.data for c in cells) or not any(len(w) > 1 and w[0] in ("module", "interface") for w in words.values()):
        return
    for c in cells:
        kind = TEXT_KINDS.get((words.get(c.id) or [""])[0])
        if kind:
            c.data["kind"] = kind


class Page:
    def __init__(self, name, model):
        self.name = name
        root = model.find("root")
        cells = [Cell(el) for el in root if el.tag in ("mxCell", "object", "UserObject")]
        read_text_kinds(cells)
        by_id = {c.id: c for c in cells}
        root_id = next((c.id for c in cells if c.parent is None), "0")
        layers = {c.id for c in cells if c.parent == root_id}

        def origin(cid, depth=0):
            c = by_id.get(cid)
            if c is None or not c.vertex or c.relative or depth > 64:
                return (0.0, 0.0)
            o = origin(c.parent, depth + 1) if c.parent else (0.0, 0.0)
            return (o[0] + c.x, o[1] + c.y)

        self.rect = {}
        for c in cells:
            if c.vertex and not c.relative:
                o = origin(c.id)
                self.rect[c.id] = (o[0], o[1], c.w, c.h)
        self.cells = cells
        # Blocks: kind data other than omit. Notes: omissions and labelled
        # decorations. Frames: decorations that hold a block.
        self.blocks, self.notes, self.frames = {}, {}, {}
        for c in cells:
            if not c.vertex or c.id == root_id or c.id in layers or c.relative:
                continue
            if c.parent in by_id and by_id[c.parent].edge:
                continue
            r = self.rect[c.id]
            kind = c.data.get("kind", "").strip()
            if kind and kind != "omit":
                self.blocks[c.id] = r
            elif kind == "omit" or c.label.strip():
                self.notes[c.id] = r
            else:
                self.frames[c.id] = r
        for nid, r in list(self.notes.items()):
            if any(contains(r, b) for b in self.blocks.values()):
                self.frames[nid] = self.notes.pop(nid)
        # A frame's heading occupies its top left corner.
        for fid, r in self.frames.items():
            label = by_id[fid].label.strip()
            if label:
                self.notes[fid + "#heading"] = (r[0] + 8, r[1] + 4, min(r[2] - 16, 8.0 * len(label) + 16), 28.0)
        self.kind = {c.id: c.data.get("kind", "") for c in cells}
        self.edges = []
        for c in cells:
            if not c.edge:
                continue
            o = origin(c.parent) if c.parent else (0.0, 0.0)
            sh = lambda p: (p[0] + o[0], p[1] + o[1])

            def term(glued, free):
                if glued in self.rect:
                    return ("shape", self.rect[glued])
                return ("point", sh(free)) if free else None

            s, t = term(c.source, c.spoint), term(c.target, c.tpoint)
            wps = [sh(p) for p in c.points]
            shape_style = lambda glued: by_id[glued].style if glued in by_id else None
            style = anchor_style(c.style, shape_style(c.source), shape_style(c.target))
            pts = route(style, s, t, wps) if s and t else wps
            rtl = c.data.get("rtl", "").split()
            signal = rtl[0] if rtl else "@" + (c.source or c.id)
            self.edges.append({"id": c.id, "src": c.source, "dst": c.target, "signal": signal, "pts": pts})


def contains(outer, inner):
    return (
        outer[0] <= inner[0]
        and outer[1] <= inner[1]
        and inner[0] + inner[2] <= outer[0] + outer[2]
        and inner[1] + inner[3] <= outer[1] + outer[3]
        and (outer[2] > inner[2] or outer[3] > inner[3])
    )


def inter(a, b, eps=EPS):
    """Whether two rectangles share area (touching does not count)."""
    return a[0] + eps < b[0] + b[2] and b[0] + eps < a[0] + a[2] and a[1] + eps < b[1] + b[3] and b[1] + eps < a[1] + a[3]


def seg_hits_rect(p, q, r, inset=1.0):
    """Whether an axis-aligned segment passes through the inside of r."""
    x0, y0, x1, y1 = r[0] + inset, r[1] + inset, r[0] + r[2] - inset, r[1] + r[3] - inset
    if x0 >= x1 or y0 >= y1:
        return False
    if p[1] == q[1]:
        lo, hi = sorted((p[0], q[0]))
        return y0 < p[1] < y1 and lo < x1 and hi > x0
    if p[0] == q[0]:
        lo, hi = sorted((p[1], q[1]))
        return x0 < p[0] < x1 and lo < y1 and hi > y0
    # Diagonal: sample.
    for i in range(1, 64):
        t = i / 64
        x, y = p[0] + (q[0] - p[0]) * t, p[1] + (q[1] - p[1]) * t
        if x0 < x < x1 and y0 < y < y1:
            return True
    return False


def segments(e):
    return [(e["pts"][i], e["pts"][i + 1]) for i in range(len(e["pts"]) - 1)]


def font(c):
    try:
        return float(c.style.get("fontSize", "12"))
    except ValueError:
        return 12.0


def lint(page):
    probs = []
    add_p = lambda check, msg: probs.append((check, msg))
    blocks, notes = page.blocks, page.notes
    solid = list(blocks.items()) + list(notes.items())
    ids = sorted(k for k, _ in solid)
    allr = dict(solid)
    # overlap
    for i, a in enumerate(ids):
        for b in ids[i + 1 :]:
            if a in notes and b in notes:
                continue
            if inter(allr[a], allr[b]):
                add_p("overlap", f"{a} {fmt(allr[a])} overlaps {b} {fmt(allr[b])}")
    # through
    for e in page.edges:
        for bid in sorted(allr):
            if bid in (e["src"], e["dst"]):
                continue
            for p, q in segments(e):
                if seg_hits_rect(p, q, allr[bid]):
                    if page.kind.get(bid) == "bar" and crosses_forward(p, q, allr[bid]):
                        continue
                    add_p("through", f"{e['id']} runs through {bid} at {fmtp(p)}-{fmtp(q)}")
                    break
    # collinear and crossings
    segs = [(e, p, q) for e in page.edges for p, q in segments(e)]
    crossings = set()
    for i in range(len(segs)):
        e1, p1, q1 = segs[i]
        for j in range(i + 1, len(segs)):
            e2, p2, q2 = segs[j]
            if e1 is e2:
                continue
            ov = collinear_overlap(p1, q1, p2, q2)
            if ov > EPS and e1["signal"] != e2["signal"]:
                a, b = sorted((e1["id"], e2["id"]))
                add_p("collinear", f"{a} and {b} share {ov:g} units at {fmtp(p1)}-{fmtp(q1)}")
            elif ov <= EPS and crosses(p1, q1, p2, q2) and e1["signal"] != e2["signal"]:
                at = (p2[0], p1[1]) if p1[1] == q1[1] else (p1[0], p2[1])
                crossings.add((at, tuple(sorted((e1["signal"], e2["signal"])))))
    # gap
    bids = sorted(blocks)
    for i, a in enumerate(bids):
        for b in bids[i + 1 :]:
            ra, rb = blocks[a], blocks[b]
            if inter(ra, rb):
                continue
            xov = ra[0] < rb[0] + rb[2] and rb[0] < ra[0] + ra[2]
            yov = ra[1] < rb[1] + rb[3] and rb[1] < ra[1] + ra[3]
            if xov:
                g = max(rb[1] - (ra[1] + ra[3]), ra[1] - (rb[1] + rb[3]))
                if g < VGAP:
                    add_p("gap", f"{a} and {b} are {g:g} apart vertically (want {VGAP:g})")
            elif yov:
                g = max(rb[0] - (ra[0] + ra[2]), ra[0] - (rb[0] + rb[2]))
                if g < HGAP:
                    add_p("gap", f"{a} and {b} are {g:g} apart horizontally (want {HGAP:g})")
    # tagroom
    fans = {}
    for e in page.edges:
        fans.setdefault((e["src"] or e["id"], e["signal"]), []).append(e)
    for fan in fans.values():
        if not any(tag_room(e, page, allr) for e in fan):
            who = ", ".join(sorted(e["id"] for e in fan))
            add_p("tagroom", f"{who}: no clear {TAG_W:g}x{TAG_H:g} spot for the value tag of {fan[0]['signal']}")
    # font
    for c in page.cells:
        if c.vertex or c.edge:
            if c.label.strip() and font(c) < MIN_FONT:
                add_p("font", f"{c.id} uses fontSize {font(c):g}")
    return probs, len(crossings)


def crosses_forward(p, q, bar):
    """A segment that crosses a bar from one long side to the other, with the flow."""
    x, y, w, h = bar
    if h >= w:
        return p[1] == q[1] and y < p[1] < y + h and p[0] <= x and q[0] >= x + w
    return p[0] == q[0] and x < p[0] < x + w and p[1] <= y and q[1] >= y + h


def collinear_overlap(p1, q1, p2, q2):
    if p1[1] == q1[1] == p2[1] == q2[1]:
        a = sorted((p1[0], q1[0]))
        b = sorted((p2[0], q2[0]))
    elif p1[0] == q1[0] == p2[0] == q2[0]:
        a = sorted((p1[1], q1[1]))
        b = sorted((p2[1], q2[1]))
    else:
        return 0.0
    return min(a[1], b[1]) - max(a[0], b[0])


def crosses(p1, q1, p2, q2):
    h1, h2 = p1[1] == q1[1], p2[1] == q2[1]
    if h1 == h2:
        return False
    if not h1:
        p1, q1, p2, q2 = p2, q2, p1, q1
    x0, x1 = sorted((p1[0], q1[0]))
    y0, y1 = sorted((p2[1], q2[1]))
    return x0 < p2[0] < x1 and y0 < p1[1] < y1


def tag_room(e, page, allr):
    others = [(p, q) for o in page.edges if o["signal"] != e["signal"] for p, q in segments(o)]
    for p, q in segments(e):
        length = abs(q[0] - p[0]) + abs(q[1] - p[1])
        if p[1] == q[1]:
            if length < TAG_W:
                continue
            lo = min(p[0], q[0])
            steps = int((length - TAG_W) // 8) + 1
            for k in range(steps):
                x = lo + k * 8
                for y in (p[1] - TAG_OFF - TAG_H, p[1] + TAG_OFF):
                    if clear((x, y, TAG_W, TAG_H), allr, others):
                        return True
        elif p[0] == q[0]:
            if length < TAG_H + 8:
                continue
            lo = min(p[1], q[1]) + 4
            steps = int((length - TAG_H - 8) // 8) + 1
            for k in range(steps):
                y = lo + k * 8
                for x in (p[0] - TAG_OFF - TAG_W, p[0] + TAG_OFF):
                    if clear((x, y, TAG_W, TAG_H), allr, others):
                        return True
    return False


def clear(box, allr, others):
    if any(inter(box, r) for r in allr.values()):
        return False
    return not any(seg_hits_rect(p, q, box, inset=0.0) for p, q in others)


def fmt(r):
    return "(%g,%g,%g,%g)" % r


def fmtp(p):
    return "(%g,%g)" % p


CHECKS = ("overlap", "through", "collinear", "gap", "tagroom", "font")


def main(argv):
    quiet = "--quiet" in argv
    as_json = "--json" in argv
    files = [a for a in argv if not a.startswith("--")]
    if not files:
        print(__doc__.strip())
        return 2
    total = {c: 0 for c in CHECKS}
    report = []
    for path in files:
        for name, model in models(path):
            page = Page(name, model)
            if not page.blocks:
                continue
            probs, crossings = lint(page)
            counts = {c: sum(1 for p in probs if p[0] == c) for c in CHECKS}
            for c in CHECKS:
                total[c] += counts[c]
            report.append({"file": path, "page": name, "counts": counts, "crossings": crossings, "problems": probs})
            if as_json:
                continue
            summary = " ".join(f"{c}={counts[c]}" for c in CHECKS)
            print(f"{path} [{name}]: {summary} crossings={crossings}")
            if not quiet:
                for check, msg in probs:
                    print(f"  {check}: {msg}")
    if as_json:
        print(json.dumps({"total": total, "pages": report}, indent=1))
    elif len(report) > 1:
        print("total: " + " ".join(f"{c}={total[c]}" for c in CHECKS))
    return 1 if any(total.values()) else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
