//! draw.io page compression: `encodeURIComponent`, then raw deflate, then
//! base64. Decoding reverses the three steps.

use base64::Engine;

pub fn decompress(text: &str) -> Result<String, String> {
    let compact: String = text.chars().filter(|c| !c.is_whitespace()).collect();
    let bytes = base64::engine::general_purpose::STANDARD
        .decode(compact.as_bytes())
        .map_err(|e| format!("compressed page is not base64: {e}"))?;
    let inflated = miniz_oxide::inflate::decompress_to_vec(&bytes)
        .map_err(|e| format!("compressed page does not inflate: {e:?}"))?;
    let encoded = String::from_utf8(inflated).map_err(|_| "compressed page is not UTF-8".to_string())?;
    percent_encoding::percent_decode_str(&encoded)
        .decode_utf8()
        .map(|s| s.into_owned())
        .map_err(|_| "compressed page is not URI-encoded UTF-8".to_string())
}

/// The inverse of [`decompress`]; used by tests to build compressed fixtures.
pub fn compress(xml: &str) -> String {
    // encodeURIComponent leaves A-Z a-z 0-9 - _ . ! ~ * ' ( ) unescaped.
    const SET: &percent_encoding::AsciiSet = &percent_encoding::NON_ALPHANUMERIC
        .remove(b'-')
        .remove(b'_')
        .remove(b'.')
        .remove(b'!')
        .remove(b'~')
        .remove(b'*')
        .remove(b'\'')
        .remove(b'(')
        .remove(b')');
    let encoded = percent_encoding::utf8_percent_encode(xml, SET).to_string();
    let deflated = miniz_oxide::deflate::compress_to_vec(encoded.as_bytes(), 6);
    base64::engine::general_purpose::STANDARD.encode(deflated)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn round_trip() {
        let xml = "<mxGraphModel><root><mxCell id=\"0\"/></root></mxGraphModel> ünïcode";
        assert_eq!(decompress(&compress(xml)).unwrap(), xml);
    }

    #[test]
    fn rejects_garbage() {
        assert!(decompress("not base64 !!").is_err());
    }
}
