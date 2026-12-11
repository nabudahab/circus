//! Edge polylines from draw.io geometry: terminals, fixed exit and entry
//! points, waypoints and `edgeStyle=orthogonalEdgeStyle`.
//!
//! The orthogonal router approximates draw.io's: it leaves and enters shapes
//! through the middle of a side (or the fixed point), passes through every
//! waypoint, and bends at right angles. Drafts write explicit waypoints and
//! fixed points, so their routes are exact.
//!
//! Routes are found on the shapes' bounding boxes; `fit_ends` then moves each
//! end onto the outline drawn for the shape (`outline.rs`), as draw.io's
//! perimeter functions do. An orthogonal wire keeps its axis and runs on to
//! the outline; a straight wire ends where the line from the shape's centre
//! crosses it. A fixed point with `exitPerimeter=0` or `entryPerimeter=0` is
//! the author's exact point and stays.
//!
//! draw.io turns a fixed point with its shape's `direction` unless the shape's
//! style sets `anchorPointDirection=0` (mxGraph `getConnectionPoint`);
//! `anchor_style` turns the edge's points the same way before routing.

use std::collections::BTreeMap;

pub type P = [f64; 2];

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Rect {
    pub x: f64,
    pub y: f64,
    pub w: f64,
    pub h: f64,
}

impl Rect {
    pub fn center(&self) -> P {
        [self.x + self.w / 2.0, self.y + self.h / 2.0]
    }
    pub fn contains(&self, p: P) -> bool {
        p[0] >= self.x && p[0] <= self.x + self.w && p[1] >= self.y && p[1] <= self.y + self.h
    }
    fn bottom(&self) -> f64 {
        self.y + self.h
    }
    fn right(&self) -> f64 {
        self.x + self.w
    }
}

/// One end of a connector: a shape it is glued to, or a free point.
#[derive(Debug, Clone, Copy)]
pub enum Term {
    Shape(Rect),
    Point(P),
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Side {
    N,
    S,
    E,
    W,
}

impl Side {
    fn horizontal(self) -> bool {
        matches!(self, Side::E | Side::W)
    }
    fn dir(self) -> P {
        match self {
            Side::N => [0.0, -1.0],
            Side::S => [0.0, 1.0],
            Side::E => [1.0, 0.0],
            Side::W => [-1.0, 0.0],
        }
    }
}

const STUB: f64 = 20.0;

fn num(style: &BTreeMap<String, String>, key: &str) -> Option<f64> {
    style.get(key).and_then(|v| v.parse::<f64>().ok())
}

/// The fixed connection point `prefix` (`exit` or `entry`) on `r`, if the style sets one.
fn fixed(style: &BTreeMap<String, String>, prefix: &str, r: &Rect) -> Option<(P, Side)> {
    let fx = num(style, &format!("{prefix}X"))?;
    let fy = num(style, &format!("{prefix}Y"))?;
    let dx = num(style, &format!("{prefix}Dx")).unwrap_or(0.0);
    let dy = num(style, &format!("{prefix}Dy")).unwrap_or(0.0);
    let p = [r.x + fx * r.w + dx, r.y + fy * r.h + dy];
    // The side is the border nearest the relative point.
    let cands = [(fx, Side::W), (1.0 - fx, Side::E), (fy, Side::N), (1.0 - fy, Side::S)];
    let side = cands.iter().fold(cands[0], |best, c| if c.0 < best.0 { *c } else { best }).1;
    Some((p, side))
}

/// The edge style with its fixed exit and entry points turned the way draw.io
/// turns them for a source or target shape drawn with a `direction`: a point
/// written as (x, y) on a south-facing shape lies at (1 - y, x) of its box.
/// A shape whose style sets `anchorPointDirection=0` keeps its points as
/// written.
pub fn anchor_style(
    style: &BTreeMap<String, String>,
    source: Option<&BTreeMap<String, String>>,
    target: Option<&BTreeMap<String, String>>,
) -> BTreeMap<String, String> {
    let mut out = style.clone();
    for (prefix, shape) in [("exit", source), ("entry", target)] {
        let Some(shape) = shape else { continue };
        if shape.get("anchorPointDirection").map(String::as_str) == Some("0") {
            continue;
        }
        let (Some(fx), Some(fy)) = (num(style, &format!("{prefix}X")), num(style, &format!("{prefix}Y"))) else {
            continue;
        };
        let dx = num(style, &format!("{prefix}Dx")).unwrap_or(0.0);
        let dy = num(style, &format!("{prefix}Dy")).unwrap_or(0.0);
        let (x, y, dx, dy) = match shape.get("direction").map(String::as_str) {
            Some("south") => (1.0 - fy, fx, -dy, dx),
            Some("west") => (1.0 - fx, 1.0 - fy, -dx, -dy),
            Some("north") => (fy, 1.0 - fx, dy, -dx),
            _ => continue,
        };
        for (k, v) in [("X", x), ("Y", y), ("Dx", dx), ("Dy", dy)] {
            out.insert(format!("{prefix}{k}"), format!("{v}"));
        }
    }
    out
}

/// Where the line from the center of `r` toward `toward` crosses its border.
fn border(r: &Rect, toward: P) -> P {
    let c = r.center();
    let (dx, dy) = (toward[0] - c[0], toward[1] - c[1]);
    if dx == 0.0 && dy == 0.0 {
        return c;
    }
    let tx = if dx != 0.0 { (r.w / 2.0) / dx.abs() } else { f64::INFINITY };
    let ty = if dy != 0.0 { (r.h / 2.0) / dy.abs() } else { f64::INFINITY };
    let t = tx.min(ty).min(1.0);
    [c[0] + dx * t, c[1] + dy * t]
}

/// The side of `r` facing `toward`.
fn facing(r: &Rect, toward: P) -> Side {
    let c = r.center();
    let dx = (toward[0] - c[0]) / r.w.max(1.0);
    let dy = (toward[1] - c[1]) / r.h.max(1.0);
    if dx.abs() >= dy.abs() {
        if dx >= 0.0 {
            Side::E
        } else {
            Side::W
        }
    } else if dy >= 0.0 {
        Side::S
    } else {
        Side::N
    }
}

fn side_mid(r: &Rect, s: Side) -> P {
    let c = r.center();
    match s {
        Side::N => [c[0], r.y],
        Side::S => [c[0], r.bottom()],
        Side::E => [r.right(), c[1]],
        Side::W => [r.x, c[1]],
    }
}

fn center_of(t: &Term) -> P {
    match t {
        Term::Shape(r) => r.center(),
        Term::Point(p) => *p,
    }
}

/// Computes the full polyline from the source border to the target border.
pub fn route(style: &BTreeMap<String, String>, source: Term, target: Term, waypoints: &[P]) -> Vec<P> {
    let orth = style.get("edgeStyle").map(String::as_str) == Some("orthogonalEdgeStyle");
    let pts = if orth { orthogonal(style, source, target, waypoints) } else { straight(style, source, target, waypoints) };
    simplify(pts)
}

fn straight(style: &BTreeMap<String, String>, source: Term, target: Term, waypoints: &[P]) -> Vec<P> {
    let src_fixed = match &source {
        Term::Shape(r) => fixed(style, "exit", r).map(|f| f.0),
        Term::Point(p) => Some(*p),
    };
    let dst_fixed = match &target {
        Term::Shape(r) => fixed(style, "entry", r).map(|f| f.0),
        Term::Point(p) => Some(*p),
    };
    let next = waypoints.first().copied().or(dst_fixed).unwrap_or_else(|| center_of(&target));
    let start = match (&source, src_fixed) {
        (_, Some(p)) => p,
        (Term::Shape(r), None) => border(r, next),
        (Term::Point(p), None) => *p,
    };
    let prev = waypoints.last().copied().unwrap_or(start);
    let prev = if waypoints.is_empty() && src_fixed.is_none() { center_of(&source) } else { prev };
    let end = match (&target, dst_fixed) {
        (_, Some(p)) => p,
        (Term::Shape(r), None) => border(r, prev),
        (Term::Point(p), None) => *p,
    };
    let mut pts = vec![start];
    pts.extend_from_slice(waypoints);
    pts.push(end);
    pts
}

/// A terminal resolved to a point and the side it leaves or enters through.
fn port(style: &BTreeMap<String, String>, prefix: &str, t: &Term, toward: P, align: Option<P>) -> (P, Side) {
    match t {
        Term::Point(p) => {
            let dx = toward[0] - p[0];
            let dy = toward[1] - p[1];
            let s = if dx.abs() >= dy.abs() {
                if dx >= 0.0 {
                    Side::E
                } else {
                    Side::W
                }
            } else if dy >= 0.0 {
                Side::S
            } else {
                Side::N
            };
            (*p, s)
        }
        Term::Shape(r) => {
            if let Some(f) = fixed(style, prefix, r) {
                return f;
            }
            let s = facing(r, toward);
            let mut p = side_mid(r, s);
            // Line up with a neighbouring waypoint when it lies within the side's span.
            if let Some(a) = align {
                if s.horizontal() && a[1] >= r.y && a[1] <= r.bottom() {
                    p[1] = a[1];
                } else if !s.horizontal() && a[0] >= r.x && a[0] <= r.right() {
                    p[0] = a[0];
                }
            }
            (p, s)
        }
    }
}

fn add(a: P, b: P, k: f64) -> P {
    [a[0] + b[0] * k, a[1] + b[1] * k]
}

fn orthogonal(style: &BTreeMap<String, String>, source: Term, target: Term, waypoints: &[P]) -> Vec<P> {
    if waypoints.is_empty() {
        return orth_direct(style, source, target);
    }
    let first = waypoints[0];
    let last = *waypoints.last().expect("non-empty");
    let (p0, s0) = port(style, "exit", &source, first, Some(first));
    let (p1, s1) = port(style, "entry", &target, last, Some(last));
    let mut pts = vec![p0];
    let mut horizontal = s0.horizontal();
    let mut targets: Vec<P> = waypoints.to_vec();
    targets.push(p1);
    let n = targets.len();
    for (i, b) in targets.into_iter().enumerate() {
        let a = *pts.last().expect("non-empty");
        if a[0] != b[0] && a[1] != b[1] {
            let horizontal_first = if i == n - 1 {
                // Arrive along the entry side's axis.
                !s1.horizontal()
            } else {
                horizontal
            };
            if horizontal_first {
                pts.push([b[0], a[1]]);
            } else {
                pts.push([a[0], b[1]]);
            }
            // The leg ends on the other axis; the next leg turns back.
            horizontal = horizontal_first;
        } else {
            // After a vertical leg the next one runs horizontally, and the reverse.
            horizontal = a[0] == b[0];
        }
        pts.push(b);
    }
    pts
}

fn orth_direct(style: &BTreeMap<String, String>, source: Term, target: Term) -> Vec<P> {
    let sc = center_of(&source);
    let tc = center_of(&target);
    let src_fixed = matches!(&source, Term::Shape(r) if fixed(style, "exit", r).is_some());
    let dst_fixed = matches!(&target, Term::Shape(r) if fixed(style, "entry", r).is_some());
    // Two free shapes side by side with overlapping spans: one straight segment.
    if let (Term::Shape(a), Term::Shape(b), false, false) = (&source, &target, src_fixed, dst_fixed) {
        let lo = a.y.max(b.y);
        let hi = a.bottom().min(b.bottom());
        if lo <= hi && (a.right() <= b.x || b.right() <= a.x) {
            let y = (lo + hi) / 2.0;
            return if a.right() <= b.x { vec![[a.right(), y], [b.x, y]] } else { vec![[a.x, y], [b.right(), y]] };
        }
        let lo = a.x.max(b.x);
        let hi = a.right().min(b.right());
        if lo <= hi && (a.bottom() <= b.y || b.bottom() <= a.y) {
            let x = (lo + hi) / 2.0;
            return if a.bottom() <= b.y { vec![[x, a.bottom()], [x, b.y]] } else { vec![[x, a.y], [x, b.bottom()]] };
        }
    }
    let (p0, s0) = port(style, "exit", &source, tc, None);
    let (p1, s1) = port(style, "entry", &target, sc, None);
    let q0 = add(p0, s0.dir(), STUB);
    let q1 = add(p1, s1.dir(), STUB);
    let bottom = |t: &Term| match t {
        Term::Shape(r) => r.bottom(),
        Term::Point(p) => p[1],
    };
    let right = |t: &Term| match t {
        Term::Shape(r) => r.right(),
        Term::Point(p) => p[0],
    };
    match (s0.horizontal(), s1.horizontal()) {
        (true, true) => {
            let facing = (s0 == Side::E && s1 == Side::W && q0[0] <= q1[0]) || (s0 == Side::W && s1 == Side::E && q0[0] >= q1[0]);
            if facing {
                let mx = (p0[0] + p1[0]) / 2.0;
                vec![p0, [mx, p0[1]], [mx, p1[1]], p1]
            } else if s0 == s1 {
                let x = if s0 == Side::E { q0[0].max(q1[0]) } else { q0[0].min(q1[0]) };
                vec![p0, [x, p0[1]], [x, p1[1]], p1]
            } else {
                let y = bottom(&source).max(bottom(&target)) + STUB;
                vec![p0, q0, [q0[0], y], [q1[0], y], q1, p1]
            }
        }
        (false, false) => {
            let facing = (s0 == Side::S && s1 == Side::N && q0[1] <= q1[1]) || (s0 == Side::N && s1 == Side::S && q0[1] >= q1[1]);
            if facing {
                let my = (p0[1] + p1[1]) / 2.0;
                vec![p0, [p0[0], my], [p1[0], my], p1]
            } else if s0 == s1 {
                let y = if s0 == Side::S { q0[1].max(q1[1]) } else { q0[1].min(q1[1]) };
                vec![p0, [p0[0], y], [p1[0], y], p1]
            } else {
                let x = right(&source).max(right(&target)) + STUB;
                vec![p0, q0, [x, q0[1]], [x, q1[1]], q1, p1]
            }
        }
        (true, false) => {
            let c = [p1[0], p0[1]];
            if ahead(p0, s0, c) && ahead(p1, s1, c) {
                vec![p0, c, p1]
            } else {
                vec![p0, q0, [q0[0], q1[1]], q1, p1]
            }
        }
        (false, true) => {
            let c = [p0[0], p1[1]];
            if ahead(p0, s0, c) && ahead(p1, s1, c) {
                vec![p0, c, p1]
            } else {
                vec![p0, q0, [q1[0], q0[1]], q1, p1]
            }
        }
    }
}

/// Moves the ends of a route from the bounding boxes onto the outlines drawn
/// for its source and target, each given as (outline, box).
pub fn fit_ends(style: &BTreeMap<String, String>, mut pts: Vec<P>, source: Option<(&[P], Rect)>, target: Option<(&[P], Rect)>) -> Vec<P> {
    if pts.len() < 2 {
        return pts;
    }
    let orth = style.get("edgeStyle").map(String::as_str) == Some("orthogonalEdgeStyle");
    let fixed = |prefix: &str| style.contains_key(&format!("{prefix}X")) && style.contains_key(&format!("{prefix}Y"));
    let pinned = |prefix: &str| fixed(prefix) && style.get(&format!("{prefix}Perimeter")).map(String::as_str) == Some("0");
    let ends = [(0usize, 1usize, source, "exit"), (pts.len() - 1, pts.len() - 2, target, "entry")];
    for (end, near, shape, prefix) in ends {
        let Some((poly, r)) = shape else { continue };
        if poly.len() < 3 || super::outline::is_box(poly, r) || pinned(prefix) {
            continue;
        }
        let (e, n) = (pts[end], pts[near]);
        let axis = e[0] == n[0] || e[1] == n[1];
        let moved = if orth && axis {
            super::outline::along(poly, n, e).or_else(|| super::outline::ray(poly, r, e))
        } else if fixed(prefix) {
            super::outline::ray(poly, r, e)
        } else {
            super::outline::ray(poly, r, n)
        };
        if let Some(p) = moved {
            pts[end] = p;
        }
    }
    simplify(pts)
}

/// Where draw.io places an edge label.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct LabelGeometry {
    /// Position along the edge: -1 at the source, 0 in the middle, 1 at the target.
    pub along: f64,
    /// Distance across the edge, to the left of the direction of travel on screen.
    pub across: f64,
    /// Absolute offset in page units.
    pub offset: P,
}

/// The centre of a label on a route, as draw.io's `mxGraphView.getPoint`
/// computes it.
pub fn label_point(pts: &[P], g: &LabelGeometry) -> Option<P> {
    if pts.len() < 2 {
        return None;
    }
    let segs: Vec<f64> = pts.windows(2).map(|w| (w[1][0] - w[0][0]).hypot(w[1][1] - w[0][1])).collect();
    let total: f64 = segs.iter().sum();
    let dist = ((g.along / 2.0 + 0.5) * total).round();
    let mut length = 0.0;
    let mut index = 0;
    while index + 1 < segs.len() && dist >= (length + segs[index]).round() {
        length += segs[index];
        index += 1;
    }
    let seg = segs[index];
    let factor = if seg == 0.0 { 0.0 } else { (dist - length) / seg };
    let (p0, pe) = (pts[index], pts[index + 1]);
    let (dx, dy) = (pe[0] - p0[0], pe[1] - p0[1]);
    let (nx, ny) = if seg == 0.0 { (0.0, 0.0) } else { (dy / seg, dx / seg) };
    let x = p0[0] + dx * factor + nx * g.across + g.offset[0];
    let y = p0[1] + dy * factor - ny * g.across + g.offset[1];
    Some([(x * 1000.0).round() / 1000.0, (y * 1000.0).round() / 1000.0])
}

/// True when `c` lies outward from `p` along side `s` (or level with it).
fn ahead(p: P, s: Side, c: P) -> bool {
    let d = s.dir();
    (c[0] - p[0]) * d[0] + (c[1] - p[1]) * d[1] >= 0.0
}

/// Drops repeated points and interior points on a straight run.
fn simplify(pts: Vec<P>) -> Vec<P> {
    let mut out: Vec<P> = Vec::with_capacity(pts.len());
    for p in pts {
        if out.last() == Some(&p) {
            continue;
        }
        if out.len() >= 2 {
            let a = out[out.len() - 2];
            let b = out[out.len() - 1];
            let collinear = (a[0] == b[0] && b[0] == p[0]) || (a[1] == b[1] && b[1] == p[1]);
            let between = (b[0] - a[0]) * (p[0] - b[0]) >= 0.0 && (b[1] - a[1]) * (p[1] - b[1]) >= 0.0;
            if collinear && between {
                out.pop();
            }
        }
        out.push(p);
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn style(s: &str) -> BTreeMap<String, String> {
        super::super::parse_style(s)
    }
    const A: Rect = Rect { x: 0.0, y: 0.0, w: 40.0, h: 40.0 };
    const B: Rect = Rect { x: 100.0, y: 100.0, w: 40.0, h: 40.0 };

    #[test]
    fn straight_border_to_border() {
        let pts = route(&style(""), Term::Shape(A), Term::Shape(Rect { x: 100.0, ..A }), &[]);
        assert_eq!(pts, vec![[40.0, 20.0], [100.0, 20.0]]);
    }

    #[test]
    fn straight_through_waypoint() {
        let pts = route(&style(""), Term::Shape(A), Term::Shape(B), &[[20.0, 120.0]]);
        assert_eq!(pts, vec![[20.0, 40.0], [20.0, 120.0], [100.0, 120.0]]);
    }

    #[test]
    fn orthogonal_z_shape() {
        let pts = route(&style("edgeStyle=orthogonalEdgeStyle;"), Term::Shape(A), Term::Shape(Rect { x: 100.0, y: 60.0, ..A }), &[]);
        // Exits east, enters west, bends halfway.
        assert_eq!(pts, vec![[40.0, 20.0], [70.0, 20.0], [70.0, 80.0], [100.0, 80.0]]);
    }

    #[test]
    fn orthogonal_overlap_is_straight() {
        let pts = route(&style("edgeStyle=orthogonalEdgeStyle"), Term::Shape(A), Term::Shape(Rect { x: 100.0, y: 20.0, ..A }), &[]);
        assert_eq!(pts, vec![[40.0, 30.0], [100.0, 30.0]]);
    }

    #[test]
    fn orthogonal_fixed_points_and_waypoints() {
        let s = style("edgeStyle=orthogonalEdgeStyle;exitX=1;exitY=0.5;entryX=0;entryY=0.5;");
        let pts = route(&s, Term::Shape(A), Term::Shape(B), &[[70.0, 20.0], [70.0, 120.0]]);
        assert_eq!(pts, vec![[40.0, 20.0], [70.0, 20.0], [70.0, 120.0], [100.0, 120.0]]);
        // Every segment is axis-aligned.
        for w in pts.windows(2) {
            assert!(w[0][0] == w[1][0] || w[0][1] == w[1][1]);
        }
    }

    #[test]
    fn ends_meet_a_trapezoid() {
        // A mux drawn as a south-facing trapezoid: the select wire from above
        // runs on to the slanted top edge instead of stopping at the box.
        let mux = Rect { x: 100.0, y: 100.0, w: 40.0, h: 100.0 };
        let mux_style = style("shape=trapezoid;direction=south;size=0.25;");
        let poly = super::super::outline::outline(&mux_style, mux);
        let s = style("edgeStyle=orthogonalEdgeStyle;entryX=0.5;entryY=0;");
        let pts = route(&s, Term::Point([120.0, 40.0]), Term::Shape(mux), &[]);
        assert_eq!(pts.last(), Some(&[120.0, 100.0]));
        let fit = fit_ends(&s, pts, None, Some((&poly, mux)));
        assert_eq!(fit.last(), Some(&[120.0, 112.5]));
        // The author's exact point (entryPerimeter=0) stays.
        let pinned = style("edgeStyle=orthogonalEdgeStyle;entryX=0.5;entryY=0;entryPerimeter=0;");
        let pts = route(&pinned, Term::Point([120.0, 40.0]), Term::Shape(mux), &[]);
        assert_eq!(fit_ends(&pinned, pts, None, Some((&poly, mux))).last(), Some(&[120.0, 100.0]));
    }

    #[test]
    fn fixed_points_turn_with_the_shape_unless_anchor_direction_is_off() {
        // A south-facing mux, its select written at the top centre (0.5, 0).
        let mux = Rect { x: 100.0, y: 100.0, w: 40.0, h: 100.0 };
        let edge = style("edgeStyle=orthogonalEdgeStyle;entryX=0.5;entryY=0;entryPerimeter=0;");
        let entry = |shape: &str| {
            let s = anchor_style(&edge, None, Some(&style(shape)));
            *route(&s, Term::Point([120.0, 40.0]), Term::Shape(mux), &[]).last().unwrap()
        };
        // draw.io turns the point a quarter clockwise: it lands on the right side.
        assert_eq!(entry("shape=trapezoid;direction=south;"), [140.0, 150.0]);
        assert_eq!(entry("shape=trapezoid;direction=north;"), [100.0, 150.0]);
        assert_eq!(entry("shape=trapezoid;direction=west;"), [120.0, 200.0]);
        // anchorPointDirection=0 keeps the point as written, as does an east-facing shape.
        assert_eq!(entry("shape=trapezoid;direction=south;anchorPointDirection=0;"), [120.0, 100.0]);
        assert_eq!(entry("shape=trapezoid;"), [120.0, 100.0]);
        // Offsets turn with the point.
        let off = style("exitX=1;exitY=0;exitDx=0;exitDy=10;exitPerimeter=0;");
        let s = anchor_style(&off, Some(&style("direction=south;")), None);
        assert_eq!(route(&s, Term::Shape(mux), Term::Point([300.0, 300.0]), &[])[0], [130.0, 200.0]);
    }

    #[test]
    fn straight_ends_meet_an_ellipse() {
        let a = Rect { x: 0.0, y: 0.0, w: 40.0, h: 40.0 };
        let poly = super::super::outline::outline(&style("ellipse;"), a);
        let s = style("");
        let pts = route(&s, Term::Shape(a), Term::Point([100.0, 100.0]), &[]);
        // On the box the line leaves at the corner; on the ellipse, 45 degrees round.
        assert_eq!(pts[0], [40.0, 40.0]);
        let fit = fit_ends(&s, pts, Some((&poly, a)), None);
        assert!((fit[0][0] - (20.0 + 20.0 / 2f64.sqrt())).abs() < 0.2, "{:?}", fit[0]);
    }

    #[test]
    fn labels_sit_where_drawio_puts_them() {
        let pts = [[0.0, 0.0], [100.0, 0.0], [100.0, 100.0]];
        let mid = LabelGeometry { along: 0.0, across: 0.0, offset: [0.0, 0.0] };
        assert_eq!(label_point(&pts, &mid), Some([100.0, 0.0]));
        let quarter = LabelGeometry { along: -0.5, across: 10.0, offset: [0.0, 5.0] };
        // A quarter of the way, 10 across a left-to-right segment (above it), then 5 down.
        assert_eq!(label_point(&pts, &quarter), Some([50.0, -5.0]));
    }

    #[test]
    fn orthogonal_backwards_loops_around() {
        let s = style("edgeStyle=orthogonalEdgeStyle;exitX=1;exitY=0.5;entryX=0;entryY=0.5;");
        let pts = route(&s, Term::Shape(B), Term::Shape(A), &[]);
        for w in pts.windows(2) {
            assert!(w[0][0] == w[1][0] || w[0][1] == w[1][1]);
        }
        assert_eq!(pts.first(), Some(&[140.0, 120.0]));
        assert_eq!(pts.last(), Some(&[0.0, 20.0]));
    }
}
