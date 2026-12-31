#pragma once

#include <array>
#include <string>
#include <vector>

namespace Components
{
  // IW4x-32: per-match recording and a stats page for a dedicated server.
  //
  // MW2's multiplayer scripts write their game events - kills, hits - into the engine's
  // games log with `logprint`, which reaches the native G_LogPrintf() as the exact line the
  // game composed (maps/mp/gametypes/_damage.gsc builds the K; and D; lines field by field,
  // and upstream's restored x64 logprint builtin hands them straight here). One detour at
  // that function sees every line without changing what the log file receives: the line is
  // formatted like the engine would, fed to the recorder when the dvar is on, and forwarded
  // through the trampoline as ("%s", line) - the same bytes, the same timestamp, the same
  // drop-if-logging-is-off behaviour of the stock function.
  //
  // The recorder aggregates the current match (kills, deaths, weapons, streaks, per-life
  // timelines) and writes one JSON file per match through the engine's own FS, so files land
  // under the server homepath like demos do. The GSC ends a match by notifying the level
  // "game_ended" (maps/mp/gametypes/_gamelogic.gsc endGame) - that level notify is the
  // intermission write; the native ExitLevel / ShutdownGame lines in the same stream and the
  // VM shutdown at a map change are the fallback that still records a match cut short.
  // iw4x32/tools/matchstats_html.py turns the files into static pages.
  //
  // Client-side nothing happens: the dvar is registered everywhere (default 0), but the two
  // detours, the frame tick and the file live only behind Dedicated::IsEnabled() - a
  // player's engine is not patched at all for a server feature.
  class MatchStats : public Component
  {
  public:
    MatchStats();

    // Rows check_match_stats.py reads out of the built DLL: one string per row, one
    // contiguous run of bytes each (the Gore::GORE_SPECS route). RegisterDvars parses rows
    // 2 and 3 back and refuses to register a dvar that disagrees with them.
    static const char* const MATCHSTATS_SPECS[5];

    // The JSON record, as a flat key table: "<section>:<key>", in the order the writer
    // emits them. matchstats_core.py carries the same table; the check compares the two,
    // so the DLL and the page generator cannot drift apart.
    static const char* const MATCHSTATS_KEYS[57];

    // Trampoline signatures; the detour table lives in the .cpp's anonymous namespace.
    using RawScrNotify_t = void(int entnum, Game::scr_string_t stringValue, unsigned int paramcount);

  private:
    // IW4x-32: game-log lines come from Logger::AddGameLogListener, not a detour of G_LogPrintf
    // (0x14019D7C0): Logger already jumps away at that entry, a detour installed after it copied that
    // jump into its trampoline, and every server died at its first log line (InitGame), 2026-12-19.

    // Scr_NotifyId(int entnum, scr_string_t, unsigned paramcount): the engine's notify
    // dispatcher. Scr_NotifyLevel is a 16-byte thunk with a rip-relative operand into it
    // (uncopyable), and it tail-jumps here, so this is the one hook that sees every
    // level notify. The first instruction (mov [RSP+8],RBX) is 5 position-independent
    // bytes - the trampoline is sound.
    static constexpr std::uintptr_t SCR_NOTIFY_ID = 0x140228F50;
    static constexpr std::size_t SCR_NOTIFY_ID_PROLOGUE = 5;

    // One line of the game's log, as the engine hands it to G_LogPrintf.
    static constexpr std::size_t LINE_BYTES = 1024;

    // Rewrites of the open match file while intermission runs (crash safety, and a page
    // left open in a browser keeps up).
    static constexpr int FLUSH_PERIOD_MS = 5000;

    // The other side of one event: a kill row names its victim, life.death names its
    // killer - same seven fields, read out under the kill: / death: JSON sections.
    struct KillRef
    {
      long long offsetMs = 0;
      int otherNum = -1;
      std::string other;
      std::string weapon;
      std::string mod;
      std::string hitLoc;
      int damage = 0;
    };

    struct HitRef
    {
      long long offsetMs = 0;
      int fromNum = -1;
      std::string from;
      std::string weapon;
      std::string mod;
      std::string hitLoc;
      int damage = 0;
    };

    struct WeaponRow
    {
      std::string name;
      int kills = 0;
      int headshots = 0;
      int damage = 0;
      int hits = 0;
    };

    struct Life
    {
      int index = 0;
      long long startedOffsetMs = 0;
      long long endedOffsetMs = 0;
      bool ended = false;
      std::vector<KillRef> kills;
      std::vector<HitRef> damageTaken;
      KillRef death{};
      bool hasDeath = false;
    };

    struct Player
    {
      bool used = false;
      std::string guid;
      int clientNum = -1;
      std::string name;
      std::string team;
      int kills = 0;
      int deaths = 0;
      int headshots = 0;
      int meleeKills = 0;
      int longestKillstreak = 0;
      int currentKillstreak = 0;
      int damage = 0;
      std::vector<WeaponRow> weapons; // sorted by name; a match is short, a vector beats a map
      std::vector<Life> lives;
    };

    static std::array<Player, Game::MAX_CLIENTS> Players;
    static std::string GeneratedBy; // "IW4x-32 rNNNN-B" - set once at dvar init

    static std::int64_t StartMonoMs; // timeGetTime at the first event of the match
    static std::int64_t LastMonoMs;
    static long long StartUnixMs;
    static bool HaveEvents;
    static bool Intermission; // "game_ended" seen: the match is over, the map may not have turned
    static std::int64_t NextFlushMs;
    static std::string OpenFileName; // the file this match was written to, for rewrites

    // Parsed fields of one K; or D; line. The semicolon layout of _damage.gsc:
    // victim first, attacker second, world kills carry num -1 and team "world".
    struct EventLine
    {
      bool isKill = false;
      std::string victimGuid;
      int victimNum = -1;
      std::string victimTeam;
      std::string victimName;
      std::string attackerGuid;
      int attackerNum = -1;
      std::string attackerTeam;
      std::string attackerName;
      std::string weapon;
      int damage = 0;
      std::string mod;
      std::string hitLoc;
    };

    static bool Active(); // dedicated and iw4x32_matchstats != 0

    static void RegisterDvars();

    static void OnGameLogLine(const char* line);
    static void Scr_Notify_Hk(int entnum, Game::scr_string_t stringValue, unsigned int paramcount);

    static void Observe(char* line, std::int64_t nowMs);
    [[nodiscard]] static bool ParseEventLine(const char* line, EventLine& out);
    static void OnJoinTeam(const char* line, std::int64_t nowMs);
    static void OnKill(const EventLine& e, std::int64_t nowMs);
    static void OnHit(const EventLine& e, std::int64_t nowMs);

    static Player& PlayerFor(const std::string& guid, int num, const std::string& name,
                             const std::string& team);
    static void OpenLife(Player& p, std::int64_t nowMs);
    static WeaponRow& WeaponFor(Player& p, const std::string& name);
    static long long Offset(std::int64_t nowMs);

    // Writes the match file (creating OpenFileName the first time) and returns whether the
    // write succeeded. Every close path goes through here.
    static bool Flush(const char* reason, bool complete, std::int64_t nowMs);

    static void ResetMatch();
    static void OnVMSwitch(); // flush the unfinished match, then clear
    static void Frame(); // server-loop intermission rewrite + fallback lines

    static void JsonEscape(const std::string& text, std::string& out);
    static void BuildJson(const char* reason, bool complete, std::int64_t endNowMs, std::string& out);
  };
}
