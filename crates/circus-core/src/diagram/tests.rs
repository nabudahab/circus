use super::*;

/// A register page in the format draw.io writes: data on `<object>` wrappers,
/// page data on the root cell's wrapper.
const FETCH_MODEL: &str = r#"<mxGraphModel dx="800" dy="600" grid="1"><root>
<object label="" module="core" level="register" id="0"><mxCell/></object>
<mxCell id="1" parent="0"/>
<object label="PC" kind="reg" rtl="pc_q" id="pc"><mxCell style="rounded=0;whiteSpace=wrap;html=1;" vertex="1" parent="1"><mxGeometry x="40" y="80" width="60" height="90" as="geometry"/></mxCell></object>
<object label="+4" kind="add" rtl="pc_plus4" id="inc"><mxCell style="shape=trapezoid;" vertex="1" parent="1"><mxGeometry x="200" y="80" width="40" height="90" as="geometry"/></mxCell></object>
<UserObject label="&lt;b&gt;Instruction&lt;/b&gt;&lt;br&gt;memory" kind="port" rtl="imem_addr imem_rdata" link="https://example.com" id="imem"><mxCell style="shape=hexagon;" vertex="1" parent="1"><mxGeometry x="200" y="300" width="80" height="40" as="geometry"/></mxCell></UserObject>
<object label="" rtl="pc_q imem_addr" id="e1"><mxCell style="edgeStyle=orthogonalEdgeStyle;" edge="1" parent="1" source="pc" target="imem"><mxGeometry relative="1" as="geometry"/></mxCell></object>
<mxCell id="e2" value="next" style="" edge="1" parent="1" source="pc" target="inc"><mxGeometry relative="1" as="geometry"/></mxCell>
<object label="Debug" kind="omit" rtl="u_debug" reason="The debug module has its own diagram." id="n1"><mxCell style="shape=note;" vertex="1" parent="1"><mxGeometry x="400" y="20" width="100" height="40" as="geometry"/></mxCell></object>
<mxCell id="t1" value="Fetch" style="text;" vertex="1" parent="1"><mxGeometry x="0" y="0" width="60" height="20" as="geometry"/></mxCell>
<mxCell id="g1" value="" style="group" vertex="1" parent="1"><mxGeometry x="500" y="200" width="100" height="100" as="geometry"/></mxCell>
<object label="Mux" kind="mux" rtl="next_pc" id="m1"><mxCell style="" vertex="1" parent="g1"><mxGeometry x="10" y="20" width="30" height="60" as="geometry"/></mxCell></object>
</root></mxGraphModel>"#;

fn file_with(model: &str) -> String {
    format!(r#"<mxfile host="app.diagrams.net"><diagram id="x1" name="fetch">{model}</diagram></mxfile>"#)
}

fn model_with(cells: &str, page_data: &str) -> String {
    format!(
        r#"<mxGraphModel><root><object label="" {page_data} id="0"><mxCell/></object><mxCell id="1" parent="0"/>{cells}</root></mxGraphModel>"#
    )
}

fn block_cell(id: &str, kind: &str, rtl: &str, x: f64) -> String {
    format!(
        r#"<object label="{id}" kind="{kind}" rtl="{rtl}" id="{id}"><mxCell vertex="1" parent="1"><mxGeometry x="{x}" y="0" width="40" height="40" as="geometry"/></mxCell></object>"#
    )
}

fn load_one(text: &str) -> Page {
    let mut pages =
        load("d/core.drawio", text).unwrap_or_else(|e| panic!("{}", e.iter().map(|e| e.to_string()).collect::<Vec<_>>().join("\n")));
    assert_eq!(pages.len(), 1);
    pages.remove(0)
}

fn load_err(text: &str) -> Vec<String> {
    load("d/core.drawio", text).expect_err("load should fail").iter().map(|e| e.to_string()).collect()
}

#[test]
fn loads_plain_file() {
    let p = load_one(&file_with(FETCH_MODEL));
    assert_eq!((p.page.as_str(), p.page_id.as_str(), p.module.as_str(), p.level), ("fetch", "x1", "core", Level::Register));
    let ids: Vec<_> = p.blocks.iter().map(|b| b.id.as_str()).collect();
    assert_eq!(ids, ["imem", "inc", "m1", "pc"]);
    let imem = p.block("imem").unwrap();
    assert_eq!(imem.kind, Kind::Port);
    assert_eq!(imem.label, "Instruction\nmemory");
    assert_eq!(imem.rtl, ["imem_addr", "imem_rdata"]);
    let pc = p.block("pc").unwrap();
    assert_eq!((pc.x, pc.y, pc.w, pc.h), (40.0, 80.0, 60.0, 90.0));
    assert_eq!(pc.style.get("rounded").map(String::as_str), Some("0"));
    // A block inside a group is placed absolutely and names its parent.
    let m1 = p.block("m1").unwrap();
    assert_eq!((m1.x, m1.y, m1.parent.as_deref()), (510.0, 220.0, Some("g1")));

    assert_eq!(p.edges.len(), 2);
    let e1 = &p.edges[0];
    assert_eq!((e1.source.as_str(), e1.target.as_str()), ("pc", "imem"));
    assert_eq!(e1.rtl, ["pc_q", "imem_addr"]);
    // Orthogonal route from PC's border to the port's border, right angles only.
    assert!(e1.points.len() >= 2);
    for w in e1.points.windows(2) {
        assert!(w[0][0] == w[1][0] || w[0][1] == w[1][1], "{:?}", e1.points);
    }
    assert!(pc.rect().contains(e1.points[0]) && imem.rect().contains(*e1.points.last().unwrap()));
    let e2 = &p.edges[1];
    assert!(e2.rtl.is_empty());
    assert_eq!(e2.label, "next");
    // The +4 block is drawn as a trapezoid (narrow at the top): the wire runs
    // on past its box to the slanted left side.
    assert_eq!(e2.points, vec![[100.0, 125.0], [204.0, 125.0]]);
    // Its label sits where draw.io draws it: the middle of the route.
    assert_eq!(e2.labels, vec![EdgeLabel { text: "next".into(), x: 152.0, y: 125.0 }]);
    // Each block carries the outline drawn for its style.
    let inc = p.block("inc").unwrap();
    assert_eq!(inc.outline, vec![[208.0, 80.0], [232.0, 80.0], [240.0, 170.0], [200.0, 170.0]]);
    assert_eq!(pc.outline, vec![[40.0, 80.0], [100.0, 80.0], [100.0, 170.0], [40.0, 170.0]]);

    assert_eq!(p.omissions.len(), 1);
    assert_eq!(p.omissions[0].rtl, ["u_debug"]);
    assert_eq!(p.omissions[0].reason, "The debug module has its own diagram.");
    let deco: Vec<_> = p.decorations.iter().map(|d| d.id.as_str()).collect();
    assert_eq!(deco, ["g1", "t1"]);
    assert_eq!(p.width, 600.0);
}

#[test]
fn compressed_page_matches_plain() {
    let plain = load_one(&file_with(FETCH_MODEL));
    let compressed = load_one(&file_with(&compress(FETCH_MODEL)));
    assert_eq!(plain, compressed);
}

#[test]
fn drawio_svg_matches_plain() {
    let plain = load_one(&file_with(FETCH_MODEL));
    let content = xml::escape_attr(&file_with(FETCH_MODEL));
    let svg = format!(r#"<svg xmlns="http://www.w3.org/2000/svg" width="600" height="400" content="{content}"><g/></svg>"#);
    assert_eq!(load_one(&svg), plain);
    // Older exports store the whole file compressed in the attribute.
    let svg = format!(r#"<svg xmlns="http://www.w3.org/2000/svg" content="{}"><g/></svg>"#, compress(&file_with(FETCH_MODEL)));
    assert_eq!(load_one(&svg), plain);
}

#[test]
fn svg_without_content_is_rejected() {
    let e = load_err(r#"<svg xmlns="http://www.w3.org/2000/svg"><g/></svg>"#);
    assert!(e[0].contains("editable SVG"), "{e:?}");
}

#[test]
fn page_without_circus_data_is_skipped() {
    let text = format!(
        r#"<mxfile><diagram id="a" name="notes"><mxGraphModel><root><mxCell id="0"/><mxCell id="1" parent="0"/><mxCell id="t" value="hello" vertex="1" parent="1"><mxGeometry as="geometry"/></mxCell></root></mxGraphModel></diagram><diagram id="b" name="fetch">{FETCH_MODEL}</diagram></mxfile>"#
    );
    let pages = load("d/core.drawio", &text).unwrap();
    assert_eq!(pages.len(), 1);
    assert_eq!(pages[0].page, "fetch");
}

/// A malformed file is an error, never a file with no pages: an empty
/// report would read as an all-clear.
#[test]
fn malformed_files_are_rejected() {
    // A second document root after the mxfile.
    let two_roots = format!("{}<mxfile/>", file_with(FETCH_MODEL));
    assert!(load_err(&two_roots)[0].contains("2 root elements"), "{:?}", load_err(&two_roots));
    // A page with neither a model nor compressed content.
    let empty = r#"<mxfile><diagram id="a" name="fetch"></diagram></mxfile>"#;
    assert!(load_err(empty)[0].contains("neither an <mxGraphModel> nor compressed content"));
    // A model without its root element.
    let no_root = file_with("<mxGraphModel></mxGraphModel>");
    assert!(load_err(&no_root)[0].contains("without <root>"));
    // Compressed content that is not a model.
    let wrong = format!(r#"<mxfile><diagram id="a" name="fetch">{}</diagram></mxfile>"#, compress("<other/>"));
    assert!(load_err(&wrong)[0].contains("expected <mxGraphModel>"));
    // Two cells without a parent: which one holds the page data is unknown.
    let two = file_with(&model_with(r#"<mxCell id="9"/>"#, r#"module="core" level="register""#));
    assert!(load_err(&two)[0].contains("2 root cells"), "{:?}", load_err(&two));
    // The well-formed file still loads.
    load_one(&file_with(FETCH_MODEL));
}

#[test]
fn loose_connector_end_is_rejected() {
    let cells = format!(
        r#"{}<mxCell id="e9" value="PC to mux" edge="1" parent="1" source="a"><mxGeometry relative="1" as="geometry"><mxPoint x="300" y="300" as="targetPoint"/></mxGeometry></mxCell>"#,
        block_cell("a", "reg", "pc_q", 0.0)
    );
    let e = load_err(&file_with(&model_with(&cells, r#"module="core" level="register""#)));
    assert_eq!(e.len(), 1, "{e:?}");
    assert!(e[0].contains("page \"fetch\": cell \"e9\" (\"PC to mux\")"), "{e:?}");
    assert!(e[0].contains("target end is not glued"), "{e:?}");
}

#[test]
fn unglued_end_lying_on_a_block_is_rejected() {
    let cells = format!(
        r#"{}<mxCell id="e9" edge="1" parent="1"><mxGeometry relative="1" as="geometry"><mxPoint x="10" y="10" as="sourcePoint"/><mxPoint x="300" y="300" as="targetPoint"/></mxGeometry></mxCell>"#,
        block_cell("a", "reg", "pc_q", 0.0)
    );
    let e = load_err(&file_with(&model_with(&cells, r#"module="core" level="register""#)));
    assert!(e[0].contains("both ends are not glued"), "{e:?}");
}

#[test]
fn free_arrow_is_a_decoration() {
    let cells = format!(
        r#"{}<mxCell id="e9" edge="1" parent="1"><mxGeometry relative="1" as="geometry"><mxPoint x="100" y="100" as="sourcePoint"/><mxPoint x="300" y="300" as="targetPoint"/></mxGeometry></mxCell>"#,
        block_cell("a", "reg", "pc_q", 0.0)
    );
    let p = load_one(&file_with(&model_with(&cells, r#"module="core" level="register""#)));
    assert_eq!(p.decorations[0].points, vec![[100.0, 100.0], [300.0, 300.0]]);
    assert!(p.edges.is_empty());
}

#[test]
fn illegal_kind_lists_legal_kinds() {
    let cells = block_cell("a", "reg", "pc_q", 0.0);
    let e = load_err(&file_with(&model_with(&cells, r#"module="soc" level="system""#)));
    assert!(e[0].contains("kind reg is not legal on a system page; legal kinds: module, port, sync, omit"), "{e:?}");
    let cells = block_cell("a", "register", "pc_q", 0.0);
    let e = load_err(&file_with(&model_with(&cells, r#"module="core" level="register""#)));
    assert!(e[0].contains("unknown kind \"register\"; legal kinds: reg, bar, mux"), "{e:?}");
}

#[test]
fn unknown_data_key_is_rejected() {
    let cells =
        r#"<object label="PC" kind="reg" rlt="pc_q" id="a"><mxCell vertex="1" parent="1"><mxGeometry as="geometry"/></mxCell></object>"#;
    let e = load_err(&file_with(&model_with(cells, r#"module="core" level="register""#)));
    assert!(e[0].contains("cell \"a\" (\"PC\"): unknown data key \"rlt\""), "{e:?}");
}

#[test]
fn unknown_page_data_is_rejected() {
    let e = load_err(&file_with(&model_with("", r#"module="core" level="register" clock="clk""#)));
    assert!(e[0].contains("unknown page data \"clock\""), "{e:?}");
}

#[test]
fn missing_or_bad_level_is_rejected() {
    let e = load_err(&file_with(&model_with(&block_cell("a", "reg", "x", 0.0), r#"module="core""#)));
    assert!(e[0].contains("page has no level data"), "{e:?}");
    let e = load_err(&file_with(&model_with("", r#"module="core" level="rtl""#)));
    assert!(e[0].contains("legal levels: system, register"), "{e:?}");
}

#[test]
fn omission_needs_rtl_and_reason() {
    let cells =
        r#"<object label="n" kind="omit" rtl="u_debug" id="n"><mxCell vertex="1" parent="1"><mxGeometry as="geometry"/></mxCell></object>"#;
    let e = load_err(&file_with(&model_with(cells, r#"module="core" level="register""#)));
    assert!(e[0].contains("needs reason"), "{e:?}");
}

#[test]
fn misplaced_keys_are_rejected() {
    let cells = r#"<object label="n" kind="reg" rtl="a" module="core" reason="x" id="n"><mxCell vertex="1" parent="1"><mxGeometry as="geometry"/></mxCell></object>
<object label="t" rtl="a" id="t"><mxCell vertex="1" parent="1"><mxGeometry as="geometry"/></mxCell></object>"#;
    let e = load_err(&file_with(&model_with(cells, r#"module="core" level="register""#)));
    assert_eq!(e.len(), 3, "{e:?}");
    assert!(e.iter().any(|e| e.contains("module data applies only")));
    assert!(e.iter().any(|e| e.contains("reason data applies only")));
    assert!(e.iter().any(|e| e.contains("cell \"t\" (\"t\"): has rtl data but no kind")));
}

#[test]
fn connector_with_kind_is_rejected() {
    let cells = format!(
        r#"{}{}<object label="" kind="reg" id="e"><mxCell edge="1" parent="1" source="a" target="b"><mxGeometry relative="1" as="geometry"/></mxCell></object>"#,
        block_cell("a", "reg", "x", 0.0),
        block_cell("b", "reg", "y", 100.0)
    );
    let e = load_err(&file_with(&model_with(&cells, r#"module="core" level="register""#)));
    assert!(e[0].contains("connector takes only rtl data, not kind"), "{e:?}");
}

#[test]
fn duplicate_page_names_are_rejected() {
    let text =
        format!(r#"<mxfile><diagram id="a" name="p">{FETCH_MODEL}</diagram><diagram id="b" name="p">{FETCH_MODEL}</diagram></mxfile>"#);
    let e = load_err(&text);
    assert!(e[0].contains("two pages share this name"), "{e:?}");
}

#[test]
fn edge_label_child_is_joined() {
    let cells = format!(
        r#"{}{}<mxCell id="e" edge="1" parent="1" source="a" target="b"><mxGeometry relative="1" as="geometry"/></mxCell><mxCell id="l" value="data" style="edgeLabel" vertex="1" connectable="0" parent="e"><mxGeometry x="-0.2" relative="1" as="geometry"/></mxCell>"#,
        block_cell("a", "reg", "x", 0.0),
        block_cell("b", "reg", "y", 100.0)
    );
    let p = load_one(&file_with(&model_with(&cells, r#"module="core" level="register""#)));
    assert_eq!(p.edges[0].label, "data");
    assert!(p.decorations.is_empty());
}

#[test]
fn helpers() {
    assert_eq!(split_names(" a, b\tc "), ["a", "b", "c"]);
    assert_eq!(plain_label("<div>A&nbsp;<b>B</b></div><div>C</div>", true), "A B\nC");
    assert_eq!(plain_label("xbar\nu_xbar\n  dmem_addr[7]   selects ", true), "xbar\nu_xbar\ndmem_addr[7] selects");
    assert_eq!(plain_label("a<br>b<br/><br>c", true), "a\nb\nc");
    assert_eq!(plain_label("\nop  rd\n   rs1 \n\nimm\n", false), "op  rd\n   rs1\n\nimm");
    assert!(looks_html("<b>A</b>") && looks_html("a<br/>b") && !looks_html("a<b") && !looks_html("x <= y"));
    assert_eq!(one_line("a\nb  c"), "a b c");
    let s = parse_style("ellipse;fillColor=#fff;");
    assert_eq!(s.get("ellipse").map(String::as_str), Some(""));
    assert_eq!(s.get("fillColor").map(String::as_str), Some("#fff"));
}

/// Edge labels keep the position the author gave them: along the edge, across
/// it and offset, for the edge's own label and for a separate label cell.
#[test]
fn edge_labels_keep_authored_geometry() {
    let cells = format!(
        "{}{}{}{}",
        block_cell("a", "reg", "a_q", 0.0),
        block_cell("b", "reg", "b_q", 300.0),
        r#"<mxCell id="e" value="own" style="" edge="1" parent="1" source="a" target="b"><mxGeometry x="-0.5" y="10" relative="1" as="geometry"><mxPoint x="0" y="4" as="offset"/></mxGeometry></mxCell>"#,
        r#"<mxCell id="l" value="child" style="edgeLabel;" vertex="1" connectable="0" parent="e"><mxGeometry x="0.5" relative="1" as="geometry"><mxPoint as="offset"/></mxGeometry></mxCell>"#,
    );
    let p = load_one(&file_with(&model_with(&cells, r#"module="m" level="register""#)));
    let e = &p.edges[0];
    assert_eq!(e.label, "own child");
    let [a, b] = [e.points[0], e.points[1]];
    assert_eq!(a[1], b[1], "a straight horizontal edge: {:?}", e.points);
    let len = b[0] - a[0];
    assert_eq!(
        e.labels,
        vec![
            EdgeLabel { text: "own".into(), x: a[0] + (len / 4.0).round(), y: a[1] - 10.0 + 4.0 },
            EdgeLabel { text: "child".into(), x: a[0] + (len * 3.0 / 4.0).round(), y: a[1] },
        ]
    );
}
