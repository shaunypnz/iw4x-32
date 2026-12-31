// IW4x-32: the archive-flag audit. See DvarFlags.hpp.

#include "DvarFlags.hpp"

#include "Command.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"

namespace Components
{
  Dvar::Var DvarFlags::IW4x32DvarFlagsVerbose;

  namespace
  {
    // The bits that mark a dvar as not a player setting: engine internals, script and network
    // state, per-frame values, cheat-locked settings. A dvar without DVAR_ARCHIVE and without
    // any of these is one the console can set and the config will forget - the PR-464 case.
    //
    constexpr std::uint32_t NotAPlayerSetting =
      Game::DVAR_INTERNAL | Game::DVAR_SYSTEMINFO | Game::DVAR_INIT | Game::DVAR_ROM |
      Game::DVAR_TEMP | Game::DVAR_CODINFO | Game::DVAR_SCRIPTINFO | Game::DVAR_USERINFO |
      Game::DVAR_SERVERINFO | Game::DVAR_CHEAT;

    // How many forgotten dvars the default listing shows before it says how many it did not.
    //
    constexpr std::size_t ForgottenListCap = 32;

    // The flag bits with a name, in bit order. The game's enum stops at DVAR_AUTOEXEC; a flag
    // above it prints as its hex value only.
    //
    struct FlagBit
    {
      std::uint32_t bit;
      const char* name;
    };

    constexpr FlagBit FlagBits[] =
    {
      { Game::DVAR_ARCHIVE, "archive" },
      { Game::DVAR_LATCH, "latch" },
      { Game::DVAR_CHEAT, "cheat" },
      { Game::DVAR_CODINFO, "codinfo" },
      { Game::DVAR_SCRIPTINFO, "scriptinfo" },
      { Game::DVAR_TEMP, "temp" },
      { Game::DVAR_SAVED, "saved" },
      { Game::DVAR_INTERNAL, "internal" },
      { Game::DVAR_EXTERNAL, "external" },
      { Game::DVAR_USERINFO, "userinfo" },
      { Game::DVAR_SERVERINFO, "serverinfo" },
      { Game::DVAR_INIT, "init" },
      { Game::DVAR_SYSTEMINFO, "systeminfo" },
      { Game::DVAR_ROM, "rom" },
      { Game::DVAR_CHANGEABLE_RESET, "changeable_reset" },
      { Game::DVAR_AUTOEXEC, "autoexec" },
    };

    std::string FlagNames(const std::uint32_t flags)
    {
      std::string names;
      for (const auto& flagBit : FlagBits)
      {
        if ((flags & flagBit.bit) == 0)
        {
          continue;
        }

        if (!names.empty())
        {
          names += ' ';
        }

        names += flagBit.name;
      }

      return names.empty() ? std::string("none") : std::move(names);
    }
  }

  void DvarFlags::RegisterDvars()
  {
    // One switch, and it is off: the summary and the forgotten-settings list answer the audit on
    // their own, and nobody gets a couple of thousand console lines they did not ask for. It
    // changes what is printed and nothing else - no flag is set or cleared by this.
    //
    IW4x32DvarFlagsVerbose = Dvar::Register<bool>("iw4x32_dvarflags_verbose", false, Game::DVAR_NONE,
      "The dvarflags command lists every dvar in the pool, not just the ones the config will forget");
  }

  DvarFlags::DvarFlags()
  {
    // A dvar made at load time hangs the x64 game on the CopyString allocator the engine has not
    // initialised yet, so it lands on OnDvarInit (the same note as in CrashStat).
    //
    Events::OnDvarInit(RegisterDvars);

    // The command is the feature: nothing here runs until someone types it, so there is no
    // per-frame cost and nothing to switch off by default - the switch is on what the walk
    // prints, like crashstat's file list.
    //
    Command::Add("dvarflags", Print);
  }

  void DvarFlags::PrintOne(const Game::dvar_t* dvar)
  {
    const auto flags = static_cast<std::uint32_t>(dvar->flags);
    const auto archived = (flags & Game::DVAR_ARCHIVE) != 0;

    Logger::Print("dvarflags: {} 0x{:x} ({}) - {}\n", dvar->name, flags, FlagNames(flags),
      archived ? "archived: the config keeps it" : "NOT archived: the config forgets it");
  }

  void DvarFlags::Print(const Command::Params* params)
  {
    // One named dvar, the whole point of a lookup: its flags and whether the config keeps it.
    //
    if (params->size() >= 2)
    {
      const auto* dvar = Game::Dvar_FindVar(params->get(1));
      if (dvar == nullptr)
      {
        Logger::Print("dvarflags: no dvar named {}\n", params->get(1));
        return;
      }

      PrintOne(dvar);
      return;
    }

    // The walk. The pool is a fixed array the game registers into; a slot with no name is a slot
    // never used. Reading it costs nothing the console would notice, and it is the only way to
    // see the whole picture - Dvar_FindVar answers one name at a time.
    //
    std::size_t total = 0;
    std::size_t archived = 0;
    std::size_t forgotten = 0;

    for (std::size_t i = 0; i < Game::DVAR_COUNT; ++i)
    {
      const auto* dvar = &Game::dvarPool[i];
      if (dvar->name == nullptr)
      {
        continue;
      }

      ++total;

      const auto flags = static_cast<std::uint32_t>(dvar->flags);
      const auto isArchived = (flags & Game::DVAR_ARCHIVE) != 0;
      if (isArchived)
      {
        ++archived;
      }
      else if ((flags & NotAPlayerSetting) == 0)
      {
        // Settable from the console and not kept: the PR-464 case. It is counted and listed;
        // nothing here fixes it, a registration hook like PR-464's does.
        //
        ++forgotten;
      }

      if (IW4x32DvarFlagsVerbose.get<bool>())
      {
        PrintOne(dvar);
      }
    }

    Logger::Print("dvarflags: {} dvars, {} archived, {} settable but forgotten by the config\n",
      total, archived, forgotten);

    if (IW4x32DvarFlagsVerbose.get<bool>())
    {
      return;
    }

    // The list, capped so the console stays scrollable: the first forgotten dvars by pool order.
    //
    std::size_t listed = 0;
    for (std::size_t i = 0; i < Game::DVAR_COUNT && listed < ForgottenListCap; ++i)
    {
      const auto* dvar = &Game::dvarPool[i];
      if (dvar->name == nullptr)
      {
        continue;
      }

      const auto flags = static_cast<std::uint32_t>(dvar->flags);
      if ((flags & Game::DVAR_ARCHIVE) != 0 || (flags & NotAPlayerSetting) != 0)
      {
        continue;
      }

      Logger::Print("dvarflags: {} 0x{:x} ({})\n", dvar->name, flags, FlagNames(flags));
      ++listed;
    }

    if (listed == 0)
    {
      Logger::Print("dvarflags: none - every settable dvar is archived\n");
      return;
    }

    if (forgotten > listed)
    {
      Logger::Print("dvarflags: {} more not shown (the list caps at {})\n", forgotten - listed,
        ForgottenListCap);
    }
  }
}