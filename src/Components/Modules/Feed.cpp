#include "Feed.hpp"
#include "DensityLayout.hpp"
#include "Command.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"

namespace Components
{
  namespace
  {
    // How long a printed line counts as still being on screen. The engine keeps a feed line for its
    // own length of time and there is no dvar for it anywhere in the pinned image - the only
    // obituary-adjacent one is hud_deathQuoteFadeTime, which is the voice line, not the line - so
    // this is our reading of it: long enough that a cap of R really holds for a look, short enough
    // that a full feed refreshes instead of sitting there. It is a knob, and killfeedstat prints the
    // lines a level made per second, so a run that finds the reading wrong can see it.
    //
    constexpr int LINE_AGE_MS = 8000;
    constexpr int LINE_AGE_MIN_MS = 1000;
    constexpr int LINE_AGE_MAX_MS = 30000;

    // The window is a knob too, with the policy's own default underneath it; the dvar only widens or
    // shortens it, and 0 means "as long as the cap's lines can still be up".
    //
    constexpr int WINDOW_MIN_MS = 0;
    constexpr int WINDOW_MAX_MS = 60000;

    // What one level will print about what it kept out. The harness reads the last few hundred
    // kilobytes of the client's console, so a log that runs the whole match pushes the client's own
    // lines out of what a run judges - the trap Wide.cpp records, and the same answer: print the
    // first few hundred, then say once that the rest stopped.
    //
    constexpr int LOG_BUDGET = 200;

    DensityLayout::FeedPolicy g_policy;

    // Per level: what came to the door, what went through, and the clock of the last notice. The
    // level restart memsets the client globals, so the clock going backwards is the new level.
    //
    int g_notices;
    int g_printed;
    int g_logged;
    int g_lastClock;
    int g_firstNoticeTime;
    bool g_logRanDry;

    // Whether the door is on at all, for killfeedstat to admit.
    //
    bool g_hooked;

    // Names belong to people, so what the log and the stat print is this: enough of the key to tell
    // one pair from another, and nothing a player has to be sorry for later. Same reasoning as
    // ForceUAV's compassstat, which prints no position and no name either.
    //
    [[nodiscard]] std::uint32_t PairId(const DensityLayout::FeedKey& key)
    {
      const auto mixed = (key.attacker * 31U) ^ key.victim;
      return static_cast<std::uint32_t>(mixed >> 32U) ^ static_cast<std::uint32_t>(mixed);
    }

    void StartLevel()
    {
      g_policy.Reset();
      g_notices = 0;
      g_printed = 0;
      g_logged = 0;
      g_logRanDry = false;
      g_firstNoticeTime = 0;
    }
  }

  Dvar::Var Feed::Max;
  Dvar::Var Feed::Window;
  Dvar::Var Feed::LineAge;
  Dvar::Var Feed::Log;

  Feed::NoticePrint Feed::m_noticePrint;

  void Feed::InstallNoticeHook()
  {
    std::uint8_t site[sizeof(NOTICE_PRINT_STOCK)]{};
    std::memcpy(site, reinterpret_cast<const void*>(NOTICE_PRINT), sizeof(site));

    if (std::memcmp(site, NOTICE_PRINT_STOCK, sizeof(site)) != 0)
    {
      // Not the image this was read out of. A kill feed is not a reason to refuse to start a game -
      // that is what IW4x32X64's table check is for, and it is right there because half a slot table
      // corrupts memory. Here the fallback is the stock feed, whole and untouched, said out loud
      // once so a run can tell "the player set nothing" from "the door was never put on".
      //
      Logger::Print("feed: the notice printer at {:#x} holds {:02x} {:02x} {:02x} {:02x} {:02x}, not the "
                    "pinned bytes; the kill feed stays stock\n",
                    NOTICE_PRINT, site[0], site[1], site[2], site[3], site[4]);
      return;
    }

    m_noticePrint = Utils::Hook::Detour(NOTICE_PRINT, sizeof(site), &Feed::ObituaryPrint_Hk);
    g_hooked = m_noticePrint != nullptr;
  }

  void Feed::ObituaryPrint_Hk(const int localClientNum, const char* attacker, const std::uint8_t attackerColor,
    const char* victim, const std::uint8_t victimColor, const std::uint64_t mark, const float attackerTint,
    const float victimTint, const std::uint8_t flags)
  {
    // Off is off, and off is one read of a dvar that does not exist yet: an unregistered Var reads
    // as 0, which is the stock feed, so a frame before dvar init behaves exactly like a build without
    // this file in it.
    //
    const int maxRows = Max.get<int>();

    if (maxRows == 0 || localClientNum != 0)
    {
      m_noticePrint(localClientNum, attacker, attackerColor, victim, victimColor, mark, attackerTint,
        victimTint, flags);
      return;
    }

    const auto* cg = Game::CL_GetLocalClientGlobals(localClientNum);
    const int now = cg != nullptr ? cg->time : 0;

    if (now < g_lastClock)
    {
      StartLevel();
    }

    g_lastClock = now;
    g_policy.Configure(maxRows, Window.get<int>(), LineAge.get<int>());

    const auto key = DensityLayout::MakeKey(attacker, victim, mark);
    const auto decision = g_policy.Offer(key, now);

    ++g_notices;

    if (g_firstNoticeTime == 0)
    {
      g_firstNoticeTime = now;
    }

    if (decision.print)
    {
      ++g_printed;

      m_noticePrint(localClientNum, attacker, attackerColor, victim, victimColor, mark, attackerTint,
        victimTint, flags);
      return;
    }

    if (!Log.get<bool>())
    {
      return;
    }

    if (g_logged >= LOG_BUDGET)
    {
      if (!g_logRanDry)
      {
        g_logRanDry = true;
        Logger::Print("feed: {} lines kept out this level and the log stops here (iw4x32_killfeed_log)\n",
          g_policy.Collapsed() + g_policy.Crowded());
      }

      return;
    }

    ++g_logged;

    // decision.count says which rule kept it out: a run of 2 or more is the line already on top,
    // and 0 is a line the cap has no room for.
    //
    if (decision.count > 1)
    {
      Logger::Print("feed: kept out a repeat of pair {:#08x} - the line on top now carries {} kills\n",
        PairId(key), decision.count);
      return;
    }

    Logger::Print("feed: kept out pair {:#08x}, {} lines is the cap (iw4x32_killfeed_max {})\n",
      PairId(key), g_policy.Held(), maxRows);
  }

  void Feed::RegisterDvars()
  {
    Max = Dvar::Register<int>("iw4x32_killfeed_max", 0, 0, DensityLayout::FeedPolicy::MAX_ROWS, Game::DVAR_NONE,
      "Lines the kill feed may be made of at one moment; 0 (the default) is the stock feed, "
      "uncapped and uncounted");

    Window = Dvar::Register<int>("iw4x32_killfeed_window", 0, WINDOW_MIN_MS, WINDOW_MAX_MS, Game::DVAR_NONE,
      "How long a kill stays the same repeat, in ms; 0 = as long as the capped lines can still be "
      "on screen");

    LineAge = Dvar::Register<int>("iw4x32_killfeed_age", LINE_AGE_MS, LINE_AGE_MIN_MS, LINE_AGE_MAX_MS,
      Game::DVAR_NONE, "How long a line already printed counts as still on screen, in ms");

    Log = Dvar::Register<bool>("iw4x32_killfeed_log", false, Game::DVAR_NONE,
      "Print what the feed kept out (no names, the pair's id); the first 200 lines of one level");
  }

  void Feed::PrintFeed()
  {
    const int maxRows = Max.get<int>();
    const int held = g_policy.Held();
    const int collapsed = g_policy.Collapsed();
    const int crowded = g_policy.Crowded();
    Logger::Print("killfeedstat: door {} - {} notices this level, {} printed, {} kept out "
                  "({} repeats of the line on top, {} with no room), {} lines held\n",
      g_hooked ? "on" : "OFF (the notice printer was not the pinned bytes)",
      g_notices, g_printed, collapsed + crowded, collapsed, crowded, held);

    Logger::Print("killfeedstat: iw4x32_killfeed_max {} (0 = stock, up to {}), window {} ms (0 = max x age), "
                  "age {} ms, log {}\n",
      maxRows, DensityLayout::FeedPolicy::MAX_ROWS, Window.get<int>(), LineAge.get<int>(),
      Log.get<bool>() ? "on" : "off");

    // What the cap is really doing, in the one number that says whether the age reading is right:
    // printed lines per second between the first and the last notice of the level.
    //
    if (g_printed > 1 && g_lastClock > g_firstNoticeTime)
    {
      const auto seconds = static_cast<float>(g_lastClock - g_firstNoticeTime) / 1000.0f;

      Logger::Print("killfeedstat: {} printed lines over {:.1f} s - {:.2f} a second, {:.1f} per {} ms age; "
                    "the cap holds {} of them at once\n",
        g_printed, seconds, static_cast<float>(g_printed) / seconds,
        static_cast<float>(g_printed) * static_cast<float>(LineAge.get<int>()) /
        static_cast<float>(g_lastClock - g_firstNoticeTime), maxRows);
    }

    const auto* newest = g_policy.Newest();

    if (newest == nullptr)
    {
      Logger::Print("killfeedstat: nothing held - the feed was never asked for a line "
                    "(no notice, or the cap has been 0 all level)\n");
      return;
    }

    Logger::Print("killfeedstat: newest line is pair {:#08x}, its run is {} kills deep, first notice {:d}, "
                  "newest {:d}\n",
      PairId(newest->key), newest->count, newest->first, newest->last);
  }

  Feed::Feed()
  {
    // The dvars land on dvar init like every other one here (the CopyString allocator note), and the
    // hook goes in now: it reads nothing but the image's own bytes and installs a jmp, so it is good
    // before the dvar system exists - and the notices it decides only ever arrive after a connect.
    //
    Events::OnDvarInit(RegisterDvars);

    Command::Add("killfeedstat", PrintFeed);

    InstallNoticeHook();
  }
}
