//! The per-bot brain: pick a target among the enemies the engine hands in, aim at it with a human reaction
//! time and an error that shrinks while the target stays in sight, fire, reload, and otherwise walk the
//! waypoint graph. State lives here, per client slot; the engine is only read (through BotView) and asked for
//! sight traces (through the trace callback).

use crate::ffi::{BotCmd, BotView, BUTTON_ATTACK, BUTTON_ADS, BUTTON_CROUCH, BUTTON_PRONE, BUTTON_RELOAD,
                 BUTTON_SPRINT, BUTTON_UP};
use crate::scheduler::Scheduler;
use crate::waypoints::{dist, Graph, Kind};

pub const MAX_CLIENTS: usize = 2048;
/// how far a bot notices an enemy at all
const SIGHT_RANGE: f32 = 6000.0;
/// half the field of view a bot notices a new enemy in, degrees (a target already held is kept outside it)
const FOV_HALF: f32 = 70.0;
const REACH_XY: f32 = 40.0;
const STUCK_MS: i32 = 1800;
/// a bot not asked for this long was dead, or the map started over: nothing it remembers is true any more
const AWAY_MS: i32 = 500;
/// A* expansion cap per route: a long map route (~300 waypoints) fits several times over
const ROUTE_BUDGET: usize = 4096;
/// sight traces one bot may ask for in one expensive think
const TRACES_PER_THINK: usize = 3;

pub type TraceFn = extern "C" fn(start: *const f32, end: *const f32, pass_client: i32) -> i32;

#[derive(Clone, Default)]
struct Bot {
    last_think: Option<i32>,
    path: Vec<usize>,
    path_i: usize,
    target: Option<i32>,
    target_seen_at: i32,
    target_last_seen: i32,
    reaction_ms: i32,
    aim_err: [f32; 2],
    last_pos: [f32; 3],
    last_pos_at: i32,
    unstick_until: i32,
    rng: u32,
    last_cmd: BotCmd,
    seen: Vec<(i32, i32)>, // (enemy client, server time of the last positive trace)
}

pub struct Brain {
    pub graph: Option<Graph>,
    bots: Vec<Bot>,
    pub trace: Option<TraceFn>,
    pub frame: u32,
    pub sched: Scheduler,
    pub stats: Stats,
}

#[derive(Default, Clone, Copy, Debug)]
pub struct Stats { pub thinks: u64, pub heavy: u64, pub routes: u64, pub route_fail: u64, pub traces: u64 }

impl Brain {
    /// Initializes a new Brain structure with default values for its internal components.
    pub fn new() -> Brain {
        Brain { graph: None, bots: vec![Bot::default(); MAX_CLIENTS], trace: None, frame: 0,
                sched: Scheduler::default(), stats: Stats::default() }
    }

    pub fn reset_bots(&mut self) { for b in self.bots.iter_mut() { *b = Bot::default(); } }

    /// the frame number and the live bot count: the frame-budget scheduler derives K from both plus the
    /// measured µs per heavy think (see scheduler.rs)
    pub fn set_frame(&mut self, frame: u32, bot_count: u32) {
        self.frame = frame;
        self.sched.begin_frame(frame, bot_count);
    }

    pub fn is_heavy_frame(&self, client: i32) -> bool {
        self.sched.is_heavy(client)
    }

    /// Determines the bot's next action; a heavy slice's real cost feeds the frame-budget scheduler.
    pub fn think(&mut self, v: &BotView) -> BotCmd {
        let heavy = self.is_heavy_frame(v.client);
        if heavy { self.sched.begin_heavy(); }
        let cmd = self.think_inner(v);
        if heavy { self.sched.finish_heavy(); } // the whole expensive slice: traces, target pick and A*
        cmd
    }

    fn think_inner(&mut self, v: &BotView) -> BotCmd {
        self.stats.thinks += 1;
        let c = v.client;
        if c < 0 || c as usize >= MAX_CLIENTS { return BotCmd::default(); }
        let heavy = self.is_heavy_frame(c);
        let trace = self.trace;
        let graph = self.graph.as_ref();
        let b = &mut self.bots[c as usize];
        if b.rng == 0 { b.rng = 0x9E37_79B9 ^ (c as u32).wrapping_mul(2_654_435_761) | 1; }
        if v.health <= 0 {
            *b = Bot { rng: b.rng, ..Bot::default() };
            return BotCmd::default();
        }
        // The game does not ask for a dead bot at all, so a new life shows only as a gap (or as a clock that went back).
        if !b.last_think.is_some_and(|t| (0..=AWAY_MS).contains(&v.server_time.wrapping_sub(t))) {
            *b = Bot { rng: b.rng, last_pos: v.origin, last_pos_at: v.server_time, ..Bot::default() };
        }
        b.last_think = Some(v.server_time);
        let mut cmd = BotCmd::default();
        cmd.angles = v.view_angles;

        // ---------------------------------------------------------------- targets (heavy frames only trace)
        let enemies = &v.enemies[..(v.enemy_count.clamp(0, crate::ffi::MAX_ENEMIES as i32) as usize)];
        if heavy {
            self.stats.heavy += 1;
            b.seen.retain(|&(_, t)| v.server_time - t < 1000);
            if let Some(tf) = trace {
                // nearest first; a held target is always re-checked, new ones only inside the field of view
                let mut cand: Vec<(f32, usize)> = enemies.iter().enumerate()
                    .map(|(i, e)| (dist(v.eye, e.head), i))
                    .filter(|&(d, i)| d < SIGHT_RANGE && (Some(enemies[i].client) == b.target
                        || angle_off(v.view_angles, v.eye, enemies[i].head) < FOV_HALF))
                    .collect();
                cand.sort_by(|a, b| a.0.partial_cmp(&b.0).unwrap_or(std::cmp::Ordering::Equal));
                for &(_, i) in cand.iter().take(TRACES_PER_THINK) {
                    let e = &enemies[i];
                    self.stats.traces += 1;
                    if tf(v.eye.as_ptr(), e.head.as_ptr(), c) != 0 {
                        b.seen.retain(|&(cl, _)| cl != e.client);
                        b.seen.push((e.client, v.server_time));
                    }
                }
            }
            // keep the target while seen recently, else take the nearest seen
            let seen_now = |cl: i32| b.seen.iter().any(|&(x, _)| x == cl);
            if let Some(t) = b.target {
                if !seen_now(t) || !enemies.iter().any(|e| e.client == t) { b.target = None; }
            }
            if b.target.is_none() {
                let best = enemies.iter().filter(|e| seen_now(e.client))
                    .min_by(|a, bb| dist(v.eye, a.head).partial_cmp(&dist(v.eye, bb.head)).unwrap_or(std::cmp::Ordering::Equal));
                if let Some(e) = best {
                    b.target = Some(e.client);
                    b.target_seen_at = v.server_time;
                    b.reaction_ms = 180 + (next(&mut b.rng) % 220) as i32; // 180..400 ms
                    let spread = 2.0 + dist(v.eye, e.head) / 400.0;       // degrees, more at range
                    b.aim_err = [signed(&mut b.rng) * spread, signed(&mut b.rng) * spread * 1.5];
                }
            }
            if b.target.is_some() { b.target_last_seen = v.server_time; }
        }

        // ---------------------------------------------------------------- combat
        let target = b.target.and_then(|t| enemies.iter().find(|e| e.client == t));
        if let Some(e) = target {
            let held = (v.server_time - b.target_seen_at).max(0) as f32;
            let k = (-held / 600.0).exp();          // error left: 1 at first sight, ~0.2 after 1 s
            let want = look_at(v.eye, e.head);
            cmd.angles = [want[0] + b.aim_err[0] * k, want[1] + b.aim_err[1] * k, 0.0];
            let close = angle_off(cmd.angles, v.eye, e.head) < 4.0 + 30.0 / (1.0 + dist(v.eye, e.head) / 100.0);
            if v.clip <= 0 {
                if v.stock > 0 { cmd.buttons |= BUTTON_RELOAD; }
            } else if held >= b.reaction_ms as f32 && close {
                // short bursts: fire 3 frames in 4
                if v.server_time / 50 % 4 != 0 { cmd.buttons |= BUTTON_ATTACK; }
                if dist(v.eye, e.head) > 700.0 { cmd.buttons |= BUTTON_ADS; }
            }
            // strafe while fighting
            let side = if (v.server_time / 900 + v.client) % 2 == 0 { 1 } else { -1 };
            cmd.right = (side * 90) as i8;
            cmd.forward = if dist(v.eye, e.head) > 900.0 { 60 } else { 0 };
            b.last_cmd = cmd;
            b.last_pos = v.origin; b.last_pos_at = v.server_time; // standing in a fight is not being stuck
            return cmd;
        }
        if v.clip <= 0 && v.stock > 0 { cmd.buttons |= BUTTON_RELOAD; }

        // ---------------------------------------------------------------- movement on the graph
        let Some(g) = graph else { return cmd };   // no graph: stand still, never wander blind
        if b.path_i >= b.path.len() {
            if !heavy { return b.last_cmd_idle(cmd); }
            let Some(start) = g.nearest(v.origin) else { return cmd };
            // a far goal: the enemy we saw last, else a random waypoint away from here
            let goal = enemies.iter().min_by(|a, bb| dist(v.origin, a.head).partial_cmp(&dist(v.origin, bb.head))
                    .unwrap_or(std::cmp::Ordering::Equal))
                .filter(|_| next(&mut b.rng) % 3 == 0)
                .and_then(|e| g.nearest(e.head))
                .unwrap_or_else(|| (next(&mut b.rng) as usize) % g.len());
            self.stats.routes += 1;
            match g.route(start, goal, ROUTE_BUDGET) {
                Some(p) if p.len() > 1 => { b.path = p; b.path_i = 0; }
                _ => { self.stats.route_fail += 1; return cmd; }
            }
        }
        let wp = &g.wps[b.path[b.path_i]];
        let dx = wp.origin[0] - v.origin[0];
        let dy = wp.origin[1] - v.origin[1];
        if (dx * dx + dy * dy).sqrt() < REACH_XY {
            b.path_i += 1;
            if b.path_i >= b.path.len() { b.path.clear(); b.path_i = 0; return cmd; }
        }
        let wp = &g.wps[b.path[b.path_i]];
        let yaw = (wp.origin[1] - v.origin[1]).atan2(wp.origin[0] - v.origin[0]).to_degrees();
        cmd.angles = [0.0, yaw, 0.0];
        cmd.forward = 127;
        match wp.kind {
            Kind::Crouch => cmd.buttons |= BUTTON_CROUCH,
            Kind::Prone => cmd.buttons |= BUTTON_PRONE,
            Kind::Climb => cmd.buttons |= BUTTON_UP,
            _ => if b.path.len() - b.path_i > 3 { cmd.buttons |= BUTTON_SPRINT },
        }
        // stuck: barely moved for a while -> jump and strafe, then route again
        if v.server_time - b.last_pos_at > STUCK_MS {
            if dist(v.origin, b.last_pos) < 32.0 {
                b.unstick_until = v.server_time + 600;
                b.path.clear(); b.path_i = 0;
            }
            b.last_pos = v.origin; b.last_pos_at = v.server_time;
        }
        if v.server_time < b.unstick_until {
            cmd.buttons |= BUTTON_UP;
            cmd.right = if b.rng & 1 == 0 { 127 } else { -127 };
        }
        b.last_cmd = cmd;
        cmd
    }
}

impl Bot {
    /// between heavy frames with no route: keep looking where we look, do not move
    fn last_cmd_idle(&self, mut cmd: BotCmd) -> BotCmd { cmd.forward = 0; cmd.right = 0; cmd }
}

fn next(s: &mut u32) -> u32 { *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5; *s }
fn signed(s: &mut u32) -> f32 { (next(s) % 2001) as f32 / 1000.0 - 1.0 }

/// IW4 angles to look from `from` at `to`: [pitch (down positive), yaw, 0], degrees
pub fn look_at(from: [f32; 3], to: [f32; 3]) -> [f32; 3] {
    let (dx, dy, dz) = (to[0] - from[0], to[1] - from[1], to[2] - from[2]);
    let yaw = dy.atan2(dx).to_degrees();
    let pitch = -(dz.atan2((dx * dx + dy * dy).sqrt())).to_degrees();
    [pitch, yaw, 0.0]
}

/// the angle in degrees between the view direction and the direction to `to`
pub fn angle_off(view: [f32; 3], from: [f32; 3], to: [f32; 3]) -> f32 {
    let f = forward(view);
    let (dx, dy, dz) = (to[0] - from[0], to[1] - from[1], to[2] - from[2]);
    let l = (dx * dx + dy * dy + dz * dz).sqrt();
    if l < 1e-3 { return 0.0; }
    let d = ((f[0] * dx + f[1] * dy + f[2] * dz) / l).clamp(-1.0, 1.0);
    d.acos().to_degrees()
}

pub fn forward(a: [f32; 3]) -> [f32; 3] {
    let (p, y) = (a[0].to_radians(), a[1].to_radians());
    [p.cos() * y.cos(), p.cos() * y.sin(), -p.sin()]
}
