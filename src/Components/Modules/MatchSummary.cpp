#include "MatchSummary.hpp"

#include <rapidjson/document.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <string>
#include <system_error>

#include "Command.hpp"
#include "Dedicated.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "FileSystem.hpp"
#include "Logger.hpp"
#include "Scheduler.hpp"
#include "Weapon.hpp"

namespace Components
{
  namespace
  {
    // The one call site that reaches CG_Obituary (0x1400AEF70) in a live game: the event
    // dispatcher's case 0x62, a five byte call. The handler's own entry is already Gore's obituary
    // door, and a second detour on it would copy Gore's jump into this one's trampoline - the same
    // trap MatchStats fell into on G_LogPrintf (2026-12-19). The call site is checked against the
    // image's own bytes before the hook goes in, and refused out loud on a mismatch.
    constexpr std::uintptr_t OBIT_CALL = 0x1400AE896;
    constexpr std::uintptr_t OBITUARY = 0x1400AEF70;

    // The event the handler reads its two client numbers out of (Gore's obituary door, same words).
    constexpr int OBIT_VICTIM = 0x7C / 4;
    constexpr int OBIT_KILLER = 0x80 / 4;

    // The history file under DIR, and how many matches it keeps.
    constexpr const char HISTORY_NAME[] = "matches.json";
    constexpr int HISTORY_MATCHES = 5;

    // The periodic save: a match that is still open gets its numbers on disk every this long, so a
    // session that ends without a clean disconnect still leaves its record. A save prints its line
    // the first time for a match and stays quiet after that - the console hears what ran, once.
    constexpr long long SAVE_PERIOD_MS = 30000;

    // Whether this open match has already said its "saved" line: true after the first save of a
    // match, back to false when the next match starts.
    bool SaidThisMatch = false;

    // A name buffer for CL_GetClientName, the size the game's own callers use.
    constexpr int NAME_SIZE = 64;

    bool ReadFile(std::string& out)
    {
      char* buffer = nullptr;
      const int size = Game::FS_ReadFile(std::format("{}/{}", MatchSummary::DIR, HISTORY_NAME).c_str(), &buffer);
      if (size <= 0 || buffer == nullptr)
      {
        return false;
      }
      out.assign(buffer, static_cast<std::size_t>(size));
      Game::FS_FreeFile(buffer);
      return true;
    }

    // One match out of the history file's "matches" array, into the shape the writer takes.
    void MatchFromJson(const rapidjson::Value& v, MatchSummary::Match& m)
    {
      if (v.HasMember("startMs")) m.startMs = v["startMs"].GetInt64();
      if (v.HasMember("endMs")) m.endMs = v["endMs"].GetInt64();
      if (v.HasMember("map") && v["map"].IsString()) m.map = v["map"].GetString();
      if (v.HasMember("kills")) m.kills = v["kills"].GetInt();
      if (v.HasMember("deaths")) m.deaths = v["deaths"].GetInt();
      if (v.HasMember("headshots")) m.headshots = v["headshots"].GetInt();
      if (v.HasMember("bestStreak")) m.bestStreak = v["bestStreak"].GetInt();

      const auto pairs = [&](const char* key, std::vector<std::pair<std::string, int>>& into)
      {
        if (!v.HasMember(key) || !v[key].IsArray()) return;
        for (const auto& p : v[key].GetArray())
        {
          if (p.IsArray() && p.Size() == 2 && p[0].IsString() && p[1].IsInt())
            into.emplace_back(p[0].GetString(), p[1].GetInt());
        }
      };
      pairs("weapons", m.weapons);
      pairs("beats", m.beats);
      pairs("beatenBy", m.beatenBy);
    }

    void MatchToJson(const MatchSummary::Match& m, std::string& out)
    {
      out += std::format("{{\"startMs\":{},\"endMs\":{},\"map\":\"{}\",\"kills\":{},\"deaths\":{},"
                         "\"headshots\":{},\"bestStreak\":{},",
                         m.startMs, m.endMs, m.map, m.kills, m.deaths, m.headshots, m.bestStreak);

      const auto pairs = [](const char* key, const std::vector<std::pair<std::string, int>>& list)
      {
        std::string s = std::format("\"{}\":[", key);
        for (std::size_t i = 0; i < list.size(); ++i)
        {
          // A name carries quotes and backslashes of its own; escape the two the JSON needs.
          std::string name = list[i].first;
          std::string esc;
          for (char c : name)
          {
            if (c == '"' || c == '\\') esc += '\\';
            esc += c;
          }
          s += std::format("[\"{}\",{}]", esc, list[i].second);
          if (i + 1 < list.size()) s += ',';
        }
        return s + ']';
      };

      out += pairs("weapons", m.weapons);
      out += ',';
      out += pairs("beats", m.beats);
      out += ',';
      out += pairs("beatenBy", m.beatenBy);
      out += '}';
    }
  }

  Dvar::Var MatchSummary::Enabled;

  std::map<std::string, int> MatchSummary::WeaponKills;
  std::map<int, int> MatchSummary::Beats;
  std::map<int, int> MatchSummary::BeatenBy;
  int MatchSummary::MyClientNum = -1;
  int MatchSummary::Kills = 0;
  int MatchSummary::Deaths = 0;
  int MatchSummary::Headshots = 0;
  int MatchSummary::Streak = 0;
  int MatchSummary::BestStreak = 0;
  long long MatchSummary::StartMs = 0;
  bool MatchSummary::Dirty = false;
  bool MatchSummary::HaveMatch = false;
  bool MatchSummary::Hooked = false;
  std::string MatchSummary::MapName;

  namespace
  {
    // The hook's target: record what the obituary says about the local player, then run the
    // handler exactly as it came. The first seven bytes of the handler are Gore's door already -
    // this never touches them, it only reads the arguments on the way past.
    void ObitCall_Hk(int localClientNum, const int* death, unsigned int weaponKey)
    {
      if (death != nullptr && MatchSummary::Enabled.get<bool>())
      {
        MatchSummary::OnObituary(localClientNum, death, weaponKey);
      }

      using Obituary = void (*)(int, const int*, unsigned int);
      reinterpret_cast<Obituary>(OBITUARY)(localClientNum, death, weaponKey);
    }
  }

  MatchSummary::MatchSummary()
  {
    if (Dedicated::IsEnabled())
    {
      return; // a server records with MatchStats; this is the player's own page
    }

    // The dvar lands on dvar init like every other one here (the CopyString allocator note), and
    // the hook goes in now: it reads nothing but the image's own bytes and installs a call redirect,
    // so it is good before the dvar system exists - and the obituaries it reads only arrive after
    // a connect.
    Events::OnDvarInit([]
    {
      Enabled = Dvar::Register<bool>("cg_matchSummary", false, Game::DVAR_ARCHIVE,
                                     "Keep a summary of your own match numbers on this computer");

      // IW4x-32: the engine runs the command line's "+set" lines BEFORE it registers ours
      // (Events::Com_InitDvars_Hk), so a "+set cg_matchSummary 1" from the launcher lands on a dvar
      // that does not exist yet. The engine keeps such a value as an external dvar and the
      // registration is meant to carry it over - but that path was never proven for a bool, and a
      // dvar that stayed 0 records nothing and prints nothing, which is exactly the silent failure
      // this feature had. Re-running the command line's set lines now that cg_matchSummary exists
      // puts the asked value on it for sure; setting a dvar to the value it already has is a no-op.
      FileSystem::Com_StartupVariable(nullptr);
    });

    std::uint8_t site[5]{};
    std::memcpy(site, reinterpret_cast<const void*>(OBIT_CALL), sizeof(site));
    if (site[0] == 0xE8 && OBIT_CALL + 5 + *reinterpret_cast<std::int32_t*>(site + 1) == OBITUARY)
    {
      Utils::Hook(OBIT_CALL, ObitCall_Hk, HOOK_CALL).install()->quick();
      Hooked = true;
      // The hook is in: say so, the way ScoreboardSort says its own. A run that stays silent
      // afterwards has to be able to tell "the hook never fired" from "the hook was never in".
      // The line printed here lands before the console exists (the component is built at the
      // engine's entry); Frame() says the same state again once the console is up.
      Logger::Print("iw4x32: matchsummary - obituary hook at {:#x} installed\n", OBIT_CALL);
    }
    else
    {
      Logger::Print("iw4x32: matchsummary - the obituary call at {:#x} holds other bytes ({} {} {} {}) - "
                    "the summary stays off this session\n", OBIT_CALL, site[0], site[1], site[2], site[3]);
    }

    Command::Add("iw4x32_deleteMatchSummary", DeleteRecords);

    // IW4x-32: a match opens when the client loads a level. The bare spawnBot bots of a short
    // live run never fight (docs-audit/bots-no-fight.md: no obituary anywhere in four minutes on
    // mp_rust), so a match that only opened on its first obituary never opened there at all and
    // the record stayed empty for a match the player did play. CL_InitCGame runs once per level
    // load, after the connect and before the first snapshot.
    Events::OnCGameInit([]
    {
      MatchSummary::OnMatchStart();
    });

    Events::OnCLDisconnected([]([[maybe_unused]] bool wasConnected)
    {
      if (Dirty)
      {
        SaveMatch("disconnect", true);
      }
    });

    Events::OnVMShutdown([]
    {
      if (Dirty)
      {
        SaveMatch("mapchange", true);
      }
    });

    Scheduler::Loop(Frame, Scheduler::Pipeline::MAIN, 1000ms);
  }

  void MatchSummary::Reset()
  {
    WeaponKills.clear();
    Beats.clear();
    BeatenBy.clear();
    Kills = 0;
    Deaths = 0;
    Headshots = 0;
    Streak = 0;
    BestStreak = 0;
    StartMs = 0;
    Dirty = false;
    HaveMatch = false;
  }

  std::string MatchSummary::ClientName(int clientNum)
  {
    char name[NAME_SIZE]{};
    if (clientNum < 0 || clientNum >= Game::MAX_CLIENTS)
    {
      return {};
    }
    if (Game::CL_GetClientName(0, clientNum, name, NAME_SIZE) <= 0)
    {
      return {};
    }
    return name;
  }

  void MatchSummary::OnMatchStart()
  {
    // The level-load routine that carries this event also runs for the main menu at startup
    // (Menus reloads its disk menus there). A match is a match on a server: only open one when
    // the client is connected - CA_CONNECTED and up, the same word Buttons::Connected() uses.
    // The menu at startup sits at CA_DISCONNECTED and opens nothing.
    if (Game::CL_GetLocalClientConnectionState(0) < Game::CA_CONNECTED)
    {
      return;
    }

    // A level loaded: the match under way is this one, from now on. Whatever the session held
    // before (a finished match said away, or nothing) is past; the counters start at zero and the
    // obituary hook fills in what the match holds. A match with no death in it stays a match the
    // player played - zeros on the record, and the record says so.
    Reset();

    StartMs = static_cast<long long>(Game::Sys_Milliseconds());
    SaidThisMatch = false; // this match gets to say its line
    HaveMatch = true;
    Dirty = true;

    const auto* mapDvar = Game::Dvar_FindVar("map");
    MapName = mapDvar != nullptr && mapDvar->current.string != nullptr ? mapDvar->current.string : "";

    if (const auto* cg = Game::CL_GetLocalClientGlobals(0))
    {
      MyClientNum = cg->clientNum;
    }
  }

  void MatchSummary::OnObituary(int localClientNum, const int* death, unsigned int weaponKey)
  {
    // The first obituary of the session says the door is live: a run that later stays
    // silent has then lost the line between here and the save, not here.
    static bool saidLive = false;
    if (!saidLive)
    {
      saidLive = true;
      Logger::Print("iw4x32: matchsummary - first obituary seen, recording\n");
    }

    auto* cg = Game::CL_GetLocalClientGlobals(localClientNum);
    if (cg == nullptr)
    {
      return;
    }

    if (MyClientNum < 0)
    {
      MyClientNum = cg->clientNum;
    }

    const long long now = static_cast<long long>(Game::Sys_Milliseconds());

    if (StartMs == 0)
    {
      StartMs = now;
      SaidThisMatch = false; // a new match gets to say its line again
      const auto* mapDvar = Game::Dvar_FindVar("map");
      MapName = mapDvar != nullptr && mapDvar->current.string != nullptr ? mapDvar->current.string : "";
    }
    else if (MapName.empty())
    {
      // The level load could not read the map name yet; the first death of the match can.
      const auto* mapDvar = Game::Dvar_FindVar("map");
      if (mapDvar != nullptr && mapDvar->current.string != nullptr)
      {
        MapName = mapDvar->current.string;
      }
    }

    HaveMatch = true;
    Dirty = true;

    const int victim = death[OBIT_VICTIM];
    const int killer = death[OBIT_KILLER];

    // The means of death: the weapon's own index below the game's limit, or the limit plus a
    // means of death past it (Gore's ladder, moved with the tables in this build).
    const bool headshot = weaponKey >= Weapon::WEAPON_LIMIT &&
                          weaponKey - Weapon::WEAPON_LIMIT == Game::MOD_HEAD_SHOT;

    if (victim == MyClientNum)
    {
      ++Deaths;
      Streak = 0;
      if (killer >= 0 && killer != MyClientNum)
      {
        ++BeatenBy[killer];
      }
      return;
    }

    if (killer == MyClientNum)
    {
      ++Kills;
      ++Streak;
      BestStreak = std::max(BestStreak, Streak);

      if (weaponKey < Weapon::WEAPON_LIMIT)
      {
        const char* name = Weapon::NameAt(static_cast<int>(weaponKey));
        if (name != nullptr && name[0] != '\0')
        {
          ++WeaponKills[name];
        }
      }
      if (headshot)
      {
        ++Headshots;
      }
      if (victim >= 0 && victim != MyClientNum)
      {
        ++Beats[victim];
      }
    }
  }

  void MatchSummary::Frame()
  {
    static long long lastSave = 0;
    static bool saidOff = false;
    static bool saidStatus = false;

    // IW4x-32: the hook's own word, once the console exists and the game has run for a while -
    // the constructor's line lands before the console system, so a run that stays silent has to
    // read the state off this one: whether the door went in and what the switch says. It says
    // what is true, not what was hoped: the hook state as recorded, the dvar as read.
    if (!saidStatus && Logger::IsConsoleReady() && Game::Sys_Milliseconds() > 10000)
    {
      saidStatus = true;
      Logger::Print("iw4x32: matchsummary - hook {} - cg_matchSummary is {}\n",
                    Hooked ? "installed" : "refused", Enabled.get<bool>() ? "1" : "0");
    }

    if (!Enabled.get<bool>())
    {
      // Off is off - but a run that asked for the summary and got silence has to be able
      // to tell "the switch never came on" from "the switch came on and nothing saved".
      // Once a session, only after the first minute of game, so a quiet menu is not nagged.
      if (!saidOff && Game::Sys_Milliseconds() > 60000)
      {
        saidOff = true;
        Logger::Print("iw4x32: matchsummary - cg_matchSummary is 0 - the summary stays off\n");
      }
      return;
    }

    if (!HaveMatch || !Dirty)
    {
      return;
    }

    const long long now = static_cast<long long>(Game::Sys_Milliseconds());
    if (lastSave != 0 && now - lastSave < SAVE_PERIOD_MS)
    {
      return;
    }

    lastSave = now;
    SaveMatch("interval", false); // a checkpoint: the match stays open
  }

  bool MatchSummary::WriteHistory(const std::vector<Match>& history, const Match& current)
  {
    // The file holds the last five matches, newest first: what this session has so far, then what
    // was already on disk, the oldest past five dropped.
    std::vector<Match> all;
    all.reserve(HISTORY_MATCHES);
    all.push_back(current);
    for (const auto& m : history)
    {
      if (static_cast<int>(all.size()) >= HISTORY_MATCHES)
      {
        break;
      }
      all.push_back(m);
    }

    std::string json = "{\"matches\":[";
    for (std::size_t i = 0; i < all.size(); ++i)
    {
      if (i != 0)
      {
        json += ',';
      }
      std::string one;
      MatchToJson(all[i], one);
      json += one;
    }
    json += "]}";

    // The engine's own write path, the folder made once (the same route MatchStats takes on the
    // server, under the player's homepath here).
    static std::string madeDir;
    if (madeDir != DIR && Game::fs_homepath && *Game::fs_homepath && (*Game::fs_homepath)->current.string)
    {
      std::error_code ec;
      std::filesystem::create_directories(std::filesystem::path((*Game::fs_homepath)->current.string) / DIR, ec);
      madeDir = DIR;
    }

    return Game::FS_WriteFile(HISTORY_NAME, DIR, json.data(), static_cast<int>(json.size()));
  }

  void MatchSummary::SaveMatch(const char* reason, bool final)
  {
    if (!Enabled.get<bool>() || !HaveMatch)
    {
      return; // off is off, and a match with no event in it has nothing to say
    }

    Match current;
    current.startMs = StartMs;
    current.endMs = static_cast<long long>(Game::Sys_Milliseconds());
    current.map = MapName;
    current.kills = Kills;
    current.deaths = Deaths;
    current.headshots = Headshots;
    current.bestStreak = BestStreak;

    // Favourite weapon first, then the rest by kills; a tie keeps the name order.
    for (const auto& [name, kills] : WeaponKills)
    {
      current.weapons.emplace_back(name, kills);
    }
    std::sort(current.weapons.begin(), current.weapons.end(), [](const auto& a, const auto& b)
    {
      return a.second != b.second ? a.second > b.second : a.first < b.first;
    });

    // Who you beat most and who beat you most, by client number now, by name on the way out.
    auto byName = [](const std::map<int, int>& counts)
    {
      std::vector<std::pair<std::string, int>> out;
      for (const auto& [num, count] : counts)
      {
        const std::string name = ClientName(num);
        if (!name.empty())
        {
          out.emplace_back(name, count);
        }
      }
      std::sort(out.begin(), out.end(), [](const auto& a, const auto& b)
      {
        return a.second != b.second ? a.second > b.second : a.first < b.first;
      });
      return out;
    };
    current.beats = byName(Beats);
    current.beatenBy = byName(BeatenBy);

    // What was already on disk, so the history keeps the matches before this session too.
    std::vector<Match> history;
    std::string text;
    if (ReadFile(text))
    {
      rapidjson::Document doc;
      doc.Parse(text.c_str());
      if (!doc.HasParseError() && doc.HasMember("matches") && doc["matches"].IsArray())
      {
        for (const auto& v : doc["matches"].GetArray())
        {
          Match m;
          MatchFromJson(v, m);
          history.push_back(std::move(m));
          if (static_cast<int>(history.size()) >= HISTORY_MATCHES)
          {
            break;
          }
        }
      }
    }

    const bool wrote = WriteHistory(history, current);

    if (wrote)
    {
      // The first save of a match says so out loud; the ones after it (the periodic rewrite, a
      // disconnect after one) keep the file true without printing the same line again.
      if (!SaidThisMatch)
      {
        SaidThisMatch = true;
        Logger::Print("iw4x32: IW4X32_SUMMARY;saved;kills={};deaths={};reason={}\n", Kills, Deaths, reason);
      }
      Dirty = false;
      if (final)
      {
        // The match is over: the numbers go into the history as a finished match and the next
        // one starts from nothing.
        HaveMatch = false;
        Reset();
      }
    }
    else
    {
      // Name the road it took: the homepath the engine would have written under, and the
      // last error the C library kept, so a failed save says why instead of only that.
      const char* home = (Game::fs_homepath && *Game::fs_homepath && (*Game::fs_homepath)->current.string)
                           ? (*Game::fs_homepath)->current.string
                           : "(no homepath)";
      Logger::PrintError(Game::CON_CHANNEL_ERROR,
                         "iw4x32: matchsummary - cannot write {}/{} under {} (errno {}) - the summary "
                         "stays unsaved\n", DIR, HISTORY_NAME, home, errno);
    }
  }

  void MatchSummary::DeleteRecords()
  {
    const std::string path = std::format("{}/{}", DIR, HISTORY_NAME);
    Game::FS_Remove(const_cast<char*>(path.c_str()));

    // The engine's remove does not say much; the file being gone is the proof.
    char* buffer = nullptr;
    const bool gone = Game::FS_ReadFile(path.c_str(), &buffer) < 0;
    if (buffer != nullptr)
    {
      Game::FS_FreeFile(buffer);
    }

    Reset();
    Logger::Print("iw4x32: IW4X32_SUMMARY;deleted;{}\n", gone ? "file removed" : "still there");
  }
}