//! The outline draw.io draws for a shape, as a closed polygon in page units,
//! and the points where wires meet it.
//!
//! The style decides the outline (`ellipse`, `shape=trapezoid`, `direction`,
//! `rotation`, `flipH`, `size`, ...); the kind never does. The loader ends
//! every wire on this outline and the viewer draws it, so a wire end and the
//! shape it enters always meet. Shapes without a polygon of their own
//! (rectangles, rounded rectangles, notes, `process`, unknown stencils) use
//! their bounding box, as draw.io's rectangle perimeter does.

use super::route::{Rect, P};
use std::collections::BTreeMap;

/// Corners of an ellipse's polygon.
const ROUND: usize = 64;

fn num(style: &BTreeMap<String, String>, key: &str) -> Option<f64> {
    style.get(key).and_then(|v| v.trim().parse::<f64>().ok()).filter(|v| v.is_finite())
}

fn flag(style: &BTreeMap<String, String>, key: &str) -> bool {
    style.get(key).is_some_and(|v| v != "0")
}

/// The draw.io shape name of a style: `shape=...`, or a bare name such as
/// `ellipse` at the start of the style.
fn shape_name(style: &BTreeMap<String, String>) -> &str {
    if let Some(s) = style.get("shape") {
        return s.as_str();
    }
    for bare in ["ellipse", "rhombus", "triangle", "hexagon", "doubleEllipse"] {
        if style.get(bare).is_some_and(|v| v.is_empty()) {
            return bare;
        }
    }
    "rectangle"
}

/// A shape's inset from the style's `size`: a fraction of `span`, or with
/// `fixedSize` an absolute length, capped at `cap` times the span.
fn inset(style: &BTreeMap<String, String>, span: f64, default: f64, cap: f64) -> f64 {
    let size = num(style, "size");
    if flag(style, "fixedSize") {
        size.unwrap_or(20.0).clamp(0.0, span * cap)
    } else {
        span * size.unwrap_or(default).clamp(0.0, 1.0).min(cap)
    }
}

/// The closed outline of a shape with `style` drawn in `r`, corner points in
/// drawing order. A rectangle gives its four corners.
pub fn outline(style: &BTreeMap<String, String>, r: Rect) -> Vec<P> {
    let dir = style.get("direction").map(String::as_str).unwrap_or("east");
    let quarter = matches!(dir, "north" | "south");
    // The shape is drawn east-facing in a frame of w x h, then turned.
    let (w, h) = if quarter { (r.h, r.w) } else { (r.w, r.h) };
    let frame: Vec<P> = match shape_name(style) {
        "ellipse" | "doubleEllipse" => (0..ROUND)
            .map(|i| {
                let a = i as f64 * std::f64::consts::TAU / ROUND as f64;
                [w / 2.0 + w / 2.0 * a.cos(), h / 2.0 + h / 2.0 * a.sin()]
            })
            .collect(),
        "trapezoid" => {
            let d = inset(style, w, 0.2, 0.5);
            vec![[d, 0.0], [w - d, 0.0], [w, h], [0.0, h]]
        }
        "hexagon" => {
            let d = inset(style, w, 0.25, 0.5);
            vec![[d, 0.0], [w - d, 0.0], [w, h / 2.0], [w - d, h], [d, h], [0.0, h / 2.0]]
        }
        "parallelogram" => {
            let d = inset(style, w, 0.2, 1.0);
            vec![[d, 0.0], [w, 0.0], [w - d, h], [0.0, h]]
        }
        "rhombus" => vec![[w / 2.0, 0.0], [w, h / 2.0], [w / 2.0, h], [0.0, h / 2.0]],
        "triangle" => vec![[0.0, 0.0], [w, h / 2.0], [0.0, h]],
        "cylinder" | "cylinder3" => {
            // Side walls with an elliptic cap top and bottom.
            let d = if shape_name(style) == "cylinder3" { num(style, "size").unwrap_or(15.0) } else { 15.0 }.clamp(0.0, h / 2.0);
            let half = ROUND / 2;
            let mut pts = Vec::with_capacity(ROUND + 2);
            for i in 0..=half {
                let a = std::f64::consts::PI * i as f64 / half as f64;
                pts.push([w / 2.0 - w / 2.0 * a.cos(), d - d * a.sin()]);
            }
            for i in 0..=half {
                let a = std::f64::consts::PI * i as f64 / half as f64;
                pts.push([w / 2.0 + w / 2.0 * a.cos(), h - d + d * a.sin()]);
            }
            pts
        }
        _ => vec![[0.0, 0.0], [w, 0.0], [w, h], [0.0, h]],
    };
    if frame.len() == 4 && frame == [[0.0, 0.0], [w, 0.0], [w, h], [0.0, h]] && num(style, "rotation").unwrap_or(0.0) == 0.0 {
        return vec![[r.x, r.y], [r.x + r.w, r.y], [r.x + r.w, r.y + r.h], [r.x, r.y + r.h]];
    }
    // Turn by the direction about the centre: south is a quarter clockwise.
    let turn = match dir {
        "south" => 90.0,
        "west" => 180.0,
        "north" => 270.0,
        _ => 0.0,
    };
    let (cx, cy) = (r.x + r.w / 2.0, r.y + r.h / 2.0);
    let flip_h = flag(style, "flipH");
    let flip_v = flag(style, "flipV");
    let rot = num(style, "rotation").unwrap_or(0.0);
    frame
        .into_iter()
        .map(|[x, y]| {
            let p = turned([x - w / 2.0, y - h / 2.0], turn);
            let p = [if flip_h { -p[0] } else { p[0] }, if flip_v { -p[1] } else { p[1] }];
            let p = turned(p, rot);
            [tidy(cx + p[0]), tidy(cy + p[1])]
        })
        .collect()
}

/// Rotates a point about the origin by `deg` degrees clockwise on screen.
fn turned(p: P, deg: f64) -> P {
    match deg.rem_euclid(360.0) {
        0.0 => p,
        90.0 => [-p[1], p[0]],
        180.0 => [-p[0], -p[1]],
        270.0 => [p[1], -p[0]],
        d => {
            let (s, c) = d.to_radians().sin_cos();
            [p[0] * c - p[1] * s, p[0] * s + p[1] * c]
        }
    }
}

/// Rounds away float noise so outlines and wire ends compare exactly.
fn tidy(v: f64) -> f64 {
    (v * 1000.0).round() / 1000.0
}

/// True when the outline is exactly the bounding box.
pub fn is_box(poly: &[P], r: Rect) -> bool {
    poly == [[r.x, r.y], [r.x + r.w, r.y], [r.x + r.w, r.y + r.h], [r.x, r.y + r.h]]
}

/// Where the line through `from` along `dir` crosses the outline, as
/// distances from `from` along `dir` (unit length), in increasing order.
fn crossings(poly: &[P], from: P, dir: P) -> Vec<f64> {
    let mut out = Vec::new();
    for i in 0..poly.len() {
        let a = poly[i];
        let b = poly[(i + 1) % poly.len()];
        let e = [b[0] - a[0], b[1] - a[1]];
        let den = dir[0] * e[1] - dir[1] * e[0];
        if den.abs() < 1e-12 {
            continue;
        }
        let q = [a[0] - from[0], a[1] - from[1]];
        let t = (q[0] * e[1] - q[1] * e[0]) / den;
        let u = (q[0] * dir[1] - q[1] * dir[0]) / den;
        if (-1e-9..=1.0 + 1e-9).contains(&u) {
            out.push(t);
        }
    }
    out.sort_by(|a, b| a.total_cmp(b));
    out
}

fn inside(poly: &[P], p: P) -> bool {
    let mut c = false;
    let mut j = poly.len() - 1;
    for i in 0..poly.len() {
        let (a, b) = (poly[i], poly[j]);
        if (a[1] > p[1]) != (b[1] > p[1]) && p[0] < (b[0] - a[0]) * (p[1] - a[1]) / (b[1] - a[1]) + a[0] {
            c = !c;
        }
        j = i;
    }
    c
}

/// Moves `end` along the line from `near` through it to where that line
/// first meets the outline coming from `near`: an orthogonal wire keeps its
/// axis and stops on the drawn shape. None when the line misses the shape.
pub fn along(poly: &[P], near: P, end: P) -> Option<P> {
    let d = [end[0] - near[0], end[1] - near[1]];
    let len = d[0].hypot(d[1]);
    if len < 1e-9 {
        return None;
    }
    let dir = [d[0] / len, d[1] / len];
    let ts = crossings(poly, near, dir);
    let t = if inside(poly, near) {
        // The neighbouring point is inside the shape: the crossing nearest the old end.
        ts.into_iter().min_by(|a, b| (a - len).abs().total_cmp(&(b - len).abs()))?
    } else {
        ts.into_iter().find(|t| *t >= -1e-9)?
    };
    Some([tidy(near[0] + dir[0] * t), tidy(near[1] + dir[1] * t)])
}

/// Where the ray from the centre of `r` through `toward` leaves the outline.
pub fn ray(poly: &[P], r: Rect, toward: P) -> Option<P> {
    let c = r.center();
    let d = [toward[0] - c[0], toward[1] - c[1]];
    let len = d[0].hypot(d[1]);
    if len < 1e-9 {
        return None;
    }
    let dir = [d[0] / len, d[1] / len];
    let t = crossings(poly, c, dir).into_iter().rfind(|t| *t >= 0.0)?;
    Some([tidy(c[0] + dir[0] * t), tidy(c[1] + dir[1] * t)])
}

#[cfg(test)]
mod tests {
    use super::*;

    fn style(s: &str) -> BTreeMap<String, String> {
        super::super::parse_style(s)
    }
    const R: Rect = Rect { x: 100.0, y: 100.0, w: 40.0, h: 100.0 };

    #[test]
    fn rectangle_is_its_box() {
        let poly = outline(&style("rounded=1;whiteSpace=wrap;"), R);
        assert!(is_box(&poly, R));
    }

    #[test]
    fn trapezoid_south_narrows_to_the_right() {
        // draw.io's trapezoidPerimeter, direction south: full left side, right side inset.
        let poly = outline(&style("shape=trapezoid;direction=south;size=0.25;"), R);
        assert_eq!(poly, vec![[140.0, 125.0], [140.0, 175.0], [100.0, 200.0], [100.0, 100.0]]);
        let fixed = outline(&style("shape=trapezoid;direction=south;fixedSize=1;size=12;"), R);
        assert_eq!(fixed, vec![[140.0, 112.0], [140.0, 188.0], [100.0, 200.0], [100.0, 100.0]]);
    }

    #[test]
    fn trapezoid_north_narrows_to_the_left() {
        let poly = outline(&style("shape=trapezoid;direction=north;size=0.25;"), R);
        assert!(poly.contains(&[100.0, 125.0]) && poly.contains(&[100.0, 175.0]));
        assert!(poly.contains(&[140.0, 100.0]) && poly.contains(&[140.0, 200.0]));
    }

    #[test]
    fn hexagon_points_left_and_right() {
        let r = Rect { x: 0.0, y: 0.0, w: 120.0, h: 200.0 };
        let poly = outline(&style("shape=hexagon;perimeter=hexagonPerimeter2;size=0.25;"), r);
        assert_eq!(poly, vec![[30.0, 0.0], [90.0, 0.0], [120.0, 100.0], [90.0, 200.0], [30.0, 200.0], [0.0, 100.0]]);
    }

    #[test]
    fn rotation_turns_the_outline() {
        let r = Rect { x: 0.0, y: 0.0, w: 40.0, h: 40.0 };
        let poly = outline(&style("triangle;rotation=90;"), r);
        // East-pointing triangle turned a quarter clockwise points down.
        assert!(poly.contains(&[20.0, 40.0]));
    }

    #[test]
    fn ellipse_ends_on_the_curve() {
        let r = Rect { x: 0.0, y: 0.0, w: 40.0, h: 40.0 };
        let poly = outline(&style("ellipse;whiteSpace=wrap;"), r);
        assert_eq!(poly.len(), ROUND);
        // A horizontal wire at the centre line meets the leftmost point.
        assert_eq!(along(&poly, [-20.0, 20.0], [0.0, 20.0]), Some([0.0, 20.0]));
        // Off the centre line it runs on to the curve.
        let p = along(&poly, [-20.0, 10.0], [0.0, 10.0]).unwrap();
        assert!(p[0] > 2.0 && p[0] < 3.0 && p[1] == 10.0, "{p:?}");
        // A ray from the centre toward a corner meets the curve at 45 degrees.
        let q = ray(&poly, r, [0.0, 0.0]).unwrap();
        assert!((q[0] - (20.0 - 20.0 / 2f64.sqrt())).abs() < 0.2, "{q:?}");
    }

    #[test]
    fn along_reaches_a_slanted_side() {
        let poly = outline(&style("shape=trapezoid;direction=south;size=0.25;"), R);
        // From above, the select wire runs down to the slanted top edge.
        let p = along(&poly, [120.0, 60.0], [120.0, 100.0]).unwrap();
        assert_eq!(p, [120.0, 112.5]);
        // A wire that misses the shape is not moved.
        assert_eq!(along(&poly, [200.0, 60.0], [200.0, 90.0]), None);
    }
}
