//! The waypoint graphs shipped inside the DLL: build.rs packs embedded/*_wp.csv into one deflate blob
//! (waypoints.zz) plus a sorted index. A server whose fs_game/userraw has no staged scriptdata folder falls
//! back to this, so `bot_native 1` works on a bare server (the live run t1797679518 found 0 waypoints).

use crate::waypoints::Graph;

pub const BLOB: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/waypoints.zz"));
include!(concat!(env!("OUT_DIR"), "/wp_index.rs")); // pub static WP: &[(&str, u32, u32, u32)]

/// one index member inflated to text; None when the offset/length pair or the stream is not usable
pub fn member(off: usize, len: usize, raw_hint: usize) -> Option<String> {
    let bytes = BLOB.get(off..off.checked_add(len)?)?;
    let mut out = Vec::with_capacity(raw_hint);
    std::io::Read::read_to_end(&mut flate2::read::DeflateDecoder::new(bytes), &mut out).ok()?;
    Some(String::from_utf8_lossy(&out).into_owned())
}

/// the graph for a map name (case-insensitive), read from the embedded blob
pub fn graph_for(map: &str) -> Option<Graph> {
    let map = map.trim().to_ascii_lowercase();
    let (name, off, len, raw) = WP.iter().find(|(n, ..)| *n == map)?;
    let _ = name;
    let text = member(*off as usize, *len as usize, *raw as usize)?;
    Graph::parse(&text).ok()
}
