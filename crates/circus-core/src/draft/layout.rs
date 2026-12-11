//! Layered left-to-right layout with orthogonal edge routes.
//!
//! Layers come from the longest path over the edges once cycles are broken
//! (input ports pinned left, output ports right); order within a layer from
//! barycenter sweeps. Each edge leaves its source's right side and enters its
//! target's left side through its own pin: one exit pin per source signal
//! and one entry pin per incoming edge, `PITCH` apart, and a block grows to
//! hold its pins. A forward edge to the next layer bends in the channel
//! between them on a track of its own (edges of one source signal share
//! it); a longer forward edge runs along a lane above the blocks, and a
//! backward edge along a lane below, so no route crosses a block and no two
//! signals share a stretch of line.

use crate::diagram::Rect;
use crate::graph::Direction;
use std::collections::{BTreeMap, BTreeSet};

pub struct Layout {
    pub rects: Vec<Rect>,
    /// Per edge, its exit pin's offset below its source's top.
    pub exits: Vec<f64>,
    /// Per edge, its entry pin's offset below its target's top.
    pub entries: Vec<f64>,
    /// Per edge, its waypoints in order.
    pub waypoints: Vec<Vec<[f64; 2]>>,
    pub width: f64,
    pub height: f64,
}

/// Page margin, and the width of a channel no edge uses.
const MARGIN: f64 = 40.0;
/// Width of a channel between two columns that no edge uses.
const EMPTY_GAP: f64 = 100.0;
/// Clearance between stacked blocks: room for a value tag above and below a wire.
const VGAP: f64 = 60.0;
/// Horizontal run between a block side and the nearest track: room for a
/// value tag on every pin's stub.
const STUB: f64 = 90.0;
/// Spacing of tracks in a channel and of lanes above and below the blocks.
const TRACK: f64 = 20.0;
/// Spacing of pins along a block side: a tag beside one stub clears the next.
const PITCH: f64 = 30.0;

enum Route {
    Adjacent { gap: usize },
    Above { gap1: usize, gap2: usize, lane: usize },
    Below { gap1: usize, gap2: usize, lane: usize },
}

/// One vertical track in a channel: edges of one source signal to the next
/// layer, or one end of a lane route.
struct Item {
    /// The y of the stub from a source pin to the track, if any.
    sy: Option<f64>,
    /// The ys of the stubs from the track to target pins.
    tys: Vec<f64>,
    key: (f64, f64),
    /// (edge, which end: 0 first track, 1 second).
    ends: Vec<(usize, usize)>,
}

fn ceil10(v: f64) -> f64 {
    (v / 10.0).ceil() * 10.0
}

/// Offset of pin `i` of `n` along a side of length `h`, the pins centred.
fn pin(i: usize, n: usize, h: f64) -> f64 {
    h / 2.0 - (n as f64 - 1.0) * PITCH / 2.0 + i as f64 * PITCH
}

/// `edges` are (source, target) block indexes; `signals[i]` names the
/// source signal of edge `i`: edges of one source block and signal share an
/// exit pin and may share a track.
pub fn layout(sizes: &[(f64, f64)], sides: &[Option<Direction>], edges: &[(usize, usize)], signals: &[String]) -> Layout {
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

    // Pins: one exit per (source, signal), one entry per incoming edge.
    let mut out_groups: Vec<Vec<&str>> = vec![Vec::new(); n];
    let mut in_count = vec![0usize; n];
    for (i, &(s, d)) in edges.iter().enumerate() {
        if !out_groups[s].contains(&signals[i].as_str()) {
            out_groups[s].push(&signals[i]);
        }
        in_count[d] += 1;
    }
    let sizes: Vec<(f64, f64)> = sizes
        .iter()
        .enumerate()
        .map(|(v, &(w, h))| (w, h.max(ceil10(PITCH * (out_groups[v].len().max(in_count[v]) + 1) as f64))))
        .collect();

    // Routes and channel use.
    let (mut above, mut below) = (0usize, 0usize);
    let routes: Vec<Route> = edges
        .iter()
        .map(|&(s, d)| {
            let (ls, ld) = (layer[s], layer[d]);
            if ld == ls + 1 {
                Route::Adjacent { gap: ls + 1 }
            } else if ld > ls + 1 {
                above += 1;
                Route::Above { gap1: ls + 1, gap2: ld, lane: above - 1 }
            } else {
                below += 1;
                Route::Below { gap1: ls + 1, gap2: ld, lane: below - 1 }
            }
        })
        .collect();

    // y: lanes above, the columns centred on the tallest, lanes below.
    let top = MARGIN + TRACK * above as f64;
    let col_h: Vec<f64> =
        rows.iter().map(|r| r.iter().map(|&v| sizes[v].1).sum::<f64>() + VGAP * r.len().saturating_sub(1) as f64).collect();
    let max_h = col_h.iter().copied().fold(0.0, f64::max);
    let mut ys = vec![0f64; n];
    for (l, r) in rows.iter().enumerate() {
        let mut y = top + (((max_h - col_h[l]) / 2.0) / 10.0).floor() * 10.0;
        for &v in r {
            ys[v] = y;
            y += sizes[v].1 + VGAP;
        }
    }
    let bottom = top + max_h + VGAP;
    let height = bottom + TRACK * below as f64 + MARGIN;
    let center = |v: usize| ys[v] + sizes[v].1 / 2.0;

    // Pin order follows the other end's height so stubs do not cross.
    let mut exits = vec![0f64; edges.len()];
    let mut entries = vec![0f64; edges.len()];
    for v in 0..n {
        let mut groups: Vec<(f64, &str)> = out_groups[v]
            .iter()
            .map(|&sig| {
                let ts: Vec<f64> =
                    edges.iter().enumerate().filter(|(i, &(s, _))| s == v && signals[*i] == sig).map(|(_, &(_, d))| center(d)).collect();
                (ts.iter().sum::<f64>() / ts.len() as f64, sig)
            })
            .collect();
        groups.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
        let h = sizes[v].1;
        for (gi, &(_, sig)) in groups.iter().enumerate() {
            for (i, &(s, _)) in edges.iter().enumerate() {
                if s == v && signals[i] == sig {
                    exits[i] = pin(gi, groups.len(), h);
                }
            }
        }
    }
    for (v, &(_, h)) in sizes.iter().enumerate() {
        let mut ins: Vec<(f64, f64, usize)> =
            edges.iter().enumerate().filter(|(_, &(_, d))| d == v).map(|(i, &(s, _))| (ys[s] + exits[i], center(s), i)).collect();
        ins.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
        for (k, &(_, _, i)) in ins.iter().enumerate() {
            entries[i] = pin(k, ins.len(), h);
        }
    }
    let sy = |i: usize| ys[edges[i].0] + exits[i];
    let ty = |i: usize| ys[edges[i].1] + entries[i];

    // Tracks: one item per (channel, source, signal) for edges to the next
    // layer, one per lane end otherwise.
    let mut by_gap: Vec<Vec<Item>> = (0..=nl).map(|_| Vec::new()).collect();
    let mut trunk: BTreeMap<(usize, usize, &str), usize> = BTreeMap::new();
    for (i, r) in routes.iter().enumerate() {
        let (s, _) = edges[i];
        match r {
            Route::Adjacent { gap } => {
                if let Some(&k) = trunk.get(&(*gap, s, signals[i].as_str())) {
                    let it = &mut by_gap[*gap][k];
                    it.tys.push(ty(i));
                    it.ends.push((i, 0));
                } else {
                    trunk.insert((*gap, s, signals[i].as_str()), by_gap[*gap].len());
                    by_gap[*gap].push(Item { sy: Some(sy(i)), tys: vec![ty(i)], key: (sy(i), ty(i)), ends: vec![(i, 0)] });
                }
            }
            Route::Above { gap1, gap2, .. } | Route::Below { gap1, gap2, .. } => {
                by_gap[*gap1].push(Item { sy: Some(sy(i)), tys: vec![], key: (sy(i), ty(i)), ends: vec![(i, 0)] });
                by_gap[*gap2].push(Item { sy: None, tys: vec![ty(i)], key: (ty(i), sy(i)), ends: vec![(i, 1)] });
            }
        }
    }
    // A track whose source stub lies at the height of another track's target
    // stub must come first, or the two stubs would overlap.
    let orders: Vec<Vec<usize>> = by_gap.iter().map(|items| track_order(items)).collect();

    // x: gap 0 is the left margin, gap k precedes layer k, gap nl follows the last.
    let gap_w = |g: usize| match by_gap[g].len() {
        0 if g == 0 || g == nl => MARGIN,
        // Columns with no edge between them still keep apart.
        0 => EMPTY_GAP,
        k => 2.0 * STUB + TRACK * (k - 1) as f64,
    };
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
    let mut rects = vec![Rect { x: 0.0, y: 0.0, w: 0.0, h: 0.0 }; n];
    for (l, r) in rows.iter().enumerate() {
        for &v in r {
            let (w, h) = sizes[v];
            // Centre narrower blocks in their column.
            let dx = (((col_w[l] - w) / 2.0) / 10.0).floor() * 10.0;
            rects[v] = Rect { x: col_x[l] + dx, y: ys[v], w, h };
        }
    }
    let mut track_x = vec![[0f64; 2]; edges.len()];
    for (g, items) in by_gap.iter().enumerate() {
        let w = gap_w(g);
        let first = gap_x[g] + (w - TRACK * (items.len().max(1) - 1) as f64) / 2.0;
        for (t, &k) in orders[g].iter().enumerate() {
            for &(i, which) in &items[k].ends {
                track_x[i][which] = first + TRACK * t as f64;
            }
        }
    }
    let waypoints = routes
        .iter()
        .enumerate()
        .map(|(i, r)| {
            let (a, b) = (sy(i), ty(i));
            let [x1, x2] = track_x[i];
            match r {
                Route::Adjacent { .. } => vec![[x1, a], [x1, b]],
                Route::Above { lane, .. } => {
                    let ly = top - TRACK * (*lane as f64 + 1.0);
                    vec![[x1, a], [x1, ly], [x2, ly], [x2, b]]
                }
                Route::Below { lane, .. } => {
                    let ly = bottom + TRACK * *lane as f64;
                    vec![[x1, a], [x1, ly], [x2, ly], [x2, b]]
                }
            }
        })
        .collect();
    Layout { rects, exits, entries, waypoints, width, height }
}

/// Orders a channel's tracks left to right: by key, except that a track
/// with a source stub at height y precedes every track with a target stub
/// at y. A cycle of such constraints falls back to key order.
fn track_order(items: &[Item]) -> Vec<usize> {
    let k = items.len();
    let before = |a: usize, b: usize| a != b && items[a].sy.is_some_and(|y| items[b].tys.contains(&y));
    let mut placed = vec![false; k];
    let mut out = Vec::with_capacity(k);
    let by_key = |c: &[usize]| {
        c.iter().copied().min_by(|&a, &b| items[a].key.partial_cmp(&items[b].key).unwrap_or(std::cmp::Ordering::Equal).then(a.cmp(&b)))
    };
    while out.len() < k {
        let free: Vec<usize> = (0..k).filter(|&b| !placed[b] && !(0..k).any(|a| !placed[a] && before(a, b))).collect();
        let pick = by_key(&free).or_else(|| by_key(&(0..k).filter(|&b| !placed[b]).collect::<Vec<_>>())).expect("an unplaced track");
        placed[pick] = true;
        out.push(pick);
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sig(names: &[&str]) -> Vec<String> {
        names.iter().map(|s| s.to_string()).collect()
    }

    /// Every edge's full polyline: exit pin, waypoints, entry pin.
    fn polylines(l: &Layout, edges: &[(usize, usize)]) -> Vec<Vec<[f64; 2]>> {
        edges
            .iter()
            .enumerate()
            .map(|(i, &(s, d))| {
                let (a, b) = (l.rects[s], l.rects[d]);
                let mut pts = vec![[a.x + a.w, a.y + l.exits[i]]];
                pts.extend(l.waypoints[i].iter().copied());
                pts.push([b.x, b.y + l.entries[i]]);
                pts
            })
            .collect()
    }

    /// Length shared by two axis-aligned segments on one line.
    fn shared(p: [[f64; 2]; 2], q: [[f64; 2]; 2]) -> f64 {
        let span = |a: f64, b: f64| (a.min(b), a.max(b));
        if p[0][1] == p[1][1] && q[0][1] == q[1][1] && p[0][1] == q[0][1] {
            let (a, b) = (span(p[0][0], p[1][0]), span(q[0][0], q[1][0]));
            return a.1.min(b.1) - a.0.max(b.0);
        }
        if p[0][0] == p[1][0] && q[0][0] == q[1][0] && p[0][0] == q[0][0] {
            let (a, b) = (span(p[0][1], p[1][1]), span(q[0][1], q[1][1]));
            return a.1.min(b.1) - a.0.max(b.0);
        }
        0.0
    }

    /// Pairs of edges of different signals that share a stretch of line.
    fn unrelated_overlaps(lines: &[Vec<[f64; 2]>], signals: &[String]) -> Vec<(usize, usize)> {
        let mut out = Vec::new();
        for i in 0..lines.len() {
            for j in i + 1..lines.len() {
                if signals[i] == signals[j] {
                    continue;
                }
                let hit = lines[i].windows(2).any(|p| lines[j].windows(2).any(|q| shared([p[0], p[1]], [q[0], q[1]]) > 0.0));
                if hit {
                    out.push((i, j));
                }
            }
        }
        out
    }

    fn check_orthogonal(lines: &[Vec<[f64; 2]>]) {
        for pts in lines {
            for p in pts.windows(2) {
                assert!(p[0][0] == p[1][0] || p[0][1] == p[1][1], "{pts:?}");
            }
        }
    }

    #[test]
    fn chain_with_feedback() {
        // in -> a -> b -> out, b -> a feedback.
        let sizes = vec![(40.0, 40.0); 4];
        let sides = vec![Some(Direction::In), None, None, Some(Direction::Out)];
        let edges = vec![(0, 1), (1, 2), (2, 3), (2, 1)];
        let signals = sig(&["i", "a", "b", "b"]);
        let l = layout(&sizes, &sides, &edges, &signals);
        let xs: Vec<f64> = l.rects.iter().map(|r| r.x).collect();
        assert!(xs[0] < xs[1] && xs[1] < xs[2] && xs[2] < xs[3], "{xs:?}");
        // The feedback edge runs below every block.
        let lowest = l.rects.iter().map(|r| r.y + r.h).fold(0.0, f64::max);
        assert!(l.waypoints[3][1][1] > lowest);
        let lines = polylines(&l, &edges);
        check_orthogonal(&lines);
        assert_eq!(unrelated_overlaps(&lines, &signals), vec![]);
    }

    #[test]
    fn independent_inputs_to_one_mux_enter_apart() {
        // Two sources drive one mux; the mux drives an output.
        let sizes = vec![(40.0, 40.0), (40.0, 40.0), (30.0, 80.0), (40.0, 40.0)];
        let sides = vec![None, None, None, Some(Direction::Out)];
        let edges = vec![(0, 2), (1, 2), (2, 3)];
        let signals = sig(&["a", "b", "m"]);
        let l = layout(&sizes, &sides, &edges, &signals);
        assert_ne!(l.entries[0], l.entries[1]);
        assert!((l.entries[0] - l.entries[1]).abs() >= PITCH);
        let lines = polylines(&l, &edges);
        check_orthogonal(&lines);
        assert_eq!(unrelated_overlaps(&lines, &signals), vec![]);
    }

    #[test]
    fn connections_between_two_blocks_get_their_own_pins() {
        // Three signals from a to b, a fourth signal from a to c.
        let sizes = vec![(160.0, 100.0), (160.0, 100.0), (160.0, 100.0)];
        let sides = vec![None; 3];
        let edges = vec![(0, 1), (0, 1), (0, 1), (0, 2)];
        let signals = sig(&["x", "y", "z", "w"]);
        let l = layout(&sizes, &sides, &edges, &signals);
        let exits: BTreeSet<i64> = l.exits.iter().map(|&e| e as i64).collect();
        let entries: BTreeSet<i64> = l.entries[..3].iter().map(|&e| e as i64).collect();
        assert_eq!((exits.len(), entries.len()), (4, 3), "{:?} {:?}", l.exits, l.entries);
        let lines = polylines(&l, &edges);
        check_orthogonal(&lines);
        assert_eq!(unrelated_overlaps(&lines, &signals), vec![]);
        // Pins fit on their block.
        for (i, &(s, d)) in edges.iter().enumerate() {
            assert!(l.exits[i] > 0.0 && l.exits[i] < l.rects[s].h);
            assert!(l.entries[i] > 0.0 && l.entries[i] < l.rects[d].h);
        }
    }

    #[test]
    fn one_signal_shares_a_pin_and_a_track() {
        let sizes = vec![(40.0, 40.0); 3];
        let sides = vec![None; 3];
        let edges = vec![(0, 1), (0, 2)];
        let signals = sig(&["q", "q"]);
        let l = layout(&sizes, &sides, &edges, &signals);
        assert_eq!(l.exits[0], l.exits[1]);
        assert_eq!(l.waypoints[0][0], l.waypoints[1][0]);
    }

    #[test]
    fn stacked_blocks_leave_room_for_tags() {
        let sizes = vec![(40.0, 40.0); 4];
        let sides = vec![None; 4];
        let edges = vec![(0, 2), (1, 3), (0, 3)];
        let l = layout(&sizes, &sides, &edges, &sig(&["a", "b", "a"]));
        for i in 0..4 {
            for j in 0..4 {
                let (a, b) = (l.rects[i], l.rects[j]);
                if i != j && a.x == b.x && a.y < b.y {
                    assert!(b.y - (a.y + a.h) >= VGAP, "{a:?} {b:?}");
                }
            }
        }
    }

    #[test]
    fn crossing_stubs_keep_apart() {
        // a exits at the height where b's edge enters and the reverse: the
        // track order puts each exit stub before the matching entry stub.
        let sizes = vec![(40.0, 40.0), (40.0, 40.0), (40.0, 40.0), (40.0, 40.0), (40.0, 40.0)];
        let sides = vec![None; 5];
        let edges = vec![(0, 2), (0, 3), (1, 2), (1, 3), (1, 4)];
        let signals = sig(&["a", "a2", "b", "b2", "b3"]);
        let l = layout(&sizes, &sides, &edges, &signals);
        let lines = polylines(&l, &edges);
        check_orthogonal(&lines);
        assert_eq!(unrelated_overlaps(&lines, &signals), vec![]);
    }

    #[test]
    fn deterministic() {
        let sizes = vec![(40.0, 40.0); 5];
        let sides = vec![None; 5];
        let edges = vec![(0, 2), (1, 2), (2, 3), (0, 4), (4, 3)];
        let signals = sig(&["a", "b", "c", "a", "d"]);
        let a = layout(&sizes, &sides, &edges, &signals);
        let b = layout(&sizes, &sides, &edges, &signals);
        assert_eq!(a.rects, b.rects);
        assert_eq!(a.waypoints, b.waypoints);
        assert_eq!((a.exits, a.entries), (b.exits, b.entries));
    }
}
