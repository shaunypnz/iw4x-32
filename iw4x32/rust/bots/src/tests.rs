use crate::brain::{angle_off, look_at, Brain};
use crate::ffi::*;
use crate::waypoints::{dist, Graph};

const MAPS: [&str; 3] = ["mp_rust", "mp_terminal", "mp_afghan"];

fn csv(map: &str) -> String {
    std::fs::read_to_string(format!("{}/tests/data/{map}_wp.csv", env!("CARGO_MANIFEST_DIR"))).unwrap()
}

#[test]
/// Asserts that the size of specific structs matches predefined constant sizes.
fn abi_sizes_match_the_header() {
    assert_eq!(std::mem::size_of::<BotEnemy>(), BOT_ENEMY_SIZE);
    assert_eq!(std::mem::size_of::<BotView>(), BOT_VIEW_SIZE);
    assert_eq!(std::mem::size_of::<BotCmd>(), BOT_CMD_SIZE);
}

#[test]
/// Tests that the graph parsing correctly loads the expected number of waypoints and has no bad lines or links for
/// each map.
fn real_csvs_load_whole() {
    for m in MAPS {
        let text = csv(m);
        let want: usize = text.lines().next().unwrap().trim().parse().unwrap();
        let g = Graph::parse(&text).unwrap();
        assert_eq!(g.len(), want, "{m}");
        assert_eq!(g.bad_lines, 0, "{m}");
        assert_eq!(g.bad_links, 0, "{m}");
        println!("{m}: {} waypoints, {} one-way links", g.len(), g.one_way_links);
    }
}

#[test]
/// Tests that parsing various malformed CSV strings with Graph::parse never causes a panic.
fn garbled_csvs_never_panic() {
    let cases = ["", "abc", "0", "99999", "3\n1 2 3,1,stand\n", "2\nnan 1 2,1,stand\n4 5 6,0,stand\n",
                 "2\n1 2 3,7 1 x,stand\n4 5 6,0,crouch,,,\n", "1\n1 2 3,,stand", "2\n\u{0}\u{1},,,\n,,,\n"];
    for c in cases {
        let _ = Graph::parse(c); // Ok or Err, never a panic
    }
    let g = Graph::parse("2\n1 2 3,7 1 x,stand\n4 5 6,0,crouch,,,\n").unwrap();
    assert_eq!(g.bad_links, 2);
    assert!(Graph::parse("2\nnan 1 2,1,stand\n4 5 6,0,stand\n").is_err(), "a lone survivor has no usable link");
}

#[test]
/// Tests that a route exists between two nodes on a map by checking the path's start and end points and verifying
/// all intermediate links.
fn routes_cross_the_map_along_links() {
    for m in MAPS {
        let g = Graph::parse(&csv(m)).unwrap();
        let (mut a, mut b, mut far) = (0, 0, 0.0);
        for i in (0..g.len()).step_by(7) {
            for j in (0..g.len()).step_by(11) {
                let d = dist(g.wps[i].origin, g.wps[j].origin);
                if d > far && !g.wps[i].links.is_empty() && !g.wps[j].links.is_empty() { far = d; a = i; b = j; }
            }
        }
        let p = g.route(a, b, 1 << 20).unwrap_or_else(|| panic!("{m}: no route {a}->{b}"));
        assert_eq!((p[0], *p.last().unwrap()), (a, b));
        for w in p.windows(2) { assert!(g.wps[w[0]].links.contains(&(w[1] as u32)), "{m}: {w:?} not linked"); }
    }
}

/// Updates the bot's view angles, position, and server time based on a command and elapsed time.
fn step(v: &mut BotView, c: &BotCmd, ms: i32) {
    // a crude player: turn to the commanded yaw, walk 190 u/s forward, ~150 u/s sideways
    v.view_angles = c.angles;
    let y = c.angles[1].to_radians();
    let f = c.forward as f32 / 127.0 * 190.0 * ms as f32 / 1000.0;
    let r = c.right as f32 / 127.0 * 150.0 * ms as f32 / 1000.0;
    v.origin[0] += y.cos() * f + y.sin() * r;
    v.origin[1] += y.sin() * f - y.cos() * r;
    v.eye = [v.origin[0], v.origin[1], v.origin[2] + 60.0];
    v.server_time += ms;
}

#[test]
/// Tests a bot's ability to walk a significant distance across a graph.
fn a_bot_walks_far_along_the_graph() {
    let g = Graph::parse(&csv("mp_terminal")).unwrap();
    let start = g.wps.iter().position(|w| w.links.len() > 1).unwrap();
    let mut br = Brain::new();
    br.graph = Some(g.clone());
    let mut v = BotView { client: 3, ..Default::default() };
    v.origin = g.wps[start].origin;
    v.server_time = 1000;
    let mut travelled = 0.0;
    for f in 0..(20 * 60) { // 60 s at 20 frames per second
        br.set_frame(f, 1);
        let before = v.origin;
        let c = br.think(&v);
        // the crude player keeps z on the waypoint it heads for
        step(&mut v, &c, 50);
        if let Some(n) = g.nearest(v.origin) { v.origin[2] = g.wps[n].origin[2]; }
        travelled += dist([before[0], before[1], 0.0], [v.origin[0], v.origin[1], 0.0]);
    }
    assert!(travelled > 4000.0, "walked only {travelled}");
    assert!(dist(v.origin, g.wps[start].origin) > 300.0, "ended where it started");
}

extern "C" fn clear(_: *const f32, _: *const f32, _: i32) -> i32 { 1 }
extern "C" fn wall(_: *const f32, _: *const f32, _: i32) -> i32 { 0 }

/// Initializes and returns a Brain and BotView with predefined starting values for testing purposes.
fn duel(trace: crate::brain::TraceFn) -> (Brain, BotView) {
    let mut br = Brain::new();
    br.trace = Some(trace);
    let mut v = BotView { client: 5, ..Default::default() };
    v.server_time = 10_000;
    v.eye = [0.0, 0.0, 60.0];
    v.enemy_count = 1;
    v.enemies[0] = BotEnemy { head: [800.0, 100.0, 60.0], client: 9, _reserved: 0 };
    v.view_angles = look_at(v.eye, v.enemies[0].head);
    (br, v)
}

#[test]
/// Tests that the bot does not fire immediately and that the aim error decreases or remains small after firing.
fn aim_error_shrinks_and_fire_waits_for_reaction() {
    let (mut br, mut v) = duel(clear);
    let head = v.enemies[0].head;
    let first = br.think(&v);
    assert_eq!(first.buttons & BUTTON_ATTACK, 0, "fired on the first frame it saw the enemy");
    let err0 = angle_off(first.angles, v.eye, head);
    let mut fired_at = None;
    for f in 1..60 {
        br.set_frame(f, 1);
        v.server_time += 50;
        v.view_angles = br.think(&v).angles;
        let c = br.think(&v);
        if fired_at.is_none() && c.buttons & BUTTON_ATTACK != 0 { fired_at = Some(v.server_time - 10_000); }
    }
    let err1 = angle_off(br.think(&v).angles, v.eye, head);
    assert!(err1 < err0 * 0.5 || err0 < 0.05, "aim error {err0} -> {err1}");
    let t = fired_at.expect("never fired at a visible enemy");
    assert!((150..=500).contains(&t), "first shot after {t} ms");
}

#[test]
/// Tests that a bot does not shoot through walls and attempts to reload when its weapon is empty.
fn no_shot_through_walls_and_reload_when_empty() {
    let (mut br, mut v) = duel(wall);
    for f in 0..40 { br.set_frame(f, 1); v.server_time += 50; assert_eq!(br.think(&v).buttons & BUTTON_ATTACK, 0); }
    let (mut br, mut v) = duel(clear);
    v.clip = 0;
    assert_ne!(br.think(&v).buttons & BUTTON_RELOAD, 0);
    v.stock = 0;
    for f in 0..40 { br.set_frame(f, 1); v.server_time += 50; assert_eq!(br.think(&v).buttons & BUTTON_ATTACK, 0); }
}

#[test]
/// Tests that the number of heavy frames assigned to each bot is spread evenly across all bots.
fn heavy_thinks_are_spread_evenly() {
    for bots in 1..=128u32 {
        let mut br = Brain::new();
        br.set_frame(0, bots);
        let k = br.sched.k().max(1);
        assert!(bots.div_ceil(k) <= MAX_HEAVY_PER_FRAME, "{bots} bots: {} heavy per frame",
                bots.div_ceil(k));
        for c in 0..bots as i32 {
            let n = (0..k).filter(|&f| { br.set_frame(f, bots); br.is_heavy_frame(c) }).count();
            assert_eq!(n, 1, "{bots} bots, client {c}: {n} heavy frames in {k}");
        }
    }
}

#[test]
/// Tests that the think method returns a default command when the bot is dead or receives invalid input.
fn dead_bots_and_bad_input_do_nothing() {
    let mut br = Brain::new();
    let mut v = BotView { health: 0, client: 1, ..Default::default() };
    assert_eq!(br.think(&v), BotCmd::default());
    v.client = -4;
    v.health = 100;
    assert_eq!(br.think(&v), BotCmd::default());
    v.client = 2;
    v.enemy_count = 999; // clamped, not read past the array
    let _ = br.think(&v);
}

#[test]
/// Tests the bot's thinking and map loading functions with various inputs to ensure correct behavior.
fn ffi_edges() {
    assert_eq!(crate::iw4x32_bots_think(std::ptr::null(), std::ptr::null_mut()), 0);
    let missing = std::ffi::CString::new("/nonexistent/x_wp.csv").unwrap();
    assert_eq!(crate::iw4x32_bots_load_map(missing.as_ptr()), 0);
    assert_eq!(crate::iw4x32_bots_load_map(std::ptr::null()), 0);
    let real = std::ffi::CString::new(format!("{}/tests/data/mp_rust_wp.csv", env!("CARGO_MANIFEST_DIR"))).unwrap();
    assert!(crate::iw4x32_bots_load_map(real.as_ptr()) > 100);
    let v = BotView::default();
    let mut out = BotCmd::default();
    assert_eq!(crate::iw4x32_bots_think(&v, &mut out), 1);
}

// ------------------------------------------------------------------ the embedded waypoint blob

#[test]
/// Asserts that every embedded member inflates and parses correctly, ensuring failures happen early.
fn every_embedded_member_inflates_and_parses() {
    // one bad member (a truncated stream, a header that lies) must fail HERE, not on the server at map load.
    // the two favela CSVs arrive broken from upstream (count 381, 321 lines) - reported, not shipped silently wrong
    const KNOWN_BROKEN: [&str; 2] = ["favela", "so_killspree_favela"];
    let mut seen = std::collections::HashSet::new();
    for (map, off, len, raw) in crate::embedded::WP {
        assert!(seen.insert(*map), "{map}: embedded twice");
        let text = crate::embedded::member(*off as usize, *len as usize, *raw as usize)
            .unwrap_or_else(|| panic!("{map}: member does not inflate"));
        let first: usize = text.lines().next().unwrap().trim().parse().unwrap_or(0);
        assert!(first > 0, "{map}: line 1 is not a positive count: {:?}", text.lines().next());
        let g = Graph::parse(&text).unwrap_or_else(|e| panic!("{map}: {e}"));
        if KNOWN_BROKEN.contains(map) {
            assert!(g.bad_lines > 0, "{map}: upstream fixed the CSV - drop it from KNOWN_BROKEN");
            continue;
        }
        assert_eq!(g.len(), first, "{map}: parsed waypoints != the CSV's own count");
        assert_eq!(g.bad_lines, 0, "{map}: {} unreadable lines", g.bad_lines);
        // a few shipped CSVs (mp_ad_bo2frost..) carry links past their own count: not OUR corruption - the
        // graph must report exactly the ones the text holds, no more (dropped) and no fewer (kept garbage)
        let want_bad = g
            .wps
            .iter()
            .zip(text.lines().skip(1))
            .filter(|(_, line)| !line.trim().is_empty())
            .map(|(_, line)| {
                line.split(',').nth(1).unwrap_or("")
                    .split_whitespace()
                    .filter(|t| t.parse::<u32>().map(|i| i as usize >= first).unwrap_or(true))
                    .count()
            })
            .sum::<usize>();
        assert_eq!(g.bad_links, want_bad, "{map}: links out of range not reported as counted");
    }
    assert!(seen.len() >= 100, "the blob lost most of its maps");
}

#[test]
/// Verifies that the embedded graph matches the graph parsed from the CSV data, ensuring correct structure and
/// lookup behavior.
fn embedded_lookup_matches_the_shipped_csv() {
    let g = crate::embedded::graph_for("mp_rust").expect("mp_rust is embedded");
    let file = Graph::parse(&csv("mp_rust")).unwrap();
    assert_eq!(g.len(), file.len());
    assert_eq!(g.len(), 192, "mp_rust has 192 waypoints in Bot Warfare's own CSV");
    for (a, b) in g.wps.iter().zip(file.wps.iter()) {
        assert_eq!(a.origin, b.origin);
        assert_eq!(a.links, b.links);
    }
    assert!(crate::embedded::graph_for("  MP_RUST ").is_some(), "lookup is case/whitespace insensitive");
    assert!(crate::embedded::graph_for("no_such_map").is_none());
    // a bad index pair reads as nothing, not a panic: past the end and a zero-length member
    assert!(crate::embedded::member(crate::embedded::BLOB.len() + 8, 16, 64).is_none());
    assert!(crate::embedded::member(0, usize::MAX, 0).is_none());
}

#[test]
/// Tests the embedded map loading function with valid, null, and non-existent map names.
fn ffi_embedded_load_drives_a_bot() {
    let mp = std::ffi::CString::new("mp_rust").unwrap();
    assert!(crate::iw4x32_bots_load_map_embedded(mp.as_ptr()) > 100);
    assert_eq!(crate::iw4x32_bots_load_map_embedded(std::ptr::null()), 0);
    let none = std::ffi::CString::new("no_such_map").unwrap();
    assert_eq!(crate::iw4x32_bots_load_map_embedded(none.as_ptr()), 0);
    crate::iw4x32_bots_reset();
}

#[test]
/// A bot that was dead (the game does not ask for it then) starts its new life from where it stands, not along the
/// old route, and a clock that went back (a new map) does not leave it with what it saw in the future.
fn a_new_life_forgets_the_old_one() {
    let mut b = Brain::new();
    b.graph = Some(Graph::parse(&csv("mp_rust")).unwrap());
    let wps: Vec<[f32; 3]> = b.graph.as_ref().unwrap().wps.iter().map(|w| w.origin).collect();
    let far = |p: [f32; 3]| wps.iter().copied().max_by(|a, c| dist(*a, p).total_cmp(&dist(*c, p))).unwrap();
    for back in [false, true] {
        let mut v = BotView { client: 3, server_time: 100_000, origin: wps[0], eye: wps[0], ..Default::default() };
        for _ in 0..40 { let c = b.think(&v); step(&mut v, &c, 50); }
        v.origin = far(v.origin);
        v.eye = v.origin;
        v.server_time = if back { 1_000 } else { v.server_time + 3_000 };
        let near = b.graph.as_ref().unwrap().nearest(v.origin).unwrap();
        let c = b.think(&v);
        assert!(c.forward == 127, "the new life has a route of its own at once");
        let routes = b.stats.routes;
        let at = wps[near];
        assert!(dist(at, v.origin) < 200.0);
        for _ in 0..20 { let c = b.think(&v); step(&mut v, &c, 50); }
        assert!(b.stats.routes <= routes + 1, "it does not wander between routes");
        assert!(c.buttons & BUTTON_UP == 0, "and it is not stuck");
    }
}


// ------------------------------------------------------------------ the frame-budget scheduler

use crate::scheduler::{
    Scheduler, DEFAULT_BUDGET_US, DEFAULT_US_PER_THINK, MAX_HEAVY_PER_FRAME, MAX_SLICE, MIN_US_PER_THINK,
};
use std::sync::atomic::{AtomicU32, Ordering};
use std::time::{Duration, Instant};

/// heavy thinks per client, indexed by client number; the trace callback runs inside every heavy think of a
/// bot with a visible enemy, so counting there counts heavy thinks by the bot that performed them.
/// thread local: cargo runs the tests on parallel threads and shared counters would mix
thread_local! {
    static HEAVY_BY_CLIENT: [AtomicU32; 256] = const { [const { AtomicU32::new(0) }; 256] };
}

fn bump(pass_client: i32) {
    HEAVY_BY_CLIENT.with(|t| {
        if (0..t.len()).contains(&(pass_client as usize)) {
            t[pass_client as usize].fetch_add(1, Ordering::Relaxed);
        }
    });
}

fn heavy_count(c: usize) -> u32 {
    HEAVY_BY_CLIENT.with(|t| if c < t.len() { t[c].load(Ordering::Relaxed) } else { 0 })
}

fn clear_counters() {
    HEAVY_BY_CLIENT.with(|t| for x in t.iter() { x.store(0, Ordering::Relaxed); });
}

fn heavy_total(n: usize) -> u32 {
    HEAVY_BY_CLIENT.with(|t| t.iter().take(n).map(|x| x.load(Ordering::Relaxed)).sum())
}

extern "C" fn counted_trace(_: *const f32, _: *const f32, pass_client: i32) -> i32 {
    bump(pass_client);
    1
}

/// a heavy think that really costs this many microseconds (the trace callback sits inside the measured slice)
const SLOW_US: u64 = 1200;
extern "C" fn slow_trace(_: *const f32, _: *const f32, pass_client: i32) -> i32 {
    let t = Instant::now();
    while t.elapsed() < Duration::from_micros(SLOW_US) {}
    bump(pass_client);
    1
}

/// one arena: `bots` clients 0..bots-1, each with its own visible enemy dead ahead, so a heavy think always
/// traces once. Every enemy sits inside one bot's own 70-degree field of view and no enemy number collides
/// with a client number, so a think never traces for a neighbour and cannot spend its three trace slots
/// re-confirming the same bot twice.
fn arena(bots: u32) -> Vec<BotView> {
    (0..bots as i32)
        .map(|c| {
            let mut v = BotView { client: c, server_time: 1000, ..Default::default() };
            v.eye = [0.0, (c as f32) * 4000.0, 60.0];
            v.enemy_count = 1;
            v.enemies[0] = BotEnemy { head: [800.0, (c as f32) * 4000.0 + 100.0, 60.0], client: 1000 + c,
                                      _reserved: 0 };
            v.view_angles = look_at(v.eye, v.enemies[0].head);
            v
        })
        .collect()
}

#[test]
/// every bot heavy-thinks exactly once per round of K frames and never twice in one frame, 1..128 bots,
/// driven through the real think path (K from the scheduler, heavy work counted at the trace callback)
fn every_bot_gets_one_heavy_think_per_round() {
    for bots in 1..=128u32 {
        clear_counters();
        let mut br = Brain::new();
        br.trace = Some(counted_trace);
        let mut views = arena(bots);
        br.set_frame(0, bots);
        let k = br.sched.k();
        assert!(k >= 1 && k <= MAX_SLICE, "{bots} bots: K={k} out of range");
        // the round-robin invariant, read off is_heavy: one heavy frame per client per K-frame round
        for c in 0..bots as i32 {
            let n = (0..k).filter(|&f| { br.set_frame(f, bots); br.is_heavy_frame(c) }).count();
            assert_eq!(n, 1, "{bots} bots, K={k}: client {c} has {n} heavy frames in {k}");
        }
        for f in 0..(8 * k) {
            br.set_frame(f, bots);
            assert_eq!(br.sched.k(), k, "{bots} bots: K moved between frames while the thinks stayed cheap");
            for v in views.iter_mut() {
                v.server_time = 1000 + (f as i32) * 50; // same clock: one think per bot per frame
                br.think(v);
            }
        }
        for c in 0..bots as usize {
            let n = heavy_count(c);
            assert_eq!(n, 8, "{bots} bots, K={k}: client {c} heavy-thought {n} times in {} frames", 8 * k);
        }
    }
}

#[test]
/// no bot performs two expensive thinks in the same frame - counted at the trace callback (the real heavy
/// work), 24..128 bots, with a think slow enough that the scheduler widens K while the run is going
fn no_bot_thinks_heavy_twice_in_one_frame() {
    for bots in [24u32, 64, 96, 128] {
        clear_counters();
        let mut br = Brain::new();
        br.trace = Some(slow_trace);
        let mut views = arena(bots);
        let mut prev_cnt: Vec<u32> = vec![0; bots as usize];
        let mut k_moved = false;
        let k_start = br.sched.k();
        for f in 0..12u32 {
            br.set_frame(f, bots);
            assert!(br.sched.k() <= MAX_SLICE, "{bots} bots: K past the slice cap");
            for v in views.iter_mut() { v.server_time = 1000 + (f as i32) * 50; br.think(v); }
            for c in 0..bots as usize {
                let n = heavy_count(c);
                assert!(n - prev_cnt[c] <= 1, "{bots} bots: client {c} heavy-thought {} times in frame {f}",
                        n - prev_cnt[c]);
                prev_cnt[c] = n;
            }
            if br.sched.k() != k_start { k_moved = true; }
        }
        assert!(k_moved, "{bots} bots: the scheduler never answered the slow thinks");
        let total: u32 = heavy_total(bots as usize);
        assert!(total > 0, "not one heavy think was counted");
    }
}

#[test]
/// K grows with the bot count, shrinks with a bigger budget, and a heavier measured think buys a bigger K;
/// the conservative default guarantees the per-frame cap for every count up to 128
fn k_follows_bots_budget_and_measurement() {
    let mut s = Scheduler::default();
    // conservative default: K == ceil(bots / min(20, MAX_HEAVY_PER_FRAME)), never more than MAX_SLICE
    let per_frame = (DEFAULT_BUDGET_US / DEFAULT_US_PER_THINK).min(MAX_HEAVY_PER_FRAME as u64) as u32;
    for bots in 1..=128u32 {
        s.begin_frame(0, bots);
        assert_eq!(s.k(), bots.div_ceil(per_frame).min(MAX_SLICE), "{bots} bots at the default estimate");
    }
    // more bots -> bigger K, and K never exceeds the bot count (nobody starves)
    let mut prev = 0;
    for bots in [4u32, 16, 32, 64, 96, 128] {
        s.begin_frame(0, bots);
        assert!(s.k() >= prev && s.k() <= bots.max(1), "{bots}: K={} after prev={}", s.k(), prev);
        prev = s.k();
    }
    // budget moves K at a realistic cost: a 250 us heavy think pays for 8 per frame at 2 ms, 16 (the cap) at 16 ms
    let mut s = Scheduler::default();
    s.begin_frame(0, 96);
    for _ in 0..60 {
        s.begin_heavy();
        let t = Instant::now();
        while t.elapsed() < Duration::from_micros(250) {}
        s.finish_heavy();
    }
    assert!((240..=320).contains(&s.us_per_think()), "estimate after 60 x 250 us thinks: {}", s.us_per_think());
    let base = s.k();
    assert!((6..=14).contains(&base), "K after a measured ~250 us think at 2 ms: {base}");
    s.set_budget_us(DEFAULT_BUDGET_US * 2);
    assert!(s.k() <= base, "a bigger budget grew K");
    s.set_budget_us(DEFAULT_BUDGET_US * 8);
    assert_eq!(s.k(), 6, "8x budget -> 16 per frame (the cap) -> K 6");
    // teeth: the meter sees a slow think and K answers the formula K = ceil(bots / floor(budget / us))
    let mut s = Scheduler::default();
    s.begin_frame(0, 128);
    for _ in 0..60 {
        s.begin_heavy();
        let t = Instant::now();
        while t.elapsed() < Duration::from_micros(SLOW_US) {}
        s.finish_heavy();
    }
    assert!(s.measured_us_per_think() >= SLOW_US, "scheduler is blind to a {SLOW_US} us think: {:?}",
            s.measured_us_per_think());
    assert_eq!(s.k(), MAX_SLICE, "a {SLOW_US} us think (> budget) at 128 bots must slice to {MAX_SLICE}");
    // and stay blind to noise: instant stub thinks must not move K at all (nothing slow happened)
    let mut s = Scheduler::default();
    s.begin_frame(0, 128);
    let before = s.k();
    for _ in 0..60 { s.begin_heavy(); s.finish_heavy(); }
    assert_eq!(s.k(), before, "measurement alone (no load) moved K");
    // a lone wild spike (a cold first call, the OS descheduling the VM mid-think) must not move K either:
    // two 40 ms samples among cheap ones - the median of the window ignores them...
    let mut s = Scheduler::default();
    s.begin_frame(0, 96);
    let k_before = s.k();
    for _ in 0..9 {
        s.begin_heavy();
        let t = Instant::now();
        while t.elapsed() < Duration::from_micros(5) {}
        s.finish_heavy();
    }
    for _ in 0..2 {
        s.begin_heavy();
        let t = Instant::now();
        while t.elapsed() < Duration::from_micros(40_000) {}
        s.finish_heavy();
    }
    for _ in 0..5 {
        s.begin_heavy();
        let t = Instant::now();
        while t.elapsed() < Duration::from_micros(5) {}
        s.finish_heavy();
    }
    assert!(s.us_per_think() < DEFAULT_US_PER_THINK, "lone spikes moved the estimate: {}", s.us_per_think());
    assert_eq!(s.k(), k_before, "cheap thinks are already at the per-frame cap; K must not worsen");
    // ...but the same spikes every time are real load: K goes to one heavy think per frame at most
    let mut s = Scheduler::default();
    s.begin_frame(0, 96);
    for _ in 0..60 {
        s.begin_heavy();
        let t = Instant::now();
        while t.elapsed() < Duration::from_micros(40_000) {}
        s.finish_heavy();
    }
    assert_eq!(s.us_per_think(), crate::scheduler::MAX_US_PER_THINK, "the clamp bounds even 40 ms thinks");
    assert_eq!(s.k(), 96, "thinks the budget cannot pay for slice one per frame (K = bots)");
    // clamps: microsecond stub thinks stay legal, zero budget still spreads one bot per frame
    let mut s = Scheduler::default();
    s.begin_frame(0, 64);
    for _ in 0..200 { s.begin_heavy(); s.finish_heavy(); }
    assert!(s.us_per_think() >= MIN_US_PER_THINK);
    assert!((1..=MAX_SLICE).contains(&s.k()));
    s.set_budget_us(0); // clamped to the floor: the spread stays legal, one cap-sized slice per frame
    assert_eq!(s.budget_us(), 50);
    assert_eq!(s.k(), 4, "64 cheap bots: 16 per frame");
    for _ in 0..30 { // expensive thinks on a floor budget: one heavy bot per frame, K = every bot
        s.begin_heavy();
        let t = Instant::now();
        while t.elapsed() < Duration::from_micros(SLOW_US) {}
        s.finish_heavy();
    }
    assert_eq!(s.k(), 64, "a budget below one think must still spread, one bot per frame");
}

#[test]
/// the measured microseconds-per-heavy-think at 64 and 96 bots: real numbers from a real heavy think, and
/// teeth - a 1200 us stub reads big, a cheap one reads small (a probe that always reads "perfect" is broken)
fn measured_us_per_think_at_64_and_96_bots() {
    for bots in [64u32, 96] {
        // the cheap real thing: one trace, one candidate, no graph -> an honest few microseconds
        let mut br = Brain::new();
        br.trace = Some(clear);
        let mut views = arena(bots);
        for f in 0..24u32 {
            br.set_frame(f, bots);
            for v in views.iter_mut() { v.server_time = 1000 + (f as i32) * 50; br.think(v); }
        }
        let cheap = br.sched.measured_us_per_think();
        assert!(cheap < 200, "{bots} bots: a one-trace think measured {cheap} us");
        println!("scheduler @ {bots} bots, K={}, {} us per heavy think (cheap stub)", br.sched.k(), cheap);

        // teeth: the same arena with a 1200 us heavy think must read at least that per think
        let mut br = Brain::new();
        br.trace = Some(slow_trace);
        let mut views = arena(bots);
        for f in 0..9u32 {
            br.set_frame(f, bots);
            for v in views.iter_mut() { v.server_time = 1000 + (f as i32) * 50; br.think(v); }
        }
        assert!(br.sched.measured_count() > 0, "the slow arena measured nothing");
        assert!(br.sched.measured_us_per_think() >= SLOW_US,
                "{bots} bots x {SLOW_US} us think read {} us - the meter is blind",
                br.sched.measured_us_per_think());
        // and K must answer: a 1200 us think (over the 2 ms budget) slices to K = bots
        assert_eq!(br.sched.k(), bots, "K={} did not grow for the slow thinks", br.sched.k());
        println!("scheduler @ {bots} bots, K={}, {} us per heavy think (slow stub)",
                 br.sched.k(), br.sched.measured_us_per_think());
    }
}

#[test]
/// finish_heavy without begin_heavy is a no-op, and a reset drops the samples but keeps the estimate
fn an_unpaired_finish_records_nothing() {
    let mut s = Scheduler::default();
    s.begin_frame(0, 32);
    assert_eq!(s.finish_heavy(), 0, "an unpaired finish timed nothing");
    assert_eq!(s.measured_count(), 0);
    s.begin_heavy();
    s.finish_heavy();
    assert_eq!(s.measured_count(), 1);
    let est = s.us_per_think();
    s.reset_measurement();
    assert_eq!(s.measured_count(), 0);
    assert_eq!(s.measured_us_per_think(), 0);
    assert_eq!(s.us_per_think(), est, "reset kept the estimate, dropped the samples");
}

#[test]
/// the heavy flag in brain agrees with the scheduler flag for every client and frame, at every bot count
fn brain_and_scheduler_agree_on_the_slice() {
    for bots in [1u32, 2, 17, 63, 64, 96, 128] {
        let mut br = Brain::new();
        let mut s = Scheduler::default();
        for f in 0..(MAX_SLICE + 3) {
            br.set_frame(f, bots);
            s.begin_frame(f, bots);
            for c in 0..bots as i32 {
                assert_eq!(br.is_heavy_frame(c), s.is_heavy(c), "{bots} bots, frame {f}, client {c}");
            }
        }
    }
}
