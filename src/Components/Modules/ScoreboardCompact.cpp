#include "ScoreboardCompact.hpp"

#include "Events.hpp"
#include "Game/Dvars.hpp"
#include "Utils/Hooking.hpp"

#include <cstring>

namespace Components
{
  namespace
  {
    // The pinned x64 image (iw4x_x64.exe, sha256 76218b49...), read off it with gdec:
    //
    // - 0x1400E5221, inside the board's row loop (one row list per team band): "ADDSS XMM6,XMM7 / INC EDI"
    //   step the list's y by the stock 4.0 gap under each drawn row (the row function already added the item
    //   height). The next instruction, 0x1400E5227 "ADD RBX,0x38", walks the row table.
    // - 0x1400E34D7, the limiter body after its entry: "MOVAPS XMM4,XMM2 / JNE stop / MOV ECX,[RDX]", then
    //   the cursor check and the bottom-of-rect fit test "y + rowH <= top + rectH - 20". rowH arrives in
    //   xmm3 (the item height the board reads out of its layout).
    //
    // The limiter's ENTRY, 0x1400E34D0 "CMP latch,0", is deliberately not the hook site: it references a
    // cg_s field and IW4x32X64's operand table rewrites its displacement at load (the latch lives in the
    // moved, grown cg_s) - by the time this component is registered its bytes are no longer the stock ones,
    // and a stub replaying the stock form would compare a stale address. The hook sits after that
    // instruction and rides its flags. The row count needs no hook either: the generated engine table
    // (cg_scores_count at 0x1400E8338) already lifts the parse clamp from 18 to PLAYERS, so the board's
    // real cap is the fit test - exactly what these two hooks make compact.
    constexpr std::uintptr_t SITE_ADVANCE = 0x1400E5221;
    constexpr std::uintptr_t SITE_LIMITER = 0x1400E34D7;

    // The stock bytes at the two sites, for the refuse-if-not-stock check below.
    constexpr std::uint8_t ADVANCE_STOCK[] = { 0xf3, 0x0f, 0x58, 0xf7, 0xff, 0xc7 };
    constexpr std::uint8_t LIMITER_STOCK[] = { 0x0f, 0x28, 0xe2, 0x75, 0x0f, 0x8b, 0x0a };

    // dvar_t.current.integer: current is the first field after name(8) + flags(4) + type(1) + modified(1),
    // read by both stubs (ScoreboardCompact.asm's SB_DVAR_CURRENT).
    constexpr int DVAR_CURRENT_INTEGER = 0x10;

    bool Holds(const std::uintptr_t at, const std::uint8_t* bytes, const std::size_t size)
    {
      return std::memcmp(reinterpret_cast<const void*>(at), bytes, size) == 0;
    }
  }

  extern "C"
  {
    // The switch's dvar, for the stubs to read (nullptr until the dvar system registers it: stock path).
    Game::dvar_t* IW4x32SbCompactDvar = nullptr;

    void IW4x32SbAdvance_Stub();
    void IW4x32SbLimiter_Stub();
  }

  ScoreboardCompact::ScoreboardCompact()
  {
    Events::OnDvarInit([]
    {
      // 0 - the default - is the stock board: every stub below takes its stock path and not one byte of the
      // 18-slot rendering changes. 1 draws the board's rows at the compact height so a 32-player board fits.
      IW4x32SbCompactDvar = Game::Dvar_RegisterInt("cg_scoreboardCompact", 0, 0, 1, Game::DVAR_ARCHIVE,
                                                   "Compact scoreboard rows: 1 = short rows so a full board fits");
    });

    // The pinned image must hold its stock bytes at both sites, or nothing is written and the stock board
    // stays (a different image is not this feature's problem to crash on).
    if (!Holds(SITE_ADVANCE, ADVANCE_STOCK, sizeof(ADVANCE_STOCK)) ||
        !Holds(SITE_LIMITER, LIMITER_STOCK, sizeof(LIMITER_STOCK)))
    {
      Logger::Print("iw4x32: scoreboard compact - the image is not the pinned one, the switch stays off\n");
      return;
    }

    Utils::Hook(SITE_ADVANCE, IW4x32SbAdvance_Stub, HOOK_JUMP).install()->quick();
    Utils::Hook(SITE_LIMITER, IW4x32SbLimiter_Stub, HOOK_JUMP).install()->quick();
    Logger::Print("iw4x32: scoreboard compact - hooks at {:#x} (advance) and {:#x} (limiter) installed\n",
                  SITE_ADVANCE, SITE_LIMITER);
  }
}