#include "ScoreboardSort.hpp"

#include "Game/Dvars.hpp"
#include "Game/IW4x32X64Engine.hpp"
#include "Logger.hpp"
#include "Utils/Hooking.hpp"

#include <algorithm>
#include <cstring>

namespace Components
{
  namespace
  {
    // The pinned x64 image (iw4x_x64.exe, sha256 76218b49...), read off it with gdec:
    //
    // - 0x1400E4800, the scoreboard draw's entry: "MOV RAX,RSP / PUSH RDI / SUB RSP,0x80" (11 bytes), then
    //   "CMP dword [numScores],0" at 0x1400E480B. The board draws its rows after this point, so sorting the
    //   row list here runs once per draw, before any row is drawn.
    // - 0x1400E5100, the row loop's "LEA RBX,[row list]" - the game's own reference to the list. IW4x32X64's
    //   operand table rewrites its displacement at load (the list moved out of cg_s on its own and grew to the
    //   player count), so reading the live displacement is how this component finds the list, stock or moved.
    // - 0x1400E480B, the draw's "CMP dword [numScores],0" - the game's own reference to the row count, for the
    //   same reason.
    //
    // The hook swallows the first five bytes of the entry (MOV RAX,RSP / PUSH RDI / the first byte of SUB
    // RSP,0x80); the stub replays all eleven bytes and continues at 0x1400E480B, the untouched CMP.
    // The draw keeps its incoming arguments live past that CMP (MOV EDI,ECX at 0x1400E4812, and the RSI
    // spill at 0x1400E4827), so the stub's call parks rcx/rdx/r8/r9 around the sort - a C function
    // clobbers all of them, and a corrupted ECX lands in the row loop's first argument.
    constexpr std::uintptr_t SITE_DRAW = 0x1400E4800;
    constexpr std::uintptr_t SITE_NUMSCORES_CMP = 0x1400E480B;
    constexpr std::uintptr_t SITE_ROWS_LEA = 0x1400E5100;
    constexpr std::uintptr_t DRAW_CONTINUE = 0x1400E480B;

    // The stock bytes at the hook site, for the refuse-if-not-stock check below. The two reference sites are
    // read, not checked: their displacements are rewritten at load and must not be compared against stock.
    constexpr std::uint8_t DRAW_STOCK[] = { 0x48, 0x8b, 0xc4, 0x57, 0x48 };

    // cg_s::scores row (score_t, 0x38 bytes on the x64 image): the fields the board reads. CG_ParseScores
    // fills clientNum at +0x00, the score at +0x04 and the team at +0x10 (the team from the client's own
    // clientinfo, so a row's team is the player's team, not a send-order artefact).
    constexpr std::size_t ROW_BYTES = 0x38;
    constexpr std::size_t ROW_SCORE = 0x04;  // int, the row's score
    constexpr std::size_t ROW_TEAM = 0x10;   // int, the row's team

    bool Holds(const std::uintptr_t at, const std::uint8_t* bytes, const std::size_t size)
    {
      return std::memcmp(reinterpret_cast<const void*>(at), bytes, size) == 0;
    }

    // The live displacement of a rip-relative instruction: the target is the next instruction plus the disp32.
    std::uintptr_t RipTarget(const std::uintptr_t at, const std::size_t len, const std::size_t dispAt)
    {
      std::int32_t disp;
      std::memcpy(&disp, reinterpret_cast<const void*>(at + dispAt), sizeof(disp));
      return at + len + disp;
    }

    // Team first, score descending inside a team; equal rows keep their relative order (the server's send
    // order, best player first). An insertion sort: the list is near-sorted most draws, it holds at most one
    // player's worth of rows, and a stable sort needs no tie-breaker. The whole row moves (clientNum and the
    // row's other fields with its score and team), so the board draws the same player in the new slot.
    void SortRows(std::uint8_t* const rows, const int count)
    {
      std::uint8_t row[ROW_BYTES];
      for (int i = 1; i < count; ++i)
      {
        std::memcpy(row, rows + i * ROW_BYTES, ROW_BYTES);
        const int team = *reinterpret_cast<int*>(row + ROW_TEAM);
        const int score = *reinterpret_cast<int*>(row + ROW_SCORE);
        int j = i;
        while (j > 0)
        {
          auto* prev = rows + (j - 1) * ROW_BYTES;
          const int prevTeam = *reinterpret_cast<int*>(prev + ROW_TEAM);
          const int prevScore = *reinterpret_cast<int*>(prev + ROW_SCORE);
          // prev goes after row when prev's team is greater, or its team is equal and its score is lower
          if (prevTeam > team || (prevTeam == team && prevScore < score))
          {
            std::memmove(prev + ROW_BYTES, prev, ROW_BYTES);
            --j;
          }
          else
          {
            break;
          }
        }
        std::memcpy(rows + j * ROW_BYTES, row, ROW_BYTES);
      }
    }
  }

  extern "C"
  {
    // The compact switch's dvar, registered by ScoreboardCompact (which Loader registers before this
    // component): nullptr until the dvar system registers it - the stock path then, like the default 0.
    extern Game::dvar_t* IW4x32SbCompactDvar;

    void IW4x32SbSort_Stub();

    // The sort itself, called by the stub with the switch on. It reads the row count and the row list through
    // the game's own (operand-table rewritten) references, so it works on the stock layout and the moved,
    // grown one alike. Called once per scoreboard draw, before any row is drawn.
    void IW4x32SbSortRows()
    {
      // numScores: the draw's "CMP dword [numScores],0" at 0x1400E480B - 7 bytes, disp32 at +2.
      const auto numScores = reinterpret_cast<int*>(RipTarget(SITE_NUMSCORES_CMP, 7, 2));
      // the row list: the row loop's "LEA RBX,[row list]" at 0x1400E5100 - 7 bytes, disp32 at +3.
      auto* rows = reinterpret_cast<std::uint8_t*>(RipTarget(SITE_ROWS_LEA, 7, 3));

      int count = *numScores;
      // the parse clamp holds the count at the player count; clamp again so a stale or corrupt count can never
      // walk the sort past the rows the region holds.
      count = std::clamp(count, 0, static_cast<int>(IW4x32X64::PLAYERS));
      if (count < 2)
      {
        return;
      }

      SortRows(rows, count);
    }
  }

  ScoreboardSort::ScoreboardSort()
  {
    // The pinned image must hold its stock bytes at the draw's entry, or nothing is written and the stock
    // order stays (a different image is not this feature's problem to crash on).
    if (!Holds(SITE_DRAW, DRAW_STOCK, sizeof(DRAW_STOCK)))
    {
      Logger::Print("iw4x32: scoreboard sort - the image is not the pinned one, the row order stays stock\n");
      return;
    }

    Utils::Hook(SITE_DRAW, IW4x32SbSort_Stub, HOOK_JUMP).install()->quick();
    Logger::Print("iw4x32: scoreboard sort - hook at {:#x} (draw entry) installed\n", SITE_DRAW);
  }
}