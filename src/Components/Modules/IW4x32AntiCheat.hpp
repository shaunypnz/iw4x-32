#pragma once

// IW4x-32 anti-cheat (server-side, x64 only): sv_antiCheat 1 watches every player's aim, shots and
// commands and scores cheat signals over minutes - never one signal alone. sv_acSelfTest 1 makes the
// first four test clients cheat (two aim through walls, two snap) so the watcher has something to
// find and the run can prove it. sv_antiCheat 0 (the default) is today's behaviour exactly; nothing
// here ever changes what a stock client sees or sends. The scoring logic lives in the safe Rust
// crate iw4x32/rust/anticheat; this file is the engine edge that samples the frame, overrides a
// planted bot's aim for the self test, measures hits off the game log and prints the report line.

namespace Components
{
  class IW4x32AntiCheat : public Component
  {
  public:
    // IW4x-32: one player's sight answers for the frame: the enemies FeedClient measured, their
    // heads, the shared trace's answer and its time. The cheat question reads the same answers
    // the watcher scores, so a planted bot's cheat and its evidence cannot disagree about who
    // was visible.
    struct SnapEntry
    {
      int client;
      float head[3];
      int visible;
      long long tracedMs;
    };
    static constexpr int MaxSnap = 8;
    struct EnemySnap
    {
      SnapEntry e[MaxSnap];
      int n;
    };

    IW4x32AntiCheat();

    // The detour at SV_ClientThink's entry: on a new server frame it samples and scores every
    // player, then (self test) overrides a planted cheater's aim, then runs the original command.
    static void SV_ClientThink_Hk(Game::client_s* cl, Game::usercmd_s* cmd);

  private:
    // IW4x-32: answers older than this are not reused: FeedClient keeps an enemy's last sight
    // answer (with its time) until the frame budget traces it again, and an enemy never traced
    // gets no answer at all - "hidden, measured now" out of a spent budget would invent
    // evidence. The crate drops answers past its own stale limit on its own.
    static constexpr int REUSE_STALE_MS = 2000;

    static void(*SV_ClientThink_Original)(Game::client_s*, Game::usercmd_s*);

    static const Game::dvar_t* sv_antiCheat;
    static const Game::dvar_t* sv_acSelfTest;

    static bool Enabled();     // sv_antiCheat on
    static bool SelfTestOn();  // sv_antiCheat and sv_acSelfTest on

    static void RegisterDvars();
    static void OnVMSwitch();          // a map change: forget the match
    static void OnGameLogLine(const char* line); // hits: 'D'/'K' game-log lines
    static void OnClientConnect(Game::client_s* cl);
    static void OnClientDisconnect(int clientNum);

    static void FeedClient(Game::client_s* cl, Game::usercmd_s* cmd, long long now);
    static void MaybeReport(bool force); // print the IW4X32_AC line at the match's end / periodically
    // override a planted bot's aim; true while the machine holds the bot cheating (IW4x-32)
    static bool CheatAim(Game::client_s* cl, Game::usercmd_s* cmd, long long now);

    // per-frame state
    static long long LastAcTime;      // the ms clock of the frame already opened
    static bool MatchRunning;         // a match is being watched
    static int ReportCounter;         // frames since the last periodic report
    static int TraceCursor;           // sight traces spent this frame (the budget guard)
    static bool WasAlive[Game::MAX_CLIENTS];  // per client: alive last frame (spawn = the 0 -> 1 edge)
    static bool ForcedAim[Game::MAX_CLIENTS]; // IW4x-32: the previous frame overrode this bot's aim (self test only)
    static EnemySnap Snap[Game::MAX_CLIENTS]; // IW4x-32: the frame's sight snapshot per client
  };
}