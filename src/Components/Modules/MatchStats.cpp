#include "MatchStats.hpp"

#include <algorithm>
#include <filesystem>
#include <sstream>

#include <version.hpp>

#include "Dedicated.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "FileSystem.hpp"
#include "Logger.hpp"
#include "Scheduler.hpp"

namespace Components
{
  // IW4x-32: the rows check_match_stats.py reads out of the built DLL. Row 1 names the
  // table; rows 2 and 3 are the dvar specs RegisterDvars parses back before registering;
  // row 4 is the record's identity line. A dvar default flipped here fails the check
  // instead of a server operator's evening.
  const char* const MatchStats::MATCHSTATS_SPECS[5] = {
      "IW4X32-MATCHSTATS1",
      "iw4x32_matchstats 0 1 0 archived",
      "iw4x32_matchstats_dir matchstats/ archived",
      "match_record iw4x32-matchstats/1 events games-log-stream",
  };

  // The JSON record as a flat "<section>:<key>" table, in the order BuildJson emits the
  // fields. matchstats_core.py carries the same table; check_match_stats.py compares the
  // two and refuses a drift, so the DLL's writer and the page generator always agree.
  const char* const MatchStats::MATCHSTATS_KEYS[57] = {
      "record:schema", "record:generated_by", "record:map", "record:gametype", "record:hostname",
      "record:started_unix_ms", "record:ended_unix_ms", "record:duration_sec", "record:complete",
      "record:end_reason", "record:source", "record:players",
      "player:guid", "player:client_num", "player:name", "player:team", "player:kills",
      "player:deaths", "player:headshots", "player:melee_kills", "player:longest_killstreak",
      "player:current_killstreak", "player:damage", "player:weapons", "player:lives",
      "weapon:kills", "weapon:headshots", "weapon:damage", "weapon:hits",
      "life:life", "life:started_offset_ms", "life:ended_offset_ms", "life:ended",
      "life:kills", "life:damage_taken", "life:death",
      "kill:offset_ms", "kill:victim_num", "kill:victim", "kill:weapon", "kill:mod",
      "kill:hitloc", "kill:damage",
      "hit:offset_ms", "hit:from_num", "hit:from", "hit:weapon", "hit:mod", "hit:hitloc",
      "hit:damage",
      "death:offset_ms", "death:by_num", "death:by", "death:weapon", "death:mod",
      "death:hitloc", "death:damage",
  };

  std::array<MatchStats::Player, Game::MAX_CLIENTS> MatchStats::Players;
  std::string MatchStats::GeneratedBy;

  std::int64_t MatchStats::StartMonoMs = 0;
  std::int64_t MatchStats::LastMonoMs = 0;
  long long MatchStats::StartUnixMs = 0;
  bool MatchStats::HaveEvents = false;
  bool MatchStats::Intermission = false;
  std::int64_t MatchStats::NextFlushMs = 0;
  std::string MatchStats::OpenFileName;

  namespace
  {
    // One trampoline per detoured engine function; the raw types live in the class.
    MatchStats::RawScrNotify_t* ScrNotify_Trampoline = nullptr;

    Dvar::Var MatchstatsDvar;
    Dvar::Var MatchstatsDirDvar;
    bool DvarsRegistered = false; // the detours run before OnDvarInit; until then they only forward

    // The engine's time in milliseconds. Monotonic within a session, which is all an
    // offset since match start needs.
    inline std::int64_t NowMs()
    {
      return static_cast<std::int64_t>(Game::Sys_Milliseconds());
    }

    inline bool ValidNum(const int num)
    {
      return num >= 0 && num < static_cast<int>(Game::MAX_CLIENTS);
    }

    // Split a "<Type>;a;b;..." line into fields. Returns the type letter, or 0 when the
    // line does not have exactly the count of semicolon fields the stock scripts write -
    // a K; line with a name that contains ';' is refused, never guessed at.
    char SplitFixed(const char* line, char type, std::vector<std::string_view>& fields, int want)
    {
      if (line[0] != type || line[1] != ';')
      {
        return 0;
      }

      fields.clear();
      std::string_view text(line + 2);
      std::size_t start = 0;
      while (true)
      {
        const auto at = text.find(';', start);
        if (at == std::string_view::npos)
        {
          fields.emplace_back(text.substr(start));
          break;
        }
        fields.emplace_back(text.substr(start, at - start));
        start = at + 1;
      }
      return fields.size() == static_cast<std::size_t>(want) ? type : 0;
    }

    bool ParseInt(const std::string_view text, int& out)
    {
      if (text.empty() || text.size() > 11)
      {
        return false;
      }
      std::size_t i = (text.front() == '-') ? 1 : 0;
      if (i >= text.size())
      {
        return false;
      }
      int value = 0;
      for (; i < text.size(); ++i)
      {
        if (text[i] < '0' || text[i] > '9')
        {
          return false;
        }
        value = value * 10 + (text[i] - '0');
      }
      out = (text.front() == '-') ? -value : value;
      return true;
    }

    long long UnixMsNow()
    {
      // Wall clock at match boundaries; a coarse stamp is enough for a filename and a date.
      FILETIME ft{};
      GetSystemTimeAsFileTime(&ft);
      const ULARGE_INTEGER ull{ft.dwLowDateTime, ft.dwHighDateTime};
      // 100ns ticks between 1601-01-01 and 1970-01-01.
      return static_cast<long long>((ull.QuadPart - 116444736000000000ULL) / 10000ULL);
    }
  }

  const char* const kSchemaId = "iw4x32-matchstats/1";

  MatchStats::MatchStats()
  {
    // The dvars exist everywhere, so an archived config copied from a server loads without
    // a word; iw4x32_matchstats defaults to 0.
    Events::OnDvarInit(RegisterDvars);

    // Everything below patches the engine, so it goes in on a dedicated server only. A
    // player's client gets no detour, no per-line formatting and no file: recording is a
    // server feature and on a client it would cost something for nothing.
    //
    if (!Dedicated::IsEnabled())
    {
      return;
    }

    // A map change ends the VM: whatever match was open is written (if it was not written
    // complete already) and forgotten.
    Events::OnVMShutdown(OnVMSwitch);

    // A dedicated server has no client frame; the SERVER pipeline is the per-frame tick.
    Scheduler::Loop(Frame, Scheduler::Pipeline::SERVER);

    // Game-log lines: a listener on Logger's G_LogPrintf hook (see OnGameLogLine). Notifies: a
    // detour of the engine's Scr_NotifyId entry through a trampoline, so its stock behaviour is
    // preserved exactly.
    Logger::AddGameLogListener(&OnGameLogLine);
    ScrNotify_Trampoline = Utils::Hook::Detour<RawScrNotify_t>(
        SCR_NOTIFY_ID, SCR_NOTIFY_ID_PROLOGUE, &Scr_Notify_Hk);
  }

  void MatchStats::RegisterDvars()
  {
    // Parse the spec rows back: the dvars that go live must say exactly what
    // MATCHSTATS_SPECS and the check both read. A disagreement is a bug, not a config.
    //
    const auto parse = [](const char* row, std::string& name, int& min, int& max, int& def)
    {
      std::istringstream in(row);
      std::string tail;
      return static_cast<bool>(in >> name >> min >> max >> def) && (in >> tail) && !in.good();
    };

    std::string name, tail;
    int min = 0, max = 0, def = 0;
    if (!parse(MATCHSTATS_SPECS[1], name, min, max, def) || name != "iw4x32_matchstats"
        || min != 0 || max != 1 || def != 0)
    {
      Logger::Print("[MatchStats] spec row 1 disagrees with the dvar - recording stays off\n");
      return;
    }

    MatchstatsDvar = Dvar::Register<int>(name.c_str(), def, min, max, Game::DVAR_ARCHIVE,
      "Record every match on this server into a JSON file under iw4x32_matchstats_dir "
      "(dedicated only; see iw4x32/tools/matchstats_html.py for the stats page)");

    name.clear();
    std::istringstream dir(MATCHSTATS_SPECS[2]);
    std::string dirName, dirDefault;
    if (!(dir >> dirName >> dirDefault) || dirName != "iw4x32_matchstats_dir" || dirDefault.empty())
    {
      Logger::Print("[MatchStats] spec row 2 is not a dir row - recording stays off\n");
      MatchstatsDvar = Dvar::Var();
      return;
    }
    MatchstatsDirDvar = Dvar::Register<const char*>(dirName.c_str(), dirDefault.c_str(),
      Game::DVAR_ARCHIVE,
      "Folder (under the server homepath) match records are written to");

    GeneratedBy = IW4X32_VERSION_STR;
    DvarsRegistered = true;
  }

  bool MatchStats::Active()
  {
    return DvarsRegistered && Dedicated::IsEnabled() && MatchstatsDvar.get<int>() != 0;
  }

  // Logger's G_LogPrintf hook hands every game-log line here, formatted and before its timestamp -
  // the text the old detour formatted itself. The log file and every other listener are untouched.
  //
  void MatchStats::OnGameLogLine(const char* line)
  {
    if (Active())
    {
      char copy[LINE_BYTES]{}; // Observe trims the trailing newline in place: never Logger's buffer
      strncpy_s(copy, line, _TRUNCATE);
      Observe(copy, NowMs());
    }
  }

  void MatchStats::Scr_Notify_Hk(const int entnum, const Game::scr_string_t stringValue,
                                 const unsigned int paramcount)
  {
    // The GSC ends a match with level notify("game_ended") before the post-match screen.
    // Resolving one short string at a notify rate (tens a second at the very most) is free,
    // and Active() skips it entirely while recording is off.
    //
    if (Active())
    {
      const char* name = Game::SL_ConvertToString(stringValue);
      if (name && strcmp(name, "game_ended") == 0)
      {
        if (!Intermission && HaveEvents)
        {
          Intermission = true;
          Flush("game_ended", true, NowMs());
        }
      }
    }

    if (ScrNotify_Trampoline)
    {
      ScrNotify_Trampoline(entnum, stringValue, paramcount);
    }
  }

  void MatchStats::Observe(char* line, const std::int64_t nowMs)
  {
    // The log lines can end in the newline GSC passes with them.
    std::size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
    {
      line[len - 1] = '\0';
      --len;
    }
    if (len == 0)
    {
      return;
    }

    switch (line[0])
    {
      case 'K':
      case 'D':
      {
        EventLine e;
        if (!ParseEventLine(line, e))
        {
          return;
        }
        if (e.isKill)
        {
          OnKill(e, nowMs);
        }
        else
        {
          OnHit(e, nowMs);
        }
        return;
      }
      case 'J':
      {
        if (line[1] == 'T' && line[2] == ';')
        {
          OnJoinTeam(line, nowMs);
        }
        return;
      }
      default:
      {
        // The native map-end lines. The primary end signal is the "game_ended" level
        // notify; this covers a host that quits straight from the scoreboard, where the
        // file must still exist with the right end_reason.
        if (strncmp(line, "ExitLevel", 9) == 0 || strncmp(line, "ShutdownGame", 12) == 0)
        {
          if (HaveEvents && !Intermission)
          {
            Flush("map_change", false, nowMs);
          }
        }
        return;
      }
    }
  }

  bool MatchStats::ParseEventLine(const char* line, EventLine& out)
  {
    std::vector<std::string_view> fields;
    if (!SplitFixed(line, line[0], fields, 12)) // K;/D; + 12 further fields
    {
      return false;
    }

    out = EventLine{};
    out.isKill = line[0] == 'K';
    out.victimGuid = std::string(fields[0]);
    if (!ParseInt(fields[1], out.victimNum) || !ValidNum(out.victimNum))
    {
      return false;
    }
    out.victimTeam = std::string(fields[2]);
    out.victimName = std::string(fields[3]);
    out.attackerGuid = std::string(fields[4]);
    if (!ParseInt(fields[5], out.attackerNum))
    {
      return false;
    }
    out.attackerTeam = std::string(fields[6]);
    out.attackerName = std::string(fields[7]);
    out.weapon = std::string(fields[8]);
    if (!ParseInt(fields[9], out.damage))
    {
      return false;
    }
    out.mod = std::string(fields[10]);
    out.hitLoc = std::string(fields[11]);
    return true;
  }

  void MatchStats::OnJoinTeam(const char* line, const std::int64_t nowMs)
  {
    // "JT;<guid>;<clientNum>;<team>;<name>" - four fields behind the "JT;" prefix.
    std::vector<std::string_view> fields;
    if (!SplitFixed(line + 1, 'T', fields, 4))
    {
      return; // not a JT; line
    }
    int num = -1;
    if (!ParseInt(fields[1], num) || !ValidNum(num))
    {
      return;
    }
    PlayerFor(std::string(fields[0]), num, std::string(fields[3]), std::string(fields[2]));
    if (!HaveEvents)
    {
      StartMonoMs = nowMs;
      StartUnixMs = UnixMsNow();
    }
    HaveEvents = true;
    LastMonoMs = nowMs;
  }

  MatchStats::Player& MatchStats::PlayerFor(const std::string& guid, const int num,
                                            const std::string& name, const std::string& team)
  {
    auto& p = Players[num];
    if (!p.used)
    {
      p.used = true;
      p.clientNum = num;
      p.lives.push_back(Life{});
      p.lives[0].startedOffsetMs = 0;
    }
    if (!guid.empty())
    {
      p.guid = guid;
    }
    if (!name.empty())
    {
      p.name = name;
    }
    if (!team.empty() && team != "world" && team != "none")
    {
      p.team = team;
    }
    return p;
  }

  void MatchStats::OpenLife(Player& p, const std::int64_t nowMs)
  {
    if (!p.lives.empty() && !p.lives.back().ended)
    {
      p.lives.back().ended = true;
      p.lives.back().endedOffsetMs = Offset(nowMs);
    }
    Life life{};
    life.index = static_cast<int>(p.lives.size());
    life.startedOffsetMs = Offset(nowMs);
    p.lives.push_back(std::move(life));
  }

  MatchStats::WeaponRow& MatchStats::WeaponFor(Player& p, const std::string& name)
  {
    for (auto& w : p.weapons)
    {
      if (w.name == name)
      {
        return w;
      }
    }
    // Keep the vector sorted so the JSON needs no sort pass and the checker sees one order.
    const auto at = std::find_if(p.weapons.begin(), p.weapons.end(),
                                 [&](const WeaponRow& w) { return w.name > name; });
    return *p.weapons.insert(at, WeaponRow{name, 0, 0, 0, 0});
  }

  long long MatchStats::Offset(const std::int64_t nowMs)
  {
    return static_cast<long long>(nowMs - StartMonoMs);
  }

  void MatchStats::OnHit(const EventLine& e, const std::int64_t nowMs)
  {
    if (!HaveEvents)
    {
      StartMonoMs = nowMs;
      StartUnixMs = UnixMsNow();
    }
    HaveEvents = true;
    LastMonoMs = nowMs;

    auto& victim = PlayerFor(e.victimGuid, e.victimNum, e.victimName, e.victimTeam);
    const bool world = e.attackerNum < 0 || e.attackerTeam == "world" || e.attackerTeam == "none";
    if (!world && ValidNum(e.attackerNum))
    {
      auto& attacker = PlayerFor(e.attackerGuid, e.attackerNum, e.attackerName, e.attackerTeam);
      attacker.damage += e.damage;
      auto& w = WeaponFor(attacker, e.weapon);
      w.damage += e.damage;
      w.hits += 1;
    }

    victim.lives.back().damageTaken.push_back(HitRef{
        Offset(nowMs), e.attackerNum, e.attackerName, e.weapon, e.mod, e.hitLoc, e.damage});
  }

  void MatchStats::OnKill(const EventLine& e, const std::int64_t nowMs)
  {
    if (!HaveEvents)
    {
      StartMonoMs = nowMs;
      StartUnixMs = UnixMsNow();
    }
    HaveEvents = true;
    LastMonoMs = nowMs;

    auto& victim = PlayerFor(e.victimGuid, e.victimNum, e.victimName, e.victimTeam);
    const bool world = e.attackerNum < 0 || e.attackerTeam == "world" || e.attackerTeam == "none";

    KillRef death{Offset(nowMs), e.attackerNum, e.attackerName, e.weapon, e.mod, e.hitLoc,
                  e.damage};

    victim.deaths += 1;
    victim.currentKillstreak = 0;
    // The death closes the life it ends - the entry belongs to that life - and opens the
    // next one, same as matchstats_core.py.
    OpenLife(victim, nowMs);
    victim.lives[victim.lives.size() - 2].death = death;
    victim.lives[victim.lives.size() - 2].hasDeath = true;

    if (!world && ValidNum(e.attackerNum))
    {
      auto& attacker = PlayerFor(e.attackerGuid, e.attackerNum, e.attackerName, e.attackerTeam);
      attacker.kills += 1;
      attacker.currentKillstreak += 1;
      attacker.longestKillstreak = std::max(attacker.longestKillstreak, attacker.currentKillstreak);
      const bool headshot = e.mod == "MOD_HEAD_SHOT" || e.hitLoc == "head" || e.hitLoc == "helmet";
      if (headshot)
      {
        attacker.headshots += 1;
      }
      if (e.mod == "MOD_MELEE")
      {
        attacker.meleeKills += 1;
      }
      auto& w = WeaponFor(attacker, e.weapon);
      w.kills += 1;
      if (headshot)
      {
        w.headshots += 1;
      }
      attacker.lives.back().kills.push_back(
          KillRef{Offset(nowMs), e.victimNum, e.victimName, e.weapon, e.mod, e.hitLoc, e.damage});
    }
  }

  void MatchStats::JsonEscape(const std::string& text, std::string& out)
  {
    out.push_back('"');
    for (const char c : text)
    {
      switch (c)
      {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
          if (static_cast<unsigned char>(c) < 0x20)
          {
            char buf[8];
            _snprintf_s(buf, sizeof(buf), _TRUNCATE, "\\u%04x", static_cast<unsigned char>(c));
            out += buf;
          }
          else
          {
            out.push_back(c);
          }
      }
    }
    out.push_back('"');
  }

  void MatchStats::BuildJson(const char* reason, const bool complete, const std::int64_t endNowMs,
                             std::string& out)
  {
    out.clear();
    out.reserve(64 * 1024);

    std::string esc;
    const char* mapName = (*Game::sv_mapname)->current.string;
    const char* gameType = (*Game::sv_gametype)->current.string;
    const char* host = (*Game::sv_hostname)->current.string;

    out += "{\"schema\":\"";
    out += kSchemaId;
    out += "\",\"generated_by\":";
    JsonEscape(GeneratedBy, out);
    out += ",\"map\":";
    JsonEscape(mapName, out);
    out += ",\"gametype\":";
    JsonEscape(gameType, out);
    out += ",\"hostname\":";
    JsonEscape(host, out);
    out += ",\"started_unix_ms\":" + std::to_string(StartUnixMs);
    out += ",\"ended_unix_ms\":" + std::to_string(UnixMsNow());
    out += ",\"duration_sec\":" + std::to_string((endNowMs - StartMonoMs) / 1000);
    out += ",\"complete\":";
    out += complete ? "true" : "false";
    out += ",\"end_reason\":";
    JsonEscape(reason, out);
    out += ",\"source\":\"games-log-stream\",\"players\":[";

    bool firstPlayer = true;
    const auto endOffset = Offset(endNowMs);
    for (auto& p : Players)
    {
      if (!p.used)
      {
        continue;
      }
      if (!firstPlayer)
      {
        out += ",";
      }
      firstPlayer = false;

      if (!p.lives.empty() && !p.lives.back().ended)
      {
        p.lives.back().endedOffsetMs = endOffset;
      }

      out += "{\"guid\":";
      JsonEscape(p.guid, out);
      out += ",\"client_num\":" + std::to_string(p.clientNum);
      out += ",\"name\":";
      JsonEscape(p.name, out);
      out += ",\"team\":";
      JsonEscape(p.team, out);
      out += ",\"kills\":" + std::to_string(p.kills);
      out += ",\"deaths\":" + std::to_string(p.deaths);
      out += ",\"headshots\":" + std::to_string(p.headshots);
      out += ",\"melee_kills\":" + std::to_string(p.meleeKills);
      out += ",\"longest_killstreak\":" + std::to_string(p.longestKillstreak);
      out += ",\"current_killstreak\":" + std::to_string(p.currentKillstreak);
      out += ",\"damage\":" + std::to_string(p.damage);
      out += ",\"weapons\":{";
      for (std::size_t i = 0; i < p.weapons.size(); ++i)
      {
        const auto& w = p.weapons[i];
        if (i)
        {
          out += ",";
        }
        JsonEscape(w.name, out);
        out += ":{\"kills\":" + std::to_string(w.kills);
        out += ",\"headshots\":" + std::to_string(w.headshots);
        out += ",\"damage\":" + std::to_string(w.damage);
        out += ",\"hits\":" + std::to_string(w.hits) + "}";
      }
      out += "},\"lives\":[";
      for (std::size_t i = 0; i < p.lives.size(); ++i)
      {
        const auto& life = p.lives[i];
        if (i)
        {
          out += ",";
        }
        out += "{\"life\":" + std::to_string(life.index);
        out += ",\"started_offset_ms\":" + std::to_string(life.startedOffsetMs);
        out += ",\"ended_offset_ms\":" + std::to_string(life.endedOffsetMs);
        out += ",\"ended\":";
        out += life.ended ? "true" : "false";
        out += ",\"kills\":[";
        for (std::size_t k = 0; k < life.kills.size(); ++k)
        {
          const auto& e = life.kills[k];
          if (k)
          {
            out += ",";
          }
          out += "{\"offset_ms\":" + std::to_string(e.offsetMs);
          out += ",\"victim_num\":" + std::to_string(e.otherNum);
          out += ",\"victim\":";
          JsonEscape(e.other, out);
          out += ",\"weapon\":";
          JsonEscape(e.weapon, out);
          out += ",\"mod\":";
          JsonEscape(e.mod, out);
          out += ",\"hitloc\":";
          JsonEscape(e.hitLoc, out);
          out += ",\"damage\":" + std::to_string(e.damage) + "}";
        }
        out += "],\"damage_taken\":[";
        for (std::size_t k = 0; k < life.damageTaken.size(); ++k)
        {
          const auto& e = life.damageTaken[k];
          if (k)
          {
            out += ",";
          }
          out += "{\"offset_ms\":" + std::to_string(e.offsetMs);
          out += ",\"from_num\":" + std::to_string(e.fromNum);
          out += ",\"from\":";
          JsonEscape(e.from, out);
          out += ",\"weapon\":";
          JsonEscape(e.weapon, out);
          out += ",\"mod\":";
          JsonEscape(e.mod, out);
          out += ",\"hitloc\":";
          JsonEscape(e.hitLoc, out);
          out += ",\"damage\":" + std::to_string(e.damage) + "}";
        }
        out += "],\"death\":";
        if (life.hasDeath)
        {
          const auto& d = life.death;
          out += "{\"offset_ms\":" + std::to_string(d.offsetMs);
          out += ",\"by_num\":" + std::to_string(d.otherNum);
          out += ",\"by\":";
          JsonEscape(d.other, out);
          out += ",\"weapon\":";
          JsonEscape(d.weapon, out);
          out += ",\"mod\":";
          JsonEscape(d.mod, out);
          out += ",\"hitloc\":";
          JsonEscape(d.hitLoc, out);
          out += ",\"damage\":" + std::to_string(d.damage) + "}";
        }
        else
        {
          out += "null";
        }
        out += "}";
      }
      out += "]}";
    }
    out += "]}";
  }

  bool MatchStats::Flush(const char* reason, const bool complete, const std::int64_t nowMs)
  {
    if (!HaveEvents)
    {
      return false;
    }

    std::string json;
    BuildJson(reason, complete, nowMs, json);

    if (OpenFileName.empty())
    {
      SYSTEMTIME st{};
      GetLocalTime(&st);
      char stamp[32];
      _snprintf_s(stamp, sizeof(stamp), _TRUNCATE, "%04d%02d%02d-%02d%02d%02d", st.wYear, st.wMonth,
                  st.wDay, st.wHour, st.wMinute, st.wSecond);
      OpenFileName = std::string(stamp) + ".json";
    }

    auto dir = MatchstatsDirDvar.get<std::string>();
    if (dir.empty())
    {
      dir = "matchstats";
    }
    // FS_WriteFile wants the folder without a trailing separator.
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\'))
    {
      dir.pop_back();
    }

    // The engine's own write path is "fopen(fs_homepath + "/" + folder + "/" + name, "wb")"
    // (0x140277300 -> 0x140274f50 -> 0x1401f6ae0 in the pinned image: build the path, open,
    // write, close) - it does NOT make the folder, so a server that never had one would
    // record nothing and never say why. Make it once per folder name; a folder that cannot
    // be made is still reported by the failed write below rather than swallowed here.
    static std::string MadeDir;
    if (MadeDir != dir)
    {
      MadeDir = dir;
      if (Game::fs_homepath && *Game::fs_homepath && (*Game::fs_homepath)->current.string)
      {
        std::error_code ec;
        std::filesystem::create_directories(
            std::filesystem::path((*Game::fs_homepath)->current.string) / dir, ec);
      }
    }

    const bool wrote = Game::FS_WriteFile(OpenFileName.c_str(), dir.c_str(), json.data(),
                                          static_cast<int>(json.size()));

    // Once per failure streak, not once per match: an operator who never hears about it is
    // an operator with no records and no idea.
    static bool WarnedWrite = false;
    if (!wrote && !WarnedWrite)
    {
      WarnedWrite = true;
      Logger::PrintError(Game::CON_CHANNEL_ERROR,
                         "[MatchStats] cannot write {}/{} - check that folder under the "
                         "server homepath\n", dir, OpenFileName);
    }
    else if (wrote)
    {
      WarnedWrite = false;
    }
    NextFlushMs = nowMs + FLUSH_PERIOD_MS;
    return wrote;
  }

  void MatchStats::ResetMatch()
  {
    for (auto& p : Players)
    {
      p = Player{};
    }
    StartMonoMs = 0;
    LastMonoMs = 0;
    StartUnixMs = 0;
    HaveEvents = false;
    Intermission = false;
    NextFlushMs = 0;
    OpenFileName.clear();
  }

  void MatchStats::OnVMSwitch()
  {
    // The map is turning. A match that never saw "game_ended" is still worth its file;
    // one that was written complete is already in the folder and must not be reopened.
    if (HaveEvents && !Intermission)
    {
      Flush("map_change", false, NowMs());
    }
    ResetMatch();
  }

  void MatchStats::Frame()
  {
    if (!Active() || !HaveEvents || !Intermission)
    {
      return;
    }
    // Keep the intermission file current until the map turns: a crash mid-intermission or
    // a page open in a browser should never lose the match that just ended.
    const auto now = NowMs();
    if (now >= NextFlushMs)
    {
      Flush("game_ended", true, now);
    }
  }
}
