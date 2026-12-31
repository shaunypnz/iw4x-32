//! Waypoint CSV reader: read a file and hand the graph to waypoints.rs.
//!
//! The file lives in the server's fs_game folder (`scriptdata/waypoints/<map>_wp.csv`). The graphs
//! are 5-15 MB and the server maps them once per level load, so a Windows read maps the file
//! instead of copying it (the pages come from the OS cache on the next level load too); the
//! mapping is kept alive for the process. Linux (the cargo-test host) just reads the bytes.

use std::fs;
use std::io;

use crate::waypoints::Graph;

// the mapping lives for the process: level loads re-read the same few files, the OS keeps the pages
#[cfg(windows)]
/// Reads the content of a file by mapping it into memory using Windows API calls.
fn read_file(path: &str) -> io::Result<&'static str> {
    use std::os::windows::ffi::OsStrExt;
    use std::sync::Mutex;

    static MAPPINGS: Mutex<Vec<&'static [u8]>> = Mutex::new(Vec::new());

    unsafe extern "system" {
        fn CreateFileW(
            name: *const u16,
            access: u32,
            share: u32,
            security: *mut core::ffi::c_void,
            disposition: u32,
            flags: u32,
            template: *mut core::ffi::c_void,
        ) -> *mut core::ffi::c_void;
        fn CreateFileMappingW(
            file: *mut core::ffi::c_void,
            security: *mut core::ffi::c_void,
            protect: u32,
            size_high: u32,
            size_low: u32,
            name: *const u16,
        ) -> *mut core::ffi::c_void;
        fn MapViewOfFile(
            mapping: *mut core::ffi::c_void,
            access: u32,
            offset_high: u32,
            offset_low: u32,
            bytes: usize,
        ) -> *mut core::ffi::c_void;
    }
    const GENERIC_READ: u32 = 0x8000_0000;
    const FILE_SHARE_READ: u32 = 1;
    const OPEN_EXISTING: u32 = 3;
    const PAGE_READONLY: u32 = 2;
    const FILE_MAP_READ: u32 = 4;

    let len = fs::metadata(path)?.len() as usize;
    if len == 0 {
        return Err(io::Error::new(io::ErrorKind::InvalidData, "empty file"));
    }
    let wpath: Vec<u16> = std::ffi::OsStr::new(path).encode_wide().chain(Some(0)).collect();
    let null = core::ptr::null_mut();
    let file = unsafe {
        CreateFileW(
            wpath.as_ptr(),
            GENERIC_READ,
            FILE_SHARE_READ,
            null,
            OPEN_EXISTING,
            0,
            null,
        )
    };
    if file == usize::MAX as *mut core::ffi::c_void {
        return Err(io::Error::last_os_error());
    }
    let mapping = unsafe {
        CreateFileMappingW(file, null, PAGE_READONLY, (len >> 32) as u32, len as u32, core::ptr::null())
    };
    if mapping.is_null() {
        return Err(io::Error::last_os_error());
    }
    let addr = unsafe { MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, len) };
    if addr.is_null() {
        return Err(io::Error::last_os_error());
    }
    let bytes = unsafe { std::slice::from_raw_parts(addr as *const u8, len) };
    MAPPINGS.lock().unwrap_or_else(|p| p.into_inner()).push(bytes);
    text(bytes)
}

#[cfg(unix)]
/// Reads the contents of a file at the given path and returns it as a static string slice.
fn read_file(path: &str) -> io::Result<&'static str> {
    let bytes: &'static [u8] = Box::leak(fs::read(path)?.into_boxed_slice());
    text(bytes)
}

/// Converts a byte slice to a string slice, returning an error if the bytes are not valid UTF-8.
fn text(bytes: &[u8]) -> io::Result<&str> {
    std::str::from_utf8(bytes)
        .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, format!("not UTF-8: {e}")))
}

/// read and parse one waypoint CSV. A file with nothing usable is an error (bots stay put rather
/// than wander on a broken graph); bad lines and bad links inside an otherwise good file are
/// counted by the parser and only reported.
pub fn load_graph(path: &str) -> io::Result<Graph> {
    Graph::parse(read_file(path)?).map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    /// Creates temporary CSV files to test the graph loading function's robustness against various malformed
    /// inputs.
    fn garbage_reports_and_never_panics() {
        let dir = std::env::temp_dir().join(format!("iw4x32csv-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let cases = [
            ("not_a_csv.txt", "hello,world\nfoo\n"),
            ("header_only.csv", "192\n"),
            ("empty.csv", ""),
            ("all_dead_lines.csv", "2\nx y z,,stand\nq q q,,stand\n"),
        ];
        for (name, body) in cases {
            let p = dir.join(name);
            fs::write(&p, body).unwrap();
            assert!(load_graph(p.to_str().unwrap()).is_err(), "{name}: parser accepted garbage");
        }
        // a link past the end is dropped and counted, the rest of the graph stays usable
        let p = dir.join("bad_link.csv");
        fs::write(&p, "2\n1.5 2.5 3.5,9,stand\n1.5 2.5 3.5,0,stand\n").unwrap();
        let g = load_graph(p.to_str().unwrap()).expect("one bad link must not sink the graph");
        assert_eq!(g.bad_links, 1);
        fs::remove_dir_all(&dir).ok();
    }

    #[test]
    /// Extracts embedded data, writes it to a temporary CSV file, loads it as a graph, and then cleans up the
    /// temporary directory.
    fn a_real_graph_loads_from_disk() {
        let (_, off, len, raw) = *crate::embedded::WP
            .iter()
            .find(|(n, ..)| *n == "mp_rust")
            .expect("mp_rust is embedded");
        let text = crate::embedded::member(off as usize, len as usize, raw as usize).unwrap();
        let dir = std::env::temp_dir().join(format!("iw4x32csvrt-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let p = dir.join("mp_rust_wp.csv");
        fs::write(&p, &text).unwrap();
        let g = load_graph(p.to_str().unwrap()).expect("member must load");
        assert_eq!(g.len(), 192);
        assert_eq!(g.bad_lines, 0);
        fs::remove_dir_all(&dir).ok();
    }
}
