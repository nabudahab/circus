//! The Circus shape library's stock draw.io styles, one per kind. `draft`
//! writes these and `library/circus-shapes.xml` carries the same ones.
//! A style never carries meaning: the viewer draws each block from its kind.

use super::Kind;

pub struct Shape {
    pub kind: Kind,
    pub title: &'static str,
    pub style: &'static str,
    pub w: f64,
    pub h: f64,
}

pub const SHAPES: [Shape; 11] = [
    Shape { kind: Kind::Module, title: "Module", style: "rounded=1;arcSize=6;whiteSpace=wrap;html=1;fillColor=#dae8fc;strokeColor=#6c8ebf;verticalAlign=top;fontStyle=1;", w: 160.0, h: 100.0 },
    Shape { kind: Kind::Port, title: "Port", style: "shape=hexagon;perimeter=hexagonPerimeter2;fixedSize=1;size=10;whiteSpace=wrap;html=1;fillColor=#f5f5f5;strokeColor=#666666;", w: 100.0, h: 40.0 },
    Shape { kind: Kind::Sync, title: "Synchronizer", style: "rounded=0;whiteSpace=wrap;html=1;dashed=1;fillColor=#ffe6cc;strokeColor=#d79b00;", w: 120.0, h: 60.0 },
    Shape { kind: Kind::Omit, title: "Omission", style: "shape=note;size=14;whiteSpace=wrap;html=1;align=left;spacingLeft=6;fillColor=#fff2cc;strokeColor=#d6b656;", w: 160.0, h: 60.0 },
    Shape { kind: Kind::Reg, title: "Register", style: "rounded=0;whiteSpace=wrap;html=1;fillColor=#e1d5e7;strokeColor=#9673a6;", w: 60.0, h: 80.0 },
    Shape { kind: Kind::Bar, title: "Pipeline bar", style: "rounded=0;whiteSpace=wrap;html=1;horizontal=0;fillColor=#e1d5e7;strokeColor=#9673a6;", w: 20.0, h: 300.0 },
    Shape { kind: Kind::Mux, title: "Mux", style: "shape=trapezoid;perimeter=trapezoidPerimeter;fixedSize=1;size=10;direction=south;anchorPointDirection=0;whiteSpace=wrap;html=1;fillColor=#d5e8d4;strokeColor=#82b366;", w: 60.0, h: 80.0 },
    Shape { kind: Kind::Add, title: "Adder", style: "ellipse;whiteSpace=wrap;html=1;aspect=fixed;fillColor=#d5e8d4;strokeColor=#82b366;", w: 40.0, h: 40.0 },
    Shape { kind: Kind::Alu, title: "ALU", style: "shape=trapezoid;perimeter=trapezoidPerimeter;fixedSize=1;size=20;direction=south;anchorPointDirection=0;whiteSpace=wrap;html=1;fillColor=#d5e8d4;strokeColor=#82b366;", w: 60.0, h: 100.0 },
    Shape { kind: Kind::Logic, title: "Logic", style: "rounded=1;whiteSpace=wrap;html=1;fillColor=#d5e8d4;strokeColor=#82b366;", w: 80.0, h: 50.0 },
    Shape { kind: Kind::Mem, title: "Memory", style: "rounded=0;whiteSpace=wrap;html=1;fillColor=#f8cecc;strokeColor=#b85450;", w: 100.0, h: 120.0 },
];

pub fn shape(kind: Kind) -> &'static Shape {
    SHAPES.iter().find(|s| s.kind == kind).expect("every kind has a shape")
}

/// Style of a drawn edge in drafts and in the library's connector.
pub const EDGE_STYLE: &str = "edgeStyle=orthogonalEdgeStyle;rounded=0;html=1;endArrow=block;endFill=1;";

/// The data keys a library shape presets for `kind`: always `kind` and an
/// empty `rtl`, plus `module` on module blocks and `reason` on omissions.
pub fn preset_keys(kind: Kind) -> &'static [&'static str] {
    match kind {
        Kind::Module => &["kind", "rtl", "module"],
        Kind::Omit => &["kind", "rtl", "reason"],
        _ => &["kind", "rtl"],
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn one_shape_per_kind() {
        for k in Kind::ALL {
            assert_eq!(SHAPES.iter().filter(|s| s.kind == k).count(), 1, "{k}");
        }
    }

    /// The tracked library has one entry per kind with that kind's preset
    /// data and the style above.
    #[test]
    fn library_matches_styles() {
        let text = include_str!("../../../../library/circus-shapes.xml");
        let lib = super::super::xml::parse(text).unwrap();
        assert_eq!(lib.name, "mxlibrary");
        let entries: Vec<serde_json::Value> = serde_json::from_str(&lib.text).unwrap();
        assert_eq!(entries.len(), SHAPES.len());
        for (entry, shape) in entries.iter().zip(SHAPES.iter()) {
            assert_eq!(entry["title"], shape.title);
            assert_eq!(entry["w"].as_f64(), Some(shape.w));
            assert_eq!(entry["h"].as_f64(), Some(shape.h));
            let model = super::super::decompress(entry["xml"].as_str().unwrap()).unwrap();
            let model = super::super::xml::parse(&model).unwrap();
            let root = model.child("root").unwrap();
            let obj = root.children.iter().find(|c| c.name == "object").unwrap();
            assert_eq!(obj.attr("kind"), Some(shape.kind.name()));
            let keys: Vec<&str> = obj.attrs.iter().map(|(k, _)| k.as_str()).filter(|k| !matches!(*k, "label" | "id")).collect();
            assert_eq!(keys, preset_keys(shape.kind));
            for k in &keys[1..] {
                assert_eq!(obj.attr(k), Some(""), "{k} is preset empty");
            }
            let cell = obj.child("mxCell").unwrap();
            assert_eq!(cell.attr("style"), Some(shape.style));
        }
    }
}
