//! IW4x-32 massive mode phase 1: a native bot brain (`bot_native 1`). Built as a staticlib and linked into
//! iw4x.dll by tools-re/build_iw4x_fork.sh (task 1019). Every exported function catches panics: nothing
//! unwinds into the engine, a panic answers "not handled" and the DLL falls back to stock behaviour.

pub mod brain;
pub mod csv;
pub mod embedded;
pub mod ffi;
pub mod scheduler;
pub mod waypoints;

use std::ffi::{c_char, CStr};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::Mutex;

use brain::{Brain, TraceFn};
use ffi::{BotCmd, BotView};
use waypoints::Graph;

static BRAIN: Mutex<Option<Brain>> = Mutex::new(None);

/// Executes a closure that modifies a shared brain resource, returning an Option containing the result or None on
/// panic.
fn with<R>(f: impl FnOnce(&mut Brain) -> R) -> Option<R> {
    catch_unwind(AssertUnwindSafe(|| {
        let mut g = BRAIN.lock().unwrap_or_else(|p| p.into_inner());
        let b = g.get_or_insert_with(Brain::new);
        f(b)
    })).ok()
}

/// the engine's sight trace: returns non-zero when nothing solid lies between start and end
#[no_mangle]
pub extern "C" fn iw4x32_bots_set_trace(f: Option<TraceFn>) {
    with(|b| b.trace = f);
}

/// load the map's waypoint graph from a CSV file. Returns the waypoint count, 0 when the file is missing or
/// unusable (bots then stand still rather than wander), -1 on a panic.
#[no_mangle]
/// Loads a graph from a file path and initializes the bot system with it.
pub extern "C" fn iw4x32_bots_load_map(path: *const c_char) -> i32 {
    let r = catch_unwind(AssertUnwindSafe(|| {
        if path.is_null() { return 0; }
        let p = unsafe { CStr::from_ptr(path) }.to_string_lossy().into_owned();
        let g = csv::load_graph(&p).ok();
        let n = g.as_ref().map(|g| g.len() as i32).unwrap_or(0);
        with(|b| { b.graph = g; b.reset_bots(); b.sched.reset_measurement(); });
        n
    }));
    r.unwrap_or(-1)
}

/// forget the graph and every bot (map end)
#[no_mangle]
pub extern "C" fn iw4x32_bots_reset() {
    with(|b| { b.graph = None; b.reset_bots(); b.sched.reset_measurement(); });
}

/// load the map's waypoint graph from the blob packed into the DLL by build.rs (embedded/<map>_wp.csv).
/// Same answer as iw4x32_bots_load_map: waypoint count, 0 when the map is not embedded or unusable, -1 on panic.
#[no_mangle]
/// Loads a map from a C-string pointer, builds a graph, and resets bots, returning the graph size or an error code.
pub extern "C" fn iw4x32_bots_load_map_embedded(map: *const c_char) -> i32 {
    let r = catch_unwind(AssertUnwindSafe(|| {
        if map.is_null() { return 0; }
        let m = unsafe { CStr::from_ptr(map) }.to_string_lossy().into_owned();
        let g = embedded::graph_for(&m);
        let n = g.as_ref().map(|g| g.len() as i32).unwrap_or(0);
        with(|b| { b.graph = g; b.reset_bots(); b.sched.reset_measurement(); });
        n
    }));
    r.unwrap_or(-1)
}

/// once per server frame, before the bots think
#[no_mangle]
pub extern "C" fn iw4x32_bots_frame(frame: u32, bot_count: u32) {
    with(|b| b.set_frame(frame, bot_count));
}

/// one bot's think. 1 = `out` holds this frame's command, 0 = not handled (the DLL keeps stock behaviour)
#[no_mangle]
/// Processes bot thinking logic, returning 1 on success and 0 otherwise.
pub extern "C" fn iw4x32_bots_think(view: *const BotView, out: *mut BotCmd) -> i32 {
    if view.is_null() || out.is_null() { return 0; }
    let v = unsafe { *view };
    match with(|b| b.think(&v)) {
        Some(cmd) => { unsafe { *out = cmd; } 1 }
        None => 0,
    }
}

/// counters for the console (`bot_native_stats`): thinks, heavy thinks, routes, failed routes, traces,
/// the scheduler's current K, and the measured µs per heavy think (0 until the first measurement)
#[no_mangle]
/// Populates an output array with the bot statistics and scheduler numbers if the output pointer is valid and
/// $n$ is at least seven.
pub extern "C" fn iw4x32_bots_stats(out: *mut u64, n: i32) -> i32 {
    if out.is_null() || n < 7 { return 0; }
    match with(|b| (b.stats, b.sched.measured_us_per_think(), b.sched.k().max(1) as u64)) {
        Some((s, us, k)) => {
            let v = [s.thinks, s.heavy, s.routes, s.route_fail, s.traces, k, us];
            for (i, x) in v.iter().enumerate() { unsafe { *out.add(i) = *x; } }
            7
        }
        None => 0,
    }
}

#[cfg(test)]
mod tests;
