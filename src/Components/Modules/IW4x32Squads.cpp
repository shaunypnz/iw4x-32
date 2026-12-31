#include "IW4x32Squads.hpp"

#include "Dedicated.hpp"
#include "Events.hpp"
#include "Game/Dvars.hpp"
#include "IW4x32X64.hpp"
#include "Scheduler.hpp"

#include <cstdlib>
#include <cstring>

namespace Components
{
  namespace
  {
    // Squads of four (the task: above 18 slots the teams split into squads of four).
    constexpr int SQUAD_SIZE = 4;
    // The most squads the tables hold: MAX_CLIENTS / SQUAD_SIZE rounded up. The count follows the
    // player tables (Game::MAX_CLIENTS, 128 today); 1,024 players come later and this follows them.
    constexpr int MAX_SQUADS = (static_cast<int>(Game::MAX_CLIENTS) + SQUAD_SIZE - 1) / SQUAD_SIZE;

    // The squad every client slot is in, -1 when it is in none. Server side only.
    int g_SquadOf[Game::MAX_CLIENTS] = {};
    // The squads: each row the client numbers in it, in join order, and how many rows are filled.
    int g_Squads[MAX_SQUADS][SQUAD_SIZE] = {};
    int g_SquadFilled[MAX_SQUADS] = {};
    // The team each squad was started for - a squad never mixes teams.
    int g_SquadTeam[MAX_SQUADS] = {};
    int g_SquadCount = 0;

    // sv_squads (the host's switch, off by default) and sv_squadsN (the count the server reports;
    // SERVERINFO, so a client reads what the server actually formed, not what it was asked for).
    Game::dvar_t* g_SquadsDvar = nullptr;
    Game::dvar_t* g_SquadsNDvar = nullptr;
    // The client's own switch for the squad colours (Options > IW4X-32 GRAPHICS, saved). Saved
    // only: the colours are not drawn yet, so this drives nothing, and the page control comes with
    // them - the page's checker calls a control that drives nothing a bug.
    Game::dvar_t* g_SquadMarksDvar = nullptr;

    int Squad_TeamOf(const int squad)
    {
      return squad >= 0 && squad < MAX_SQUADS ? g_SquadTeam[squad] : -1;
    }

    // The team of a client slot, or -1 when it has no body yet or is not on a playing team (it
    // cannot be in a squad without one).
    int ClientTeam(const int clientNum)
    {
      if (clientNum < 0 || clientNum >= *Game::svs_clientCount || clientNum >= static_cast<int>(Game::MAX_CLIENTS))
      {
        return -1;
      }
      const auto& cl = Game::svs_clients[clientNum];
      if (cl.header.state < Game::CS_CONNECTED || !cl.gentity)
      {
        return -1;
      }
      const int team = cl.gentity->team;
      return team == Game::TEAM_AXIS || team == Game::TEAM_ALLIES ? team : -1;
    }

    // Drops the client from its squad and closes the squad when it emptied.
    void Squad_Remove(const int clientNum)
    {
      const int squad = g_SquadOf[clientNum];
      if (squad < 0 || squad >= MAX_SQUADS)
      {
        return;
      }
      g_SquadOf[clientNum] = -1;
      for (int i = 0; i < g_SquadFilled[squad]; ++i)
      {
        if (g_Squads[squad][i] == clientNum)
        {
          std::memmove(&g_Squads[squad][i], &g_Squads[squad][i + 1],
                       static_cast<std::size_t>(g_SquadFilled[squad] - i - 1) * sizeof(int));
          break;
        }
      }
      if (--g_SquadFilled[squad] > 0)
      {
        return;
      }
      // close the row: the squads below slide up so the table holds no holes
      for (int s = squad; s + 1 < g_SquadCount; ++s)
      {
        g_SquadFilled[s] = g_SquadFilled[s + 1];
        g_SquadTeam[s] = g_SquadTeam[s + 1];
        std::memcpy(g_Squads[s], g_Squads[s + 1], sizeof(g_Squads[s]));
      }
      --g_SquadCount;
      for (int c = 0; c < static_cast<int>(Game::MAX_CLIENTS); ++c)
      {
        if (g_SquadOf[c] > squad)
        {
          --g_SquadOf[c];
        }
      }
    }

    // Puts the client in a squad of its team with room, or starts a new one. Clients keep the squad
    // they have until they leave, so who joined together stays together and the rest are filled in.
    void Squad_Assign(const int clientNum, const int team)
    {
      for (int s = 0; s < g_SquadCount; ++s)
      {
        if (g_SquadFilled[s] < SQUAD_SIZE && Squad_TeamOf(s) == team)
        {
          g_Squads[s][g_SquadFilled[s]++] = clientNum;
          g_SquadOf[clientNum] = s;
          return;
        }
      }
      if (g_SquadCount >= MAX_SQUADS)
      {
        return;
      }
      const int s = g_SquadCount++;
      g_Squads[s][g_SquadFilled[s]++] = clientNum;
      g_SquadTeam[s] = team;
      g_SquadOf[clientNum] = s;
    }

    // sv_squads as it stands right now.
    bool SquadsOn()
    {
      return g_SquadsDvar && g_SquadsDvar->current.integer != 0;
    }

    // Empties the tables and zeroes the reported count: what the server holds when sv_squads is off,
    // so a switch turned off mid-match leaves nothing behind.
    void Squads_Clear()
    {
      if (!g_SquadCount)
      {
        return; // already empty: nothing to erase and nothing to write
      }
      std::memset(g_SquadOf, -1, sizeof(g_SquadOf));
      std::memset(g_Squads, 0, sizeof(g_Squads));
      std::memset(g_SquadFilled, 0, sizeof(g_SquadFilled));
      std::memset(g_SquadTeam, 0, sizeof(g_SquadTeam));
      g_SquadCount = 0;
      if (g_SquadsNDvar)
      {
        const char* const now = Game::Dvar_DisplayableValue(g_SquadsNDvar);
        if (!now || std::strcmp(now, "0") != 0)
        {
          Game::Dvar_SetString(g_SquadsNDvar, "0");
        }
      }
    }

    // Removes the slots that left and gives the slots without a squad one. Runs on connect, on
    // disconnect and once a second on the server pipeline - no thread per player, the waiting is the
    // server's own frame loop (the task: at most one waiting thread per player). Squads form only
    // with sv_squads on AND on a wide server (more than 18 slots): off, or at 18 slots or fewer,
    // nothing of this runs and a stock client sees a stock server.
    void Squads_Refresh()
    {
      if (!IW4x32Squads::Active())
      {
        Squads_Clear();
        return;
      }
      const int count = std::min(*Game::svs_clientCount, static_cast<int>(Game::MAX_CLIENTS));
      for (int c = 0; c < count; ++c)
      {
        if (g_SquadOf[c] >= 0 && ClientTeam(c) < 0)
        {
          Squad_Remove(c); // its body is gone or it left the playing teams
        }
      }
      for (int c = 0; c < count; ++c)
      {
        if (g_SquadOf[c] < 0 && ClientTeam(c) >= 0)
        {
          Squad_Assign(c, ClientTeam(c));
        }
      }
      if (g_SquadsNDvar)
      {
        const auto said = std::format("{}", g_SquadCount);
        const char* const now = Game::Dvar_DisplayableValue(g_SquadsNDvar);
        if (!now || std::strcmp(now, said.c_str()) != 0)
        {
          Game::Dvar_SetString(g_SquadsNDvar, said.c_str());
        }
      }
    }

    // The line the test reads: what the server actually runs, never what a client asked for. The
    // switch and the slot count come from the server's own serverinfo, so the report is the
    // server's - not this client's settings, and not the order the OnCGameInit handlers happen to
    // run in. With sv_squads off, or 18 slots or fewer, it says off and zero squads - the stock
    // picture, even when the client asked for cg_squadMarks 1.
    void Squads_Report()
    {
      const char* const info = Game::CL_GetConfigString(0); // CS_SERVERINFO
      const char* const sv = info ? Game::Info_ValueForKey(info, "sv_squads") : nullptr;
      const char* const maxc = info ? Game::Info_ValueForKey(info, "sv_maxclients") : nullptr;
      const int slots = maxc && maxc[0] ? std::atoi(maxc) : 0;
      const bool serverOn = sv && sv[0] == '1' && slots > static_cast<int>(Game::STOCK_CLIENTS);
      const char* const n = info ? Game::Info_ValueForKey(info, "sv_squadsN") : nullptr;
      const int squads = serverOn && n && n[0] ? std::atoi(n) : 0;
      Logger::Print("IW4X32_SQUADS;{};squads={}\n", serverOn ? "on" : "off", squads);
    }
  }

  IW4x32Squads::IW4x32Squads()
  {
    std::memset(g_SquadOf, -1, sizeof(g_SquadOf));

    Events::OnDvarInit([]
    {
      g_SquadsDvar = Game::Dvar_RegisterBool("sv_squads", false, Game::DVAR_SERVERINFO,
                                             "IW4x-32: squads of four above 18 slots; off keeps a stock server");
      g_SquadsNDvar = Game::Dvar_RegisterString("sv_squadsN", "0", Game::DVAR_SERVERINFO | Game::DVAR_ROM,
                                                "IW4x-32: the squads the server has formed (read only)");
      g_SquadMarksDvar = Game::Dvar_RegisterBool("cg_squadMarks", false, Game::DVAR_ARCHIVE,
                                                 "IW4x-32: squad colours on the compass, over the head and on "
                                                 "the scoreboard; off is the stock picture");
    });

    if (Dedicated::IsEnabled())
    {
      Events::OnClientConnect([](Game::client_s*) { Squads_Refresh(); });
      Events::OnClientDisconnect([](int) { Squads_Refresh(); });
      // every path walks the same guard: off, or 18 slots or fewer, clears and costs nothing
      Scheduler::Loop([] { Squads_Refresh(); }, Scheduler::Pipeline::SERVER, 1s);
    }
    else
    {
      // the client reports once the gamestate is in: the server's own count, not a guess
      Events::OnCGameInit([]
      {
        Squads_Report();
      });
    }
  }

  int IW4x32Squads::SquadOf(const int clientNum)
  {
    return clientNum >= 0 && clientNum < static_cast<int>(Game::MAX_CLIENTS) ? g_SquadOf[clientNum] : -1;
  }

  int IW4x32Squads::SquadCount()
  {
    return g_SquadCount;
  }

  bool IW4x32Squads::Active()
  {
    return SquadsOn() && IW4x32X64::IsWide();
  }
}
