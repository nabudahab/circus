//! Layered left-to-right layout with orthogonal edge routes.
//!
//! Layers come from the longest path over the edges once cycles are broken
//! (input ports pinned left, output ports right); order within a layer from
//! barycenter sweeps. Each edge leaves its source's right side and enters its
//! target's left side. A forward edge to the next layer bends once in the
//! channel between them; a longer forward edge runs along a lane above the
//! blocks, and a backward edge along a lane below, so no route crosses a block.

use crate::diagram::Rect;
use crate::graph::Direction;
use std::collections::BTreeSet;

pub struct Layout {
    pub rects: Vec<Rect>,
    /// Per edge, its waypoints in order.
    pub waypoints: Vec<Vec<[f64; 2]>>,
    pub width: f64,
    pub height: f64,
}

const MARGIN: f64 = 40.0;
const VGAP: f64 = 30.0;
const TRACK: f64 = 10.0;

enum Route {
    Adjacent { gap: usize },
    Above { gap1: usize, gap2: usize, lane: usize },
    Below { gap1: usize, gap2: usize, lane: usize },
}

pub fn layout(sizes: &[(f64, f64)], sides: &[Option<Direction>], edges: &[(usize, usize)]) -> Layout {
    let n = sizes.len();
    let left = |v: usize| sides[v] == Some(Direction::In);
    let right = |v: usize| sides[v] == Some(Direction::Out);

    // Break cycles: depth-first from every node in index order; an edge to a
    // node on the stack is a back edge. Edges into left-pinned or out of
    // right-pinned nodes never constrain layers.
    let mut succ: Vec<Vec<usize>> = vec![Vec::new(); n];
    for &(s, d) in edges {
        if s != d && !left(d) && !right(s) && !succ[s].contains(&d) {
            succ[s].push(d);
        }
    }
    for s in &mut succ {
        s.sort();
    }
    let mut state = vec![0u8; n]; // 0 new, 1 on stack, 2 done
    let mut dag: BTreeSet<(usize, usize)> = BTreeSet::new();
    let mut order: Vec<usize> = (0..n).filter(|&v| left(v)).collect();
    order.extend((0..n).filter(|&v| !left(v)));
    for &root in &order {
        if state[root] != 0 {
            continue;
        }
        let mut stack: Vec<(usize, usize)> = vec![(root, 0)];
        state[root] = 1;
        while let Some(top) = stack.last_mut() {
            let v = top.0;
            if top.1 < succ[v].len() {
                let w = succ[v][top.1];
                top.1 += 1;
                match state[w] {
                    0 => {
                        dag.insert((v, w));
                        state[w] = 1;
                        stack.push((w, 0));
                    }
                    2 => {
                        dag.insert((v, w));
                    }
                    _ => {}
                }
            } else {
                state[v] = 2;
                stack.pop();
            }
        }
    }
    // Longest-path layers.
    let any_left = (0..n).any(left);
    let base = usize::from(any_left);
    let mut layer = vec![0usize; n];
    let mut indeg = vec![0usize; n];
    for &(_, d) in &dag {
        indeg[d] += 1;
    }
    let mut queue: Vec<usize> = (0..n).filter(|&v| indeg[v] == 0).collect();
    for &v in &queue {
        layer[v] = if left(v) { 0 } else { base };
    }
    let mut qi = 0;
    while qi < queue.len() {
        let v = queue[qi];
        qi += 1;
        for &(s, d) in dag.range((v, 0)..(v, usize::MAX)) {
            debug_assert_eq!(s, v);
            layer[d] = layer[d].max(layer[v] + 1).max(base);
            indeg[d] -= 1;
            if indeg[d] == 0 {
                queue.push(d);
            }
        }
    }
    let inner_max = (0..n).filter(|&v| !right(v)).map(|v| layer[v]).max().unwrap_or(0);
    let any_inner = (0..n).any(|v| !right(v));
    for (v, l) in layer.iter_mut().enumerate() {
        if right(v) {
            *l = if any_inner { inner_max + 1 } else { 0 };
        }
    }
    let nl = layer.iter().copied().max().map_or(0, |m| m + 1);

    // Order within layers: barycenter sweeps.
    let mut rows: Vec<Vec<usize>> = vec![Vec::new(); nl];
    for v in 0..n {
        rows[layer[v]].push(v);
    }
    let mut pos = vec![0f64; n];
    let set_pos = |rows: &Vec<Vec<usize>>, pos: &mut Vec<f64>| {
        for r in rows {
            for (i, &v) in r.iter().enumerate() {
                pos[v] = i as f64;
            }
        }
    };
    set_pos(&rows, &mut pos);
    for _ in 0..4 {
        for forward in [true, false] {
            let range: Vec<usize> = if forward { (1..nl).collect() } else { (0..nl.saturating_sub(1)).rev().collect() };
            for l in range {
                let mut keyed: Vec<(f64, f64, usize)> = rows[l]
                    .iter()
                    .map(|&v| {
                        let nb: Vec<f64> = edges
                            .iter()
                            .filter_map(|&(s, d)| {
                                if forward && d == v && layer[s] < l {
                                    Some(pos[s])
                                } else if !forward && s == v && layer[d] > l {
                                    Some(pos[d])
                                } else {
                                    None
                                }
                            })
                            .collect();
                        let bc = if nb.is_empty() { pos[v] } else { nb.iter().sum::<f64>() / nb.len() as f64 };
                        (bc, pos[v], v)
                    })
                    .collect();
                keyed.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
                rows[l] = keyed.into_iter().map(|k| k.2).collect();
                set_pos(&rows, &mut pos);
            }
        }
    }

    // Routes and channel use.
    let mut gap_tracks = vec![0usize; nl + 1];
    let (mut above, mut below) = (0usize, 0usize);
    let routes: Vec<Route> = edges
        .iter()
        .map(|&(s, d)| {
            let (ls, ld) = (layer[s], layer[d]);
            if ld == ls + 1 {
                gap_tracks[ls + 1] += 1;
                Route::Adjacent { gap: ls + 1 }
            } else if ld > ls + 1 {
                gap_tracks[ls + 1] += 1;
                gap_tracks[ld] += 1;
                above += 1;
                Route::Above { gap1: ls + 1, gap2: ld, lane: above - 1 }
            } else {
                gap_tracks[ls + 1] += 1;
                gap_tracks[ld] += 1;
                below += 1;
                Route::Below { gap1: ls + 1, gap2: ld, lane: below - 1 }
            }
        })
        .collect();

    // x: gap 0 is the left margin, gap k precedes layer k, gap nl follows the last.
    let gap_w = |g: usize| MARGIN + TRACK * gap_tracks[g] as f64;
    let col_w: Vec<f64> = rows.iter().map(|r| r.iter().map(|&v| sizes[v].0).fold(0.0, f64::max)).collect();
    let mut gap_x = vec![0f64; nl + 1];
    let mut col_x = vec![0f64; nl];
    let mut x = 0.0;
    for l in 0..nl {
        gap_x[l] = x;
        x += gap_w(l);
        col_x[l] = x;
        x += col_w[l];
    }
    gap_x[nl] = x;
    let width = x + gap_w(nl);

    // y: lanes above, the columns centred on the tallest, lanes below.
    let top = MARGIN + TRACK * above as f64;
    let col_h: Vec<f64> =
        rows.iter().map(|r| r.iter().map(|&v| sizes[v].1).sum::<f64>() + VGAP * r.len().saturating_sub(1) as f64).collect();
    let max_h = col_h.iter().copied().fold(0.0, f64::max);
    let mut rects = vec![Rect { x: 0.0, y: 0.0, w: 0.0, h: 0.0 }; n];
    for (l, r) in rows.iter().enumerate() {
        let mut y = top + (((max_h - col_h[l]) / 2.0) / 10.0).floor() * 10.0;
        for &v in r {
            let (w, h) = sizes[v];
            // Centre narrower blocks in their column.
            let dx = (((col_w[l] - w) / 2.0) / 10.0).floor() * 10.0;
            rects[v] = Rect { x: col_x[l] + dx, y, w, h };
            y += h + VGAP;
        }
    }
    let bottom = top + max_h + VGAP;
    let height = bottom + TRACK * below as f64 + MARGIN;

    // Tracks within each gap, ordered by the source's y so parallel edges do not cross.
    let mut by_gap: Vec<Vec<(f64, f64, usize, u8)>> = vec![Vec::new(); nl + 1];
    for (i, (&(s, d), r)) in edges.iter().zip(&routes).enumerate() {
        let (sy, ty) = (rects[s].center()[1], rects[d].center()[1]);
        match r {
            Route::Adjacent { gap } => by_gap[*gap].push((sy, ty, i, 0)),
            Route::Above { gap1, gap2, .. } | Route::Below { gap1, gap2, .. } => {
                by_gap[*gap1].push((sy, ty, i, 0));
                by_gap[*gap2].push((ty, sy, i, 1));
            }
        }
    }
    let mut track_x = vec![[0f64; 2]; edges.len()];
    for (g, list) in by_gap.iter_mut().enumerate() {
        list.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
        for (t, &(_, _, i, which)) in list.iter().enumerate() {
            track_x[i][which as usize] = gap_x[g] + MARGIN / 2.0 + TRACK * t as f64;
        }
    }
    let waypoints = edges
        .iter()
        .zip(&routes)
        .enumerate()
        .map(|(i, (&(s, d), r))| {
            let (sy, ty) = (rects[s].center()[1], rects[d].center()[1]);
            let [x1, x2] = track_x[i];
            match r {
                Route::Adjacent { .. } => vec![[x1, sy], [x1, ty]],
                Route::Above { lane, .. } => {
                    let ly = top - TRACK * (*lane as f64 + 1.0);
                    vec![[x1, sy], [x1, ly], [x2, ly], [x2, ty]]
                }
                Route::Below { lane, .. } => {
                    let ly = bottom + TRACK * *lane as f64;
                    vec![[x1, sy], [x1, ly], [x2, ly], [x2, ty]]
                }
            }
        })
        .collect();
    Layout { rects, waypoints, width, height }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn chain_with_feedback() {
        // in -> a -> b -> out, b -> a feedback.
        let sizes = vec![(40.0, 40.0); 4];
        let sides = vec![Some(Direction::In), None, None, Some(Direction::Out)];
        let edges = vec![(0, 1), (1, 2), (2, 3), (2, 1)];
        let l = layout(&sizes, &sides, &edges);
        let xs: Vec<f64> = l.rects.iter().map(|r| r.x).collect();
        assert!(xs[0] < xs[1] && xs[1] < xs[2] && xs[2] < xs[3], "{xs:?}");
        // The feedback edge runs below every block.
        let lowest = l.rects.iter().map(|r| r.y + r.h).fold(0.0, f64::max);
        assert!(l.waypoints[3][1][1] > lowest);
        // Every route is orthogonal.
        for (i, w) in l.waypoints.iter().enumerate() {
            let (s, d) = edges[i];
            let mut pts = vec![[l.rects[s].x + l.rects[s].w, l.rects[s].center()[1]]];
            pts.extend(w.iter().copied());
            pts.push([l.rects[d].x, l.rects[d].center()[1]]);
            for p in pts.windows(2) {
                assert!(p[0][0] == p[1][0] || p[0][1] == p[1][1], "{pts:?}");
            }
        }
    }

    #[test]
    fn deterministic() {
        let sizes = vec![(40.0, 40.0); 5];
        let sides = vec![None; 5];
        let edges = vec![(0, 2), (1, 2), (2, 3), (0, 4), (4, 3)];
        let a = layout(&sizes, &sides, &edges);
        let b = layout(&sizes, &sides, &edges);
        assert_eq!(a.rects, b.rects);
        assert_eq!(a.waypoints, b.waypoints);
    }
}
