//! Bot Warfare's waypoint graphs, read from the same CSV files its GSC reads
//! (`scriptdata/waypoints/<map>_wp.csv`, `readWpsFromFile` in `_bot_utility.gsc`).
//!
//! Line 1 is the count, then one waypoint per line: `x y z,<links space-separated>,<type>,<angles>,...`.
//! Types seen in the shipped files: stand crouch prone climb claymore grenade javelin.

use std::collections::BinaryHeap;
use std::cmp::Ordering;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind { Stand, Crouch, Prone, Climb, Claymore, Grenade, Javelin, Other }

impl Kind {
    /// Converts a string slice into a specific waypoint kind by matching its trimmed content.
    fn parse(s: &str) -> Kind {
        match s.trim() {
            "stand" | "" => Kind::Stand,
            "crouch" => Kind::Crouch,
            "prone" => Kind::Prone,
            "climb" => Kind::Climb,
            "claymore" => Kind::Claymore,
            "grenade" => Kind::Grenade,
            "javelin" => Kind::Javelin,
            _ => Kind::Other,
        }
    }
}

#[derive(Clone, Debug)]
pub struct Waypoint {
    pub origin: [f32; 3],
    pub links: Vec<u32>,
    pub kind: Kind,
}

#[derive(Clone, Debug, Default)]
pub struct Graph {
    pub wps: Vec<Waypoint>,
    /// lines that could not be read, links that pointed past the end, links with no way back
    pub bad_lines: usize,
    pub bad_links: usize,
    pub one_way_links: usize,
}

pub const MAX_WAYPOINTS: usize = 8192;

fn vec3(s: &str) -> Option<[f32; 3]> {
    let mut it = s.split_whitespace().map(|v| v.parse::<f32>());
    let v = [it.next()?.ok()?, it.next()?.ok()?, it.next()?.ok()?];
    if v.iter().all(|f| f.is_finite()) { Some(v) } else { None }
}

impl Graph {
    /// Never panics on bad input: unreadable lines and bad links are counted and dropped. Err only when
    /// nothing usable is left.
    pub fn parse(text: &str) -> Result<Graph, String> {
        let mut lines = text.lines().map(|l| l.trim_end_matches('\r'));
        let count: usize = lines.next().and_then(|l| l.trim().parse().ok())
            .ok_or_else(|| "line 1 is not the waypoint count".to_string())?;
        if count == 0 || count > MAX_WAYPOINTS {
            return Err(format!("waypoint count {count} is outside 1..={MAX_WAYPOINTS}"));
        }
        let mut g = Graph::default();
        let mut dead = vec![false; count];
        // keep the file's numbering: a line we cannot read becomes an isolated waypoint at the origin
        // (no links in or out), so the indices the other lines use still mean the same waypoint
        for _ in 0..count {
            let Some(line) = lines.next() else {
                g.bad_lines += 1; dead[g.wps.len()] = true; g.wps.push(Self::dead()); continue
            };
            let mut f = line.split(',');
            let origin = f.next().and_then(vec3);
            let links = f.next().unwrap_or("");
            let kind = Kind::parse(f.next().unwrap_or(""));
            match origin {
                Some(o) => {
                    let mut ls = Vec::new();
                    for tok in links.split_whitespace() {
                        match tok.parse::<u32>() {
                            Ok(i) if (i as usize) < count => ls.push(i),
                            _ => g.bad_links += 1,
                        }
                    }
                    g.wps.push(Waypoint { origin: o, links: ls, kind });
                }
                None => { g.bad_lines += 1; dead[g.wps.len()] = true; g.wps.push(Self::dead()); }
            }
        }
        // links to an unreadable line go nowhere
        for w in g.wps.iter_mut() {
            let before = w.links.len();
            w.links.retain(|&i| !dead[i as usize]);
            g.bad_links += before - w.links.len();
        }
        for (i, w) in g.wps.iter().enumerate() {
            for &j in &w.links {
                if !g.wps[j as usize].links.contains(&(i as u32)) { g.one_way_links += 1; }
            }
        }
        if g.wps.iter().all(|w| w.links.is_empty()) {
            return Err("no waypoint has a usable link".into());
        }
        Ok(g)
    }

    fn dead() -> Waypoint { Waypoint { origin: [0.0; 3], links: Vec::new(), kind: Kind::Other } }

    pub fn len(&self) -> usize { self.wps.len() }

    /// the closest waypoint that has links (an isolated one is no start for a route)
    pub fn nearest(&self, p: [f32; 3]) -> Option<usize> {
        let mut best = None;
        let mut bd = f32::MAX;
        for (i, w) in self.wps.iter().enumerate() {
            if w.links.is_empty() { continue; }
            let d = dist2(w.origin, p);
            if d < bd { bd = d; best = Some(i); }
        }
        best
    }

    /// A* over the links, cost = distance (+ a penalty on climb/prone, like Bot Warfare's typePenalty).
    /// Returns the waypoints from start to goal, both included. `budget` caps the expanded nodes.
    pub fn route(&self, start: usize, goal: usize, budget: usize) -> Option<Vec<usize>> {
        let n = self.wps.len();
        if start >= n || goal >= n { return None; }
        if start == goal { return Some(vec![start]); }
        let mut g = vec![f32::INFINITY; n];
        let mut from = vec![u32::MAX; n];
        let mut closed = vec![false; n];
        let mut open = BinaryHeap::new();
        g[start] = 0.0;
        open.push(Node { f: dist(self.wps[start].origin, self.wps[goal].origin), i: start as u32 });
        let mut expanded = 0;
        while let Some(Node { i, .. }) = open.pop() {
            let i = i as usize;
            if closed[i] { continue; }
            if i == goal {
                let mut path = vec![goal];
                let mut c = goal;
                while c != start { c = from[c] as usize; path.push(c); }
                path.reverse();
                return Some(path);
            }
            closed[i] = true;
            expanded += 1;
            if expanded > budget { return None; }
            for &j in &self.wps[i].links {
                let j = j as usize;
                if closed[j] { continue; }
                let pen = match self.wps[j].kind { Kind::Climb | Kind::Prone => 256.0, _ => 0.0 };
                let ng = g[i] + dist(self.wps[i].origin, self.wps[j].origin) + pen;
                if ng < g[j] {
                    g[j] = ng;
                    from[j] = i as u32;
                    open.push(Node { f: ng + dist(self.wps[j].origin, self.wps[goal].origin), i: j as u32 });
                }
            }
        }
        None
    }
}

#[derive(PartialEq)]
struct Node { f: f32, i: u32 }
impl Eq for Node {}
impl Ord for Node {
    fn cmp(&self, o: &Self) -> Ordering { o.f.partial_cmp(&self.f).unwrap_or(Ordering::Equal).then(o.i.cmp(&self.i)) }
}
impl PartialOrd for Node { fn partial_cmp(&self, o: &Self) -> Option<Ordering> { Some(self.cmp(o)) } }

pub fn dist2(a: [f32; 3], b: [f32; 3]) -> f32 {
    let (x, y, z) = (a[0] - b[0], a[1] - b[1], a[2] - b[2]);
    x * x + y * y + z * z
}
pub fn dist(a: [f32; 3], b: [f32; 3]) -> f32 { dist2(a, b).sqrt() }
