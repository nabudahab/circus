use super::*;
use crate::check::check;
use crate::check::fixture::{block, module_block, omission, page};
use crate::check::tests::soc_graph;
use crate::graph::{AssignKind, Assignment, Connection, Expr, Instance, Module, Port};

const BUS: &str = r#"
[[interface]]
name = "bus"
clock = "clk"
reset = "rst_n"
reset_active = "low"
signal = [
  { name = "valid", role = "valid", dir = "out", width = 1 },
  { name = "ready", role = "ready", dir = "in", width = 1 },
  { name = "addr", role = "data", dir = "out", width = 16 },
  { name = "rdata", role = "data", dir = "in", width = 16 },
]
[[bundle]]
module = "core"
name = "dmem"
interface = "bus"
side = "initiator"
PREFIX_A
[[bundle]]
module = "mem"
name = "s"
interface = "bus"
side = "target"
PREFIX_B
"#;

fn ifaces(plain: bool) -> InterfaceSet {
    let text = if plain {
        BUS.replace("PREFIX_A", "prefix = \"dmem_\"").replace("PREFIX_B", "prefix = \"s_\"")
    } else {
        BUS.replace("PREFIX_A", "").replace("PREFIX_B", "")
    };
    InterfaceSet::parse([("if/bus.toml", text.as_str())]).unwrap()
}

fn soc_page() -> Page {
    let mut sync = module_block("sync", "u_sync", "sync2", 100.0, 100.0);
    sync.kind = Kind::Sync;
    page(
        "soc",
        Level::System,
        vec![
            block("btn", Kind::Port, "btn", 0.0, 100.0),
            sync,
            module_block("core", "u_core", "core", 200.0, 100.0),
            module_block("mem", "u_mem", "mem", 300.0, 100.0),
            block("led", Kind::Port, "led", 400.0, 100.0),
        ],
        &[
            ("e_btn", "btn", "sync", "btn u_sync.d"),
            ("e_sync", "sync", "core", "u_sync.q u_core.btn"),
            ("e_dmem", "core", "mem", "u_core.dmem u_mem.s"),
            ("e_led", "mem", "led", "u_mem.led led"),
        ],
        vec![omission("n_clk", "clk rst_n")],
    )
}

fn file<'a>(s: &'a Scaffolded, path: &str) -> &'a str {
    &s.files.iter().find(|f| f.path == path).unwrap_or_else(|| panic!("no {path}")).text
}

/// The implementation graph an elaborator would extract from the plan.
fn plan_graph(plan: &Plan) -> ImplGraph {
    let ports = |m: &PModule| -> Vec<Port> {
        m.order
            .iter()
            .map(|n| match &m.ports[n] {
                PPort::Plain { dir, width } => Port { name: n.clone(), dir: *dir, width: *width, signed: false, source: None },
                PPort::Iface { .. } => Port { name: n.clone(), dir: Direction::Inout, width: 0, signed: false, source: None },
            })
            .collect()
    };
    let empty = |ports: Vec<Port>| Module {
        definition: None,
        source: None,
        ports,
        signals: vec![],
        registers: vec![],
        clocked: vec![],
        assignments: vec![],
        instances: vec![],
    };
    let mut modules: BTreeMap<String, Module> = plan.modules.iter().map(|(n, m)| (n.clone(), empty(ports(m)))).collect();
    let mut top = empty(ports(&plan.top_ports));
    top.instances = plan
        .insts
        .iter()
        .map(|i| Instance {
            name: i.name.clone(),
            module: i.module.clone(),
            connections: i
                .conns
                .iter()
                .map(|(p, n)| Connection {
                    port: p.clone(),
                    expr: Some(Expr::Sig { sig: n.clone(), bits: None }),
                    sources: vec![n.clone()],
                    source: None,
                })
                .collect(),
            source: None,
        })
        .collect();
    top.assignments = plan
        .assigns
        .iter()
        .enumerate()
        .map(|(k, (l, r))| Assignment {
            id: format!("top#{k}"),
            target: l.clone(),
            bits: None,
            indexed: false,
            kind: AssignKind::Comb,
            reset: false,
            sources: vec![r.clone()],
            conditions: vec![],
            rhs: Expr::Sig { sig: r.clone(), bits: None },
            source: None,
            text: String::new(),
            process: None,
            arm: None,
        })
        .collect();
    modules.insert(plan.top.clone(), top);
    ImplGraph { schema: crate::graph::SCHEMA.into(), top: plan.top.clone(), files: BTreeMap::new(), modules }
}

#[test]
fn scaffolds_plain_bundles() {
    let s = scaffold(&soc_page(), &ifaces(true), None).unwrap();
    let paths: Vec<&str> = s.files.iter().map(|f| f.path.as_str()).collect();
    assert_eq!(paths, ["bus.sv", "core.sv", "mem.sv", "sync2.sv", "soc.sv", "tb_soc.sv"]);
    let bus = file(&s, "bus.sv");
    assert!(bus.contains("interface bus (input logic clk, input logic rst_n);"), "{bus}");
    assert!(bus.contains("modport initiator (input clk, rst_n, output valid, input ready, output addr, input rdata);"), "{bus}");
    assert!(bus.contains("modport target (input clk, rst_n, input valid, output ready, input addr, output rdata);"), "{bus}");
    let core = file(&s, "core.sv");
    assert!(core.contains("output logic dmem_valid"), "{core}");
    assert!(core.contains("input  logic [15:0] dmem_rdata"), "{core}");
    assert!(core.contains("input  logic btn"), "{core}");
    assert!(core.contains("input  logic clk"), "{core}");
    let top = file(&s, "soc.sv");
    assert!(top.contains("logic [15:0] u_core_dmem_addr;"), "{top}");
    assert!(top.contains(".s_addr     (u_core_dmem_addr)") || top.contains("(u_core_dmem_addr)"), "{top}");
    assert!(top.contains("output logic led"), "{top}");
    let tb = file(&s, "tb_soc.sv");
    assert!(tb.contains("$dumpfile(\"tb_soc.vcd\");") && tb.contains("$dumpvars(0, tb_soc);"), "{tb}");
    assert!(tb.contains("always #5 clk = ~clk;"), "{tb}");
    assert!(tb.contains("logic rst_n = 1'b0; // asserted"), "{tb}");
    assert!(tb.contains("btn = '0;"), "{tb}");
    assert!(tb.contains("soc dut ("), "{tb}");
    assert!(s.notes.iter().any(|n| n.contains("core.btn") && n.contains("1 bit")), "{:?}", s.notes);
}

#[test]
fn scaffolded_design_checks_clean() {
    let ifs = ifaces(true);
    let p = plan(&soc_page(), &ifs, None).unwrap();
    let r = check(&[soc_page()], &plan_graph(&p), &ifs);
    assert!(r.findings.is_empty(), "{}", r.to_text());
    let ifs = ifaces(false);
    let p = plan(&soc_page(), &ifs, None).unwrap();
    let r = check(&[soc_page()], &plan_graph(&p), &ifs);
    assert!(r.findings.is_empty(), "{}", r.to_text());
}

/// An edge from an input port to an output port is an assignment in the top.
#[test]
fn scaffolds_a_direct_port_wire() {
    let mut p = soc_page();
    p.blocks.push(block("a", Kind::Port, "a", 0.0, 900.0));
    p.blocks.push(block("y", Kind::Port, "y", 900.0, 900.0));
    let mut e = p.edges[0].clone();
    (e.id, e.source, e.target, e.rtl) = ("e_ay".into(), "a".into(), "y".into(), vec!["a".into(), "y".into()]);
    p.edges.push(e);
    let s = scaffold(&p, &ifaces(true), None).unwrap();
    assert!(file(&s, "soc.sv").contains("assign y = a;"), "{}", file(&s, "soc.sv"));
}

#[test]
fn scaffolds_interface_ports() {
    let s = scaffold(&soc_page(), &ifaces(false), None).unwrap();
    assert!(file(&s, "core.sv").contains("bus.initiator dmem"));
    assert!(file(&s, "mem.sv").contains("bus.target s"));
    let top = file(&s, "soc.sv");
    assert!(top.contains("bus u_core_dmem_if (.clk(clk), .rst_n(rst_n));"), "{top}");
}

#[test]
fn existing_modules_get_no_skeleton() {
    // mem exists in the design: it is wired by its real ports and not generated.
    let mut g = soc_graph("");
    g.modules.retain(|k, _| k == "mem");
    let s = scaffold(&soc_page(), &InterfaceSet::default(), Some(&g)).unwrap();
    assert!(!s.files.iter().any(|f| f.path == "mem.sv"));
    let core = file(&s, "core.sv");
    // Mirrored from mem's real s_* ports: dmem_addr is 16 bits, dmem_valid an output.
    assert!(core.contains("output logic [15:0] dmem_addr") || core.contains("output logic dmem_valid"), "{core}");
    assert!(core.contains("input  logic [15:0] dmem_rdata"), "{core}");
    let top = file(&s, "soc.sv");
    // mem has no rst_n port, so none is connected.
    let mem_inst = &top[top.find("mem u_mem").unwrap()..];
    assert!(!mem_inst[..mem_inst.find(");").unwrap()].contains("rst_n"), "{top}");
}

#[test]
fn rejects_register_pages_and_missing_data() {
    let mut p = soc_page();
    p.level = Level::Register;
    let e = scaffold(&p, &ifaces(true), None).unwrap_err();
    assert!(e[0].contains("scaffold takes a system page"), "{e:?}");
    let mut p = soc_page();
    p.blocks[2].module = None;
    let e = scaffold(&p, &ifaces(true), None).unwrap_err();
    assert!(e.iter().any(|e| e.contains("core: a block to scaffold needs module data")), "{e:?}");
    let mut p = soc_page();
    p.edges[1].rtl.clear();
    let e = scaffold(&p, &ifaces(true), None).unwrap_err();
    assert!(e.iter().any(|e| e.contains("e_sync: scaffold needs edge rtl")), "{e:?}");
}

#[test]
fn notes_unomitted_clocks() {
    let mut p = soc_page();
    p.omissions.clear();
    let s = scaffold(&p, &ifaces(true), None).unwrap();
    assert!(s.notes.iter().any(|n| n.contains("does not omit clk rst_n")), "{:?}", s.notes);
}
