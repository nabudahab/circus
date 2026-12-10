//! Edge polylines from draw.io geometry: terminals, fixed exit and entry
//! points, waypoints and `edgeStyle=orthogonalEdgeStyle`.
//!
//! The orthogonal router approximates draw.io's: it leaves and enters shapes
//! through the middle of a side (or the fixed point), passes through every
//! waypoint, and bends at right angles. Drafts write explicit waypoints and
//! fixed points, so their routes are exact.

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
    let side = cands
        .iter()
        .fold(cands[0], |best, c| if c.0 < best.0 { *c } else { best })
        .1;
    Some((p, side))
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
                if dx >= 0.0 { Side::E } else { Side::W }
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
