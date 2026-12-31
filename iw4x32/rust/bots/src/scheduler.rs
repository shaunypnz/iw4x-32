//! Frame-budget scheduler: who does the expensive think this frame.
//!
//! A heavy think (sight traces, target pick, A*) costs tens of microseconds; a light one about a microsecond.
//! `bot_native 1` makes the server think every bot every frame, so the heavy work is spread: a bot thinks
//! heavy when `clientNum % K == frame % K`, and K is chosen so one frame's heavy work fits a microsecond
//! budget - `K = ceil(bots * us_per_think / budget_us)`, clamped to MAX_SLICE. `us_per_think` starts at the
//! conservative DEFAULT_US_PER_THINK and follows the real measurements (the median of the last SAMPLE_WINDOW
//! heavy thinks), so a busy map slows reactions a little instead of eating the frame, and a cheap one reacts
//! faster. Every bot heavy-thinks once in every K frames and never twice in one frame.

use std::time::Instant;

/// server frames one round of heavy thinks may not stretch over
pub const MAX_SLICE: u32 = 128;
/// heavy thinks one frame may carry, however cheap they measure
pub const MAX_HEAVY_PER_FRAME: u32 = 16;
/// µs per heavy think assumed until real measurements land (a safe overestimate, never underestimate)
pub const DEFAULT_US_PER_THINK: u64 = 100;
/// clamp for measured values: one bad timer sample must not move K by orders of magnitude
pub const MIN_US_PER_THINK: u64 = 1;
pub const MAX_US_PER_THINK: u64 = 5000;
/// what all heavy bot thinks together may cost per server frame
pub const DEFAULT_BUDGET_US: u64 = 2000;
/// raw µs samples the estimate is the median of (a ring)
pub const SAMPLE_WINDOW: usize = 16;
/// a median needs half the window before it may move K: one cold-cache or OS-scheduler spike
/// (a loaded VM shows 10 ms "thinks") must not, sustained load does
pub const MIN_SAMPLES_FOR_ESTIMATE: usize = 8;

/// the round-robin state: current K, the measured cost, the frame cursor and the timing of the current think
#[derive(Clone, Debug)]
pub struct Scheduler {
    budget_us: u64,
    us_per_think: u64,
    bot_count: u32,
    frame: u32,
    k: u32,
    start: Option<Instant>,
    thinks_measured: u64,
    us_measured: u64,
    samples: [u32; SAMPLE_WINDOW],
    sample_i: usize,
    sample_n: usize,
}

impl Default for Scheduler {
    /// Initializes a scheduler for zero bots at the default budget.
    fn default() -> Self {
        Scheduler {
            budget_us: DEFAULT_BUDGET_US,
            us_per_think: DEFAULT_US_PER_THINK,
            bot_count: 0,
            frame: 0,
            k: 1,
            start: None,
            thinks_measured: 0,
            us_measured: 0,
            samples: [0; SAMPLE_WINDOW],
            sample_i: 0,
            sample_n: 0,
        }
    }
}

impl Scheduler {
    /// Begins one server frame: remembers the live bot count and recomputes K from the measured cost.
    pub fn begin_frame(&mut self, frame: u32, bot_count: u32) {
        self.frame = frame;
        self.bot_count = bot_count;
        self.recompute();
    }

    /// how many frames one full round of heavy thinks takes right now (always >= 1)
    pub fn k(&self) -> u32 { self.k }

    pub fn budget_us(&self) -> u64 { self.budget_us }

    /// the current µs-per-heavy-think estimate: the median of the recent window once it has MIN_SAMPLES_FOR_
    /// ESTIMATE samples, the (carried) default before that
    pub fn us_per_think(&self) -> u64 { self.us_per_think }

    /// how many bots land in this frame's slice (what K actually admits per frame)
    pub fn heavy_per_frame(&self) -> u32 {
        let k = self.k.max(1);
        (self.bot_count + k - 1) / k
    }

    /// the engine's frame is not necessarily this brain's frame when bots join mid-round; the cursor is the
    /// modulo class, so a skipped frame only shifts who is next, never skips a whole slice forever
    pub fn is_heavy(&self, client: i32) -> bool {
        let k = self.k;
        k <= 1 || (client.max(0) as u64 % k as u64) == (self.frame as u64 % k as u64)
    }

    /// a heavy think is about to run: remember when, so finish_heavy can measure it
    pub fn begin_heavy(&mut self) { self.start = Some(Instant::now()); }

    /// the heavy think that begin_heavy started is done: fold its duration into the estimate.
    /// Returns the measured microseconds. An unpaired call (no begin) measures nothing and changes nothing -
    /// proven by `an_unpaired_finish_records_nothing`.
    pub fn finish_heavy(&mut self) -> u64 {
        let Some(t0) = self.start.take() else { return 0 };
        let us = t0.elapsed().as_micros().min(u128::from(u32::MAX)) as u64;
        self.us_measured += us;
        self.thinks_measured += 1;
        // the estimate is the median of the last SAMPLE_WINDOW clamped samples: robust against the lone
        // spikes a loaded host throws at any timer, and it follows real load once it persists
        self.samples[self.sample_i] = us.clamp(MIN_US_PER_THINK, MAX_US_PER_THINK) as u32;
        self.sample_i = (self.sample_i + 1) % SAMPLE_WINDOW;
        if self.sample_n < SAMPLE_WINDOW { self.sample_n += 1; }
        if self.sample_n >= MIN_SAMPLES_FOR_ESTIMATE {
            let mut win = [0u32; SAMPLE_WINDOW];
            win[..self.sample_n].copy_from_slice(&self.samples[..self.sample_n]);
            win[..self.sample_n].sort_unstable();
            self.us_per_think = win[self.sample_n / 2] as u64;
        }
        self.recompute();
        us
    }

    /// average µs per measured heavy think since the last reset (0 before the first): the honest number the
    /// live console and the tests read, not the median the scheduler steers on
    pub fn measured_us_per_think(&self) -> u64 {
        if self.thinks_measured == 0 { 0 } else { self.us_measured / self.thinks_measured }
    }

    pub fn measured_count(&self) -> u64 { self.thinks_measured }

    /// new map or new session: keep the budget and the estimate, drop the samples and any running timer
    pub fn reset_measurement(&mut self) {
        self.start = None;
        self.thinks_measured = 0;
        self.us_measured = 0;
        self.samples = [0; SAMPLE_WINDOW];
        self.sample_i = 0;
        self.sample_n = 0;
    }

    /// change the per-frame budget (a dvar in the DLL later; tests use it to prove K follows the budget)
    pub fn set_budget_us(&mut self, budget_us: u64) {
        self.budget_us = budget_us.clamp(50, 1_000_000);
        self.recompute();
    }

    fn recompute(&mut self) {
        // heavy thinks per frame the budget pays for; bots <= this always means K == 1
        let per_frame = (self.budget_us / self.us_per_think.max(MIN_US_PER_THINK))
            .clamp(1, u64::from(MAX_HEAVY_PER_FRAME)) as u32;
        self.k = self.bot_count.div_ceil(per_frame).clamp(1, MAX_SLICE);
    }
}
