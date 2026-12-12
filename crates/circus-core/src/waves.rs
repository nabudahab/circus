//! Waveform values: opens VCD, FST and GHW from bytes with `wellen`, loads
//! only the signals asked for, and answers values and clock edges by time.
//!
//! Waveform names are dotted full names (`TOP.tb.dut.pc_q`). A signal the
//! waveform does not record, or a time before its first value, is reported as
//! missing with the reason; nothing is inferred.

use crate::eval::{Bit, Value};
use crate::graph::Edge;
use std::collections::BTreeMap;
use std::io::Cursor;
use wellen::{Hierarchy, LoadOptions, Signal, SignalRef, SignalSource, SignalValueRef, Time, TimescaleUnit, VarRef};

pub struct Waves {
    hierarchy: Hierarchy,
    source: SignalSource,
    time_table: Vec<Time>,
    /// Loaded signals by `SignalRef::index()`.
    loaded: BTreeMap<usize, Signal>,
}

/// The scope chosen for the design top, and every candidate considered.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ScopeChoice {
    /// Scopes whose variables include every top-level port, best first.
    pub candidates: Vec<String>,
    /// Set when exactly one candidate is best and records no port with
    /// another width than the design's.
    pub scope: Option<String>,
    /// Each port of a candidate recorded with another width, in candidate order.
    pub conflicts: Vec<String>,
}

/// One change of a signal: its time and value.
pub type Change = (u64, Value);

impl Waves {
    /// Opens a waveform held in memory. The format is detected from the bytes.
    pub fn open(bytes: Vec<u8>) -> Result<Waves, String> {
        // Single-threaded: the WebAssembly build has no threads.
        let options = LoadOptions { multi_thread: false, remove_scopes_with_empty_name: false };
        let header = wellen::viewers::read_header(Cursor::new(bytes), &options).map_err(|e| e.to_string())?;
        let body = wellen::viewers::read_body(header.body, &header.hierarchy, None).map_err(|e| e.to_string())?;
        Ok(Waves { hierarchy: header.hierarchy, source: body.source, time_table: body.time_table, loaded: BTreeMap::new() })
    }

    pub fn start(&self) -> u64 {
        self.time_table.first().copied().unwrap_or(0)
    }

    pub fn end(&self) -> u64 {
        self.time_table.last().copied().unwrap_or(0)
    }

    /// The timescale as text (`1ns`, `10ps`), when the file states one.
    pub fn timescale(&self) -> Option<String> {
        let ts = self.hierarchy.timescale()?;
        let unit = match ts.unit {
            TimescaleUnit::ZeptoSeconds => "zs",
            TimescaleUnit::AttoSeconds => "as",
            TimescaleUnit::FemtoSeconds => "fs",
            TimescaleUnit::PicoSeconds => "ps",
            TimescaleUnit::NanoSeconds => "ns",
            TimescaleUnit::MicroSeconds => "us",
            TimescaleUnit::MilliSeconds => "ms",
            TimescaleUnit::Seconds => "s",
            TimescaleUnit::Unknown => return None,
        };
        Some(format!("{}{unit}", ts.factor))
    }

    /// True when `path` names a scope in the waveform.
    pub fn has_scope(&self, path: &str) -> bool {
        let names: Vec<&str> = path.split('.').collect();
        self.hierarchy.lookup_scope(&names).is_some()
    }

    /// Every scope's full name, sorted.
    pub fn scopes(&self) -> Vec<String> {
        let mut out: Vec<String> = self.hierarchy.all_scopes().map(|s| self.hierarchy[s].full_name(&self.hierarchy)).collect();
        out.sort();
        out.dedup();
        out
    }

    fn var(&self, path: &str) -> Option<VarRef> {
        let names: Vec<&str> = path.split('.').collect();
        let (name, scopes) = names.split_last()?;
        self.hierarchy.lookup_var(scopes, *name).or_else(|| {
            // A one-element unpacked array is recorded as its element, `stages[0]`,
            // which wellen reads as a scope `stages` holding one var `[0]`.
            let h = &self.hierarchy;
            let scope = &h[h.lookup_scope(&names)?];
            if scope.scopes(h).next().is_some() {
                return None;
            }
            let mut vars = scope.vars(h);
            let only = vars.next()?;
            let index = h[only].name(h).strip_prefix('[')?.strip_suffix(']')?;
            (vars.next().is_none() && index.parse::<i64>().is_ok()).then_some(only)
        })
    }

    /// Width of a recorded signal.
    pub fn width(&self, path: &str) -> Option<u32> {
        self.var(path).and_then(|v| self.hierarchy[v].length(&self.hierarchy))
    }

    /// The bit range the waveform declares for `path` (`[31:16]`), when it
    /// states one. A one-bit signal with no index has none.
    pub fn range(&self, path: &str) -> Option<String> {
        let var = &self.hierarchy[self.var(path)?];
        var.index().map(|i| if i.msb() == i.lsb() { format!("[{}]", i.msb()) } else { format!("[{}:{}]", i.msb(), i.lsb()) })
    }

    /// True when the waveform records `path`.
    pub fn has_signal(&self, path: &str) -> bool {
        self.var(path).is_some()
    }

    /// Loads `path` if needed and returns the loaded signal.
    fn signal(&mut self, path: &str) -> Result<&Signal, String> {
        let var = self.var(path).ok_or_else(|| format!("no data: the waveform has no signal `{path}`"))?;
        let sref: SignalRef = self.hierarchy[var].signal_ref();
        let key = sref.index();
        if !self.loaded.contains_key(&key) {
            for s in self.source.load_signals(&[sref], &self.hierarchy, false) {
                self.loaded.insert(s.signal_ref().index(), s);
            }
        }
        self.loaded.get(&key).ok_or_else(|| format!("no data: `{path}` could not be loaded"))
    }

    /// Index of the last change of `sig` at or before `time`, if any.
    fn change_at_or_before(&self, sig: &Signal, time: u64) -> Option<usize> {
        let ti = self.time_table.partition_point(|t| *t <= time);
        let ti = ti.checked_sub(1)? as u32;
        sig.time_indices().partition_point(|i| *i <= ti).checked_sub(1)
    }

    fn change_time(&self, sig: &Signal, i: usize) -> u64 {
        self.time_table[sig.time_indices()[i] as usize]
    }

    fn decode(path: &str, v: SignalValueRef<'_>) -> Result<Value, String> {
        match v {
            SignalValueRef::BitVec(bv) => {
                let bits: Vec<Bit> = (0..bv.width()).map(|i| bit(bv.get_bit(i))).collect();
                Ok(Value::from_bits_lsb(&bits))
            }
            SignalValueRef::Event => Err(format!("no data: `{path}` is an event, not a bit vector")),
            SignalValueRef::Real(_) => Err(format!("no data: `{path}` is a real, not a bit vector")),
            SignalValueRef::String(_) => Err(format!("no data: `{path}` is a string, not a bit vector")),
        }
    }

    /// The settled value of `path` at `time` (the last change at or before it).
    pub fn value_at(&mut self, path: &str, time: u64) -> Result<Value, String> {
        self.signal(path)?;
        let sig = self.loaded_signal(path);
        let i = self.change_at_or_before(sig, time).ok_or_else(|| format!("no data: `{path}` has no value at or before {time}"))?;
        Waves::decode(path, sig.data().get_value_at(i))
    }

    fn loaded_signal(&self, path: &str) -> &Signal {
        let var = self.var(path).expect("loaded signal has a variable");
        &self.loaded[&self.hierarchy[var].signal_ref().index()]
    }

    /// The value just before `time`: the last change strictly earlier.
    pub fn value_before(&mut self, path: &str, time: u64) -> Result<Value, String> {
        match time.checked_sub(1) {
            Some(t) => self.value_at(path, t),
            None => Err(format!("no data: nothing is recorded before time 0 for `{path}`")),
        }
    }

    /// Time of the last change of `path` at or before `time`.
    pub fn last_change(&mut self, path: &str, time: u64) -> Result<Option<u64>, String> {
        self.signal(path)?;
        let sig = self.loaded_signal(path);
        Ok(self.change_at_or_before(sig, time).map(|i| self.change_time(sig, i)))
    }

    /// Time of the first change of `path` strictly after `time`.
    pub fn next_change(&mut self, path: &str, time: u64) -> Result<Option<u64>, String> {
        self.signal(path)?;
        let sig = self.loaded_signal(path);
        let next = match self.change_at_or_before(sig, time) {
            Some(i) => i + 1,
            None => 0,
        };
        Ok((next < sig.time_indices().len()).then(|| self.change_time(sig, next)))
    }

    /// Bit 0 of change `i`, or `x` when it is not a bit vector.
    fn bit0(sig: &Signal, i: usize) -> Bit {
        match sig.data().get_value_at(i) {
            SignalValueRef::BitVec(bv) if bv.width() > 0 => bit(bv.get_bit(0)),
            _ => Bit::X,
        }
    }

    /// Active edges of `path` (its bit 0) at or before `time`, latest first,
    /// at most `limit` of them. A posedge is 0→1/x/z or x/z→1; a negedge is
    /// the mirror image. The first recorded value is not an edge.
    pub fn edges_back(&mut self, path: &str, time: u64, edge: Edge, limit: usize) -> Result<Vec<u64>, String> {
        self.signal(path)?;
        let sig = self.loaded_signal(path);
        let mut out = Vec::new();
        let Some(mut i) = self.change_at_or_before(sig, time) else {
            return Ok(out);
        };
        while i > 0 && out.len() < limit {
            if is_edge(Waves::bit0(sig, i - 1), Waves::bit0(sig, i), edge) {
                let t = self.change_time(sig, i);
                if out.last() != Some(&t) {
                    out.push(t);
                }
            }
            i -= 1;
        }
        Ok(out)
    }

    /// Active edges of `path` in `[start, end]`, in time order.
    pub fn edges(&mut self, path: &str, start: u64, end: u64, edge: Edge) -> Result<Vec<u64>, String> {
        self.signal(path)?;
        let sig = self.loaded_signal(path);
        let mut out = Vec::new();
        let Some(hi) = self.change_at_or_before(sig, end) else {
            return Ok(out);
        };
        let lo = match start.checked_sub(1) {
            Some(before) => self.change_at_or_before(sig, before).map_or(0, |i| i + 1),
            None => 0,
        };
        for i in lo.max(1)..=hi {
            if is_edge(Waves::bit0(sig, i - 1), Waves::bit0(sig, i), edge) {
                let t = self.change_time(sig, i);
                if out.last() != Some(&t) {
                    out.push(t);
                }
            }
        }
        Ok(out)
    }

    /// Every change of `path` in time order.
    pub fn changes(&mut self, path: &str) -> Result<Vec<Change>, String> {
        self.signal(path)?;
        let sig = self.loaded_signal(path);
        (0..sig.time_indices().len()).map(|i| Ok((self.change_time(sig, i), Waves::decode(path, sig.data().get_value_at(i))?))).collect()
    }

    /// Finds the scope that corresponds to the design top: a scope whose
    /// variables include every name in `ports` (name, design width). Several
    /// candidates are ranked by a recorded module type of `top`, then by how
    /// many ports the scope records with the design's width, then by how many
    /// of `names` (the top's ports, signals and instances) appear among its
    /// variables and child scopes. The best is chosen only when it is the
    /// only one with that rank and no port contradicts the design: a scope
    /// that records another width is of another module or an older build.
    /// Otherwise the scope is left unset for the user to choose.
    pub fn derive_scope(&self, top: &str, ports: &[(&str, u32)], names: &[&str]) -> ScopeChoice {
        let h = &self.hierarchy;
        type Rank = (bool, usize, usize);
        let mut ranked: Vec<(Rank, String, Vec<String>)> = Vec::new();
        for s in h.all_scopes() {
            let scope = &h[s];
            let vars: Vec<(&str, Option<u32>)> = scope.vars(h).map(|v| (h[v].name(h), h[v].length(h))).collect();
            if ports.is_empty() || !ports.iter().all(|(p, _)| vars.iter().any(|(n, _)| n == p)) {
                continue;
            }
            let sized = ports.iter().filter(|(p, w)| vars.iter().any(|(n, l)| n == p && *l == Some(*w))).count();
            let children: Vec<&str> = scope.scopes(h).map(|c| h[c].name(h)).collect();
            let score = names.iter().filter(|n| vars.iter().any(|(v, _)| v == *n) || children.contains(n)).count();
            let typed = scope.component(h) == Some(top);
            let full = scope.full_name(h);
            let conflicts = ports
                .iter()
                .filter_map(|(p, w)| {
                    let widths: Vec<u32> = vars.iter().filter(|(n, _)| n == p).filter_map(|(_, l)| *l).collect();
                    let other = widths.first().filter(|_| !widths.contains(w))?;
                    let bits = |n: u32| if n == 1 { "1 bit".to_string() } else { format!("{n} bits") };
                    Some(format!("{full}.{p} is recorded with {}, the design declares {}", bits(*other), bits(*w)))
                })
                .collect();
            ranked.push(((typed, sized, score), full, conflicts));
        }
        ranked.sort_by(|a, b| b.0.cmp(&a.0).then_with(|| a.1.cmp(&b.1)));
        ranked.dedup_by(|a, b| a.1 == b.1);
        let best = match ranked.as_slice() {
            [only] => Some(only),
            [first, second, ..] if first.0 != second.0 => Some(first),
            _ => None,
        };
        let scope = best.filter(|b| b.2.is_empty()).map(|b| b.1.clone());
        let conflicts = ranked.iter().flat_map(|r| r.2.iter().cloned()).collect();
        ScopeChoice { candidates: ranked.into_iter().map(|r| r.1).collect(), scope, conflicts }
    }
}

/// Maps wellen's nine-state bit to four states: `h`/`l` are 1/0, `u`, `w`, `-` are `x`.
fn bit(b: impl Into<u8>) -> Bit {
    match b.into() {
        0 | 7 => Bit::Zero,
        1 | 4 => Bit::One,
        3 => Bit::Z,
        _ => Bit::X,
    }
}

fn is_edge(prev: Bit, cur: Bit, edge: Edge) -> bool {
    let (from, to) = match edge {
        Edge::Pos => (Bit::Zero, Bit::One),
        Edge::Neg => (Bit::One, Bit::Zero),
    };
    prev != cur && (prev == from || cur == to)
}
