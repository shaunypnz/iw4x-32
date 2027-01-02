#pragma once

#include <map>
#include <string>
#include <vector>

namespace Components
{
  // IW4x-32: the client's own match summary - the numbers the local player earned, kept on the
  // player's own computer and shown after the match.
  //
  // Where MatchStats records a whole match on the server from the game log, this reads what the
  // client is told anyway: every death on the server arrives at CG_Obituary (0x1400AEF70) with
  // the victim's and the killer's client number and the weapon that did it, and the client's own
  // number and name come from the client globals. The hook sits on the one call site that reaches
  // the handler (0x1400AE896, the event dispatcher's case 0x62) because the handler's entry is
  // already taken by Gore's obituary door - a second detour there would copy Gore's jump into
  // this one's trampoline.
  //
  // Strictly client-side and strictly local: nothing is sent anywhere, the file is written through
  // the engine's own FS under the player's homepath, and cg_matchSummary off (the default) is
  // exactly the picture and behaviour of today - no recording, no file, no console line.
  //
  class MatchSummary : public Component
  {
  public:
    MatchSummary();

    // cg_matchSummary: the one switch. Off is off - the obituary hook forwards without reading.
    static Dvar::Var Enabled;

    // The folder under the player's homepath the records live in, and the delete button's target.
    static constexpr const char* DIR = "matchsummary";

    // The obituary, as the dispatcher hands it: the client globals it belongs to, the event the
    // handler reads its two client numbers out of (victim at +0x7C, killer at +0x80) and the
    // weapon key - a weapon index below the game's limit, or the limit plus a means of death.
    static void OnObituary(int localClientNum, const int* death, unsigned int weaponKey);

    // IW4x-32: a match opens when the client loads a level (CL_InitCGame), not when the first
    // obituary arrives. A run whose bots never fight has no obituary at all, and a match that
    // opened on its first death would never open - the player played it, the numbers are zero,
    // and the record says so. The obituary hook still fills in what the match held.
    static void OnMatchStart();

    // Writes the current match into the history file and prints what really ran:
    // "IW4X32_SUMMARY;saved;kills=N" when the file is on disk, and never that line otherwise.
    // final=false is a checkpoint (the match stays open); final=true ends the match.
    static void SaveMatch(const char* reason, bool final);

    // The console command the delete button runs: removes the history file and says so.
    static void DeleteRecords();

    // One match of the history file, in the shape the JSON helpers read and write.
    struct Match
    {
      long long startMs = 0;
      long long endMs = 0;
      std::string map;
      int kills = 0;
      int deaths = 0;
      int headshots = 0;
      int bestStreak = 0;
      std::vector<std::pair<std::string, int>> weapons; // name, kills - sorted by kills, then name
      std::vector<std::pair<std::string, int>> beats;   // name, kills - who you beat most
      std::vector<std::pair<std::string, int>> beatenBy; // name, deaths - who beat you most
    };

  private:

    static std::map<std::string, int> WeaponKills;
    static std::map<int, int> Beats;   // victim clientNum -> your kills on them
    static std::map<int, int> BeatenBy; // killer clientNum -> your deaths to them
    static int MyClientNum;
    static int Kills;
    static int Deaths;
    static int Headshots;
    static int Streak;
    static int BestStreak;
    static long long StartMs;
    static bool Dirty;      // something happened since the last save
    static bool HaveMatch;  // a match is under way (events seen, not yet saved away)
    static bool Hooked;     // the obituary call was redirected (false: the bytes said no)
    static std::string MapName;

    static void Reset();
    static void Frame(); // the periodic save while a match is open
    static std::string ClientName(int clientNum);
    static bool WriteHistory(const std::vector<Match>& history, const Match& current);
  };
}