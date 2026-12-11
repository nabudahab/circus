//! Signal connectivity of each module, derived from the implementation graph:
//! combinational edges (assignments and comb paths through child instances),
//! register D inputs, pure-wire aliases, and which ports carry clocks and resets.

use crate::graph::{AssignKind, Direction, Expr, ImplGraph, Module, Source};
use std::collections::{BTreeMap, BTreeSet, VecDeque};

/// How a destination is reached from a source within one clock cycle.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
pub enum Hop {
    /// Through combinational logic only.
    Comb,
    /// Through combinational logic into a register's D input.
    Seq,
}

#[derive(Debug, Clone, Default)]
pub struct ModNet {
    /// Every port, signal and register name of the module.
    pub names: BTreeSet<String>,
    pub instances: BTreeSet<String>,
    /// Source signal to the signals it drives combinationally.
    pub comb: BTreeMap<String, BTreeSet<String>>,
    pub comb_rev: BTreeMap<String, BTreeSet<String>>,
    /// Source signal to the registers whose D input reads it (clock and reset excluded).
    pub seq: BTreeMap<String, BTreeSet<String>>,
    /// Register signal to its clock (alias root).
    pub reg_clock: BTreeMap<String, String>,
    /// Pure-wire alias classes: name to the class's smallest name.
    alias: BTreeMap<String, String>,
    /// Input port to the output ports it reaches combinationally.
    pub port_paths: BTreeMap<String, BTreeSet<String>>,
    /// Input port to the output ports it reaches through exactly one register
    /// (here or in a child), its clock and reset excluded.
    pub port_seq_paths: BTreeMap<String, BTreeSet<String>>,
    pub clock_ports: BTreeSet<String>,
    pub reset_ports: BTreeSet<String>,
    /// First assignment to each target, for evidence.
    pub driver: BTreeMap<String, Source>,
}

impl ModNet {
    pub fn root<'a>(&'a self, name: &'a str) -> &'a str {
        self.alias.get(name).map(String::as_str).unwrap_or(name)
    }

    /// Every signal reachable from `from` through combinational logic, `from` included.
    pub fn comb_closure(&self, from: &str) -> BTreeSet<String> {
        let mut seen = BTreeSet::new();
        let mut queue = VecDeque::new();
        seen.insert(from.to_string());
        queue.push_back(from.to_string());
        while let Some(s) = queue.pop_front() {
            if let Some(next) = self.comb.get(&s) {
                for t in next {
                    if seen.insert(t.clone()) {
                        queue.push_back(t.clone());
                    }
                }
            }
        }
        seen
    }

    /// Whether `from` reaches `to` within one clock cycle: through
    /// combinational logic, optionally ending at a register's D input.
    pub fn reach(&self, from: &str, to: &str) -> Option<Hop> {
        let closure = self.comb_closure(from);
        if from != to && closure.contains(to) {
            return Some(Hop::Comb);
        }
        if closure.iter().any(|s| self.seq.get(s).is_some_and(|r| r.contains(to))) {
            return Some(Hop::Seq);
        }
        None
    }

    /// Clocks (alias roots) of the registers in the combinational fan-in of
    /// `s`, `s` included. Empty when `s` depends only on ports and constants.
    pub fn domain(&self, s: &str) -> BTreeSet<String> {
        let mut seen = BTreeSet::new();
        let mut queue = VecDeque::new();
        seen.insert(s.to_string());
        queue.push_back(s.to_string());
        let mut clocks = BTreeSet::new();
        while let Some(v) = queue.pop_front() {
            if let Some(c) = self.reg_clock.get(&v) {
                clocks.insert(c.clone());
                continue;
            }
            if let Some(prev) = self.comb_rev.get(&v) {
                for p in prev {
                    if seen.insert(p.clone()) {
                        queue.push_back(p.clone());
                    }
                }
            }
        }
        clocks
    }

    pub fn is_register(&self, s: &str) -> bool {
        self.reg_clock.contains_key(s)
    }

    fn add_comb(&mut self, s: &str, t: &str) {
        self.comb.entry(s.to_string()).or_default().insert(t.to_string());
        self.comb_rev.entry(t.to_string()).or_default().insert(s.to_string());
    }
}

/// Connectivity of every module in the graph.
#[derive(Debug, Clone, Default)]
pub struct Nets {
    pub mods: BTreeMap<String, ModNet>,
}

impl Nets {
    pub fn new(graph: &ImplGraph) -> Nets {
        let mut nets = Nets::default();
        let mut visiting = BTreeSet::new();
        for name in graph.modules.keys() {
            nets.build(graph, name, &mut visiting);
        }
        nets
    }

    pub fn get(&self, module: &str) -> Option<&ModNet> {
        self.mods.get(module)
    }

    fn build(&mut self, graph: &ImplGraph, name: &str, visiting: &mut BTreeSet<String>) {
        if self.mods.contains_key(name) || !visiting.insert(name.to_string()) {
            return;
        }
        let Some(m) = graph.modules.get(name) else {
            return;
        };
        for i in &m.instances {
            self.build(graph, &i.module, visiting);
        }
        let net = module_net(graph, m, &self.mods);
        self.mods.insert(name.to_string(), net);
        visiting.remove(name);
    }
}

fn alias_classes(m: &Module) -> BTreeMap<String, String> {
    // Union-find over `assign a = b;` with no select and no condition.
    let mut parent: BTreeMap<String, String> = BTreeMap::new();
    fn find(parent: &mut BTreeMap<String, String>, x: &str) -> String {
        let mut r = x.to_string();
        while let Some(p) = parent.get(&r) {
            if p == &r {
                break;
            }
            r = p.clone();
        }
        r
    }
    for a in &m.assignments {
        if a.kind != AssignKind::Comb || a.bits.is_some() || !a.conditions.is_empty() {
            continue;
        }
        if let Expr::Sig { sig, bits: None } = &a.rhs {
            let ra = find(&mut parent, &a.target);
            let rb = find(&mut parent, sig);
            if ra != rb {
                // The smaller name becomes the root, so roots are deterministic.
                let (lo, hi) = if ra < rb { (ra, rb) } else { (rb, ra) };
                parent.insert(hi, lo.clone());
                parent.entry(lo.clone()).or_insert(lo);
            }
        }
    }
    let keys: Vec<String> = parent.keys().cloned().collect();
    keys.into_iter().map(|k| (k.clone(), find(&mut parent, &k))).collect()
}

fn module_net(graph: &ImplGraph, m: &Module, done: &BTreeMap<String, ModNet>) -> ModNet {
    let mut net = ModNet { alias: alias_classes(m), ..Default::default() };
    for p in &m.ports {
        net.names.insert(p.name.clone());
    }
    for s in &m.signals {
        net.names.insert(s.name.clone());
    }
    for r in &m.registers {
        net.names.insert(r.signal.clone());
    }
    for i in &m.instances {
        net.instances.insert(i.name.clone());
    }
    for r in &m.registers {
        let clock = net.root(&r.clock).to_string();
        net.reg_clock.insert(r.signal.clone(), clock);
    }
    for a in &m.assignments {
        if let Some(src) = &a.source {
            net.driver.entry(a.target.clone()).or_insert_with(|| src.clone());
        }
        match a.kind {
            AssignKind::Comb => {
                for s in &a.sources {
                    net.add_comb(s, &a.target);
                }
            }
            AssignKind::Seq => {
                let reg = m.register(&a.target);
                let clock = reg.map(|r| r.clock.as_str());
                let reset = reg.and_then(|r| r.reset.as_ref()).map(|r| r.signal.as_str());
                for s in &a.sources {
                    if Some(s.as_str()) == clock || Some(s.as_str()) == reset {
                        continue;
                    }
                    net.seq.entry(s.clone()).or_default().insert(a.target.clone());
                }
            }
        }
    }
    // Comb paths through child instances.
    for inst in &m.instances {
        let (Some(child), Some(child_mod)) = (done.get(&inst.module), graph.modules.get(&inst.module)) else {
            continue;
        };
        let dir = |p: &str| child_mod.ports.iter().find(|q| q.name == p).map(|q| q.dir);
        for cin in &inst.connections {
            if !matches!(dir(&cin.port), Some(Direction::In | Direction::Inout)) {
                continue;
            }
            let empty = BTreeSet::new();
            let comb_outs = child.port_paths.get(&cin.port).unwrap_or(&empty);
            // A register inside the child: the outputs it drives are loaded from this input.
            let seq_outs = child.port_seq_paths.get(&cin.port).unwrap_or(&empty);
            for cout in &inst.connections {
                if !matches!(dir(&cout.port), Some(Direction::Out | Direction::Inout)) {
                    continue;
                }
                for s in &cin.sources {
                    for t in &cout.sources {
                        if comb_outs.contains(&cout.port) && s != t {
                            net.add_comb(s, t);
                        }
                        if seq_outs.contains(&cout.port) {
                            net.seq.entry(s.clone()).or_default().insert(t.clone());
                        }
                    }
                }
            }
        }
    }
    // Port-to-port comb paths, for this module's parents.
    let outputs: BTreeSet<&str> =
        m.ports.iter().filter(|p| matches!(p.dir, Direction::Out | Direction::Inout)).map(|p| p.name.as_str()).collect();
    for p in m.ports.iter().filter(|p| matches!(p.dir, Direction::In | Direction::Inout)) {
        let reach: BTreeSet<String> =
            net.comb_closure(&p.name).into_iter().filter(|s| s != &p.name && outputs.contains(s.as_str())).collect();
        if !reach.is_empty() {
            net.port_paths.insert(p.name.clone(), reach);
        }
        let loaded: BTreeSet<String> = net
            .comb_closure(&p.name)
            .iter()
            .filter_map(|s| net.seq.get(s))
            .flatten()
            .flat_map(|r| net.comb_closure(r))
            .filter(|s| outputs.contains(s.as_str()))
            .collect();
        if !loaded.is_empty() {
            net.port_seq_paths.insert(p.name.clone(), loaded);
        }
    }
    // Clock and reset ports: used as such here or by a child.
    let port_by_root: BTreeMap<String, String> = m.ports.iter().map(|p| (net.root(&p.name).to_string(), p.name.clone())).collect();
    let mut clock_roots: BTreeSet<String> = m.registers.iter().map(|r| net.root(&r.clock).to_string()).collect();
    let mut reset_roots: BTreeSet<String> =
        m.registers.iter().filter_map(|r| r.reset.as_ref()).map(|r| net.root(&r.signal).to_string()).collect();
    for inst in &m.instances {
        let Some(child) = done.get(&inst.module) else { continue };
        for c in &inst.connections {
            let set = if child.clock_ports.contains(&c.port) {
                &mut clock_roots
            } else if child.reset_ports.contains(&c.port) {
                &mut reset_roots
            } else {
                continue;
            };
            for s in &c.sources {
                set.insert(net.root(s).to_string());
            }
        }
    }
    net.clock_ports = clock_roots.iter().filter_map(|r| port_by_root.get(r).cloned()).collect();
    net.reset_ports = reset_roots.iter().filter_map(|r| port_by_root.get(r).cloned()).collect();
    net
}

/// Glob match where `*` matches any run of characters.
pub fn glob_match(pattern: &str, name: &str) -> bool {
    let p: Vec<char> = pattern.chars().collect();
    let n: Vec<char> = name.chars().collect();
    let (mut pi, mut ni) = (0, 0);
    let (mut star, mut mark) = (None, 0);
    while ni < n.len() {
        if pi < p.len() && p[pi] != '*' && p[pi] == n[ni] {
            pi += 1;
            ni += 1;
        } else if pi < p.len() && p[pi] == '*' {
            star = Some(pi);
            mark = ni;
            pi += 1;
        } else if let Some(s) = star {
            pi = s + 1;
            mark += 1;
            ni = mark;
        } else {
            return false;
        }
    }
    while pi < p.len() && p[pi] == '*' {
        pi += 1;
    }
    pi == p.len()
}

/// Up to five names close to `name`, for "did you mean" lists.
pub fn suggest<'a>(name: &str, candidates: impl IntoIterator<Item = &'a String>) -> Vec<String> {
    fn dist(a: &str, b: &str) -> usize {
        let a: Vec<char> = a.chars().collect();
        let b: Vec<char> = b.chars().collect();
        let mut prev: Vec<usize> = (0..=b.len()).collect();
        for i in 1..=a.len() {
            let mut cur = vec![i; b.len() + 1];
            for j in 1..=b.len() {
                let cost = usize::from(a[i - 1] != b[j - 1]);
                cur[j] = (prev[j] + 1).min(cur[j - 1] + 1).min(prev[j - 1] + cost);
            }
            prev = cur;
        }
        prev[b.len()]
    }
    let mut scored: Vec<(usize, &String)> = candidates
        .into_iter()
        .map(|c| (dist(name, c), c))
        .filter(|(d, c)| *d <= 2.max(name.len() / 3) || c.starts_with(name) || name.starts_with(c.as_str()))
        .collect();
    scored.sort();
    scored.into_iter().take(5).map(|(_, c)| c.clone()).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn globs() {
        assert!(glob_match("ifid_*", "ifid_instr"));
        assert!(glob_match("*", "x"));
        assert!(glob_match("a*b*c", "aXbYc"));
        assert!(!glob_match("ifid_*", "idex_a"));
        assert!(glob_match("pc_q", "pc_q"));
    }

    #[test]
    fn suggestions() {
        let names: Vec<String> = ["pc_q", "pc_next", "rom_data"].iter().map(|s| s.to_string()).collect();
        assert_eq!(suggest("pc_d", &names), ["pc_q"]);
    }
}
