#include <STDInclude.hpp>

#include "IW4x32RagdollProbe.hpp"
#include "Dvar.hpp"

namespace Components
{
  namespace
  {
    // The death door: CG's obituary handler (0x1400AEF70) has exactly one call site in the pinned
    // image, 0x1400AE896 (E8 D5 06 00 00). The hook goes on the CALL, not the entry: the entry's
    // seven bytes are Gore's door already, and two detours on one entry cannot both replay it.
    // Calls on: the stub counts and hands the call to the handler, which is Gore's door first and
    // the stock body after - every obituary still runs, once.
    constexpr std::uintptr_t OBIT_CALL = 0x1400AE896;
    constexpr std::uintptr_t OBITUARY = 0x1400AEF70;

    // The ragdoll start: the engine's acquire call, whose one caller in the image is the client's
    // corpse-placement function (0x1400D3280) at 0x1400D3678 (E8 D3 69 13 00). It answers 0 - and
    // the corpse stays a static model - when the physics module is not up, when the simulating
    // count has reached ragdoll_max_simulating, or when no slot is free; else the slot index.
    constexpr std::uintptr_t ACQUIRE_CALL = 0x1400D3678;
    constexpr std::uintptr_t ACQUIRE = 0x14020A050;

    // The engine's ragdoll body pool, static in the image: 32 slots (ragdoll_max_simulating's own
    // maximum), stride 0xBA0, in-use word at +0, state word at +0x30; states 3 and 4 are the
    // simulating ones - what the engine's count function (0x140209E90) sums against the dvar.
    constexpr std::uintptr_t BODY_POOL = 0x141DF3060;
    constexpr int BODY_STRIDE_DWORDS = 0xBA0 / 4;
    constexpr int BODIES = 32;

    volatile long g_Deaths = 0, g_Started = 0;
    long g_LastDeaths = 0;
    bool g_Watching = false;

    using Obituary_t = void (*)(int localClientNum, const int* death, unsigned int weaponKey);
    using Acquire_t = int (*)(int a1, int a2, int ownerNum, char a4, char a5, int a6, const int* a7);

    bool SiteLooksStock(std::uintptr_t site, std::uintptr_t target)
    {
      const auto* p = reinterpret_cast<const std::uint8_t*>(site);
      if (p[0] != 0xE8)
        return false;
      const auto rel = *reinterpret_cast<const std::int32_t*>(p + 1);
      return site + 5 + rel == target;
    }

    void ObitStub(const int localClientNum, const int* const death, const unsigned int weaponKey)
    {
      InterlockedIncrement(&g_Deaths);
      reinterpret_cast<Obituary_t>(OBITUARY)(localClientNum, death, weaponKey);
    }

    int AcquireStub(const int a1, const int a2, const int ownerNum, const char a4, const char a5,
                    const int a6, const int* const a7)
    {
      const int body = reinterpret_cast<Acquire_t>(ACQUIRE)(a1, a2, ownerNum, a4, a5, a6, a7);
      if (body != 0)
        InterlockedIncrement(&g_Started);
      return body;
    }

    // The engine's own count form, over the pool directly (one pass per report line).
    int Simulating()
    {
      const auto* pool = reinterpret_cast<const int*>(BODY_POOL);
      int count = 0;
      for (int i = 0; i < BODIES; ++i)
      {
        const auto* body = pool + static_cast<std::size_t>(i) * BODY_STRIDE_DWORDS;
        if (body[0] > 0)
        {
          const unsigned state = static_cast<unsigned>(body[0x30 / 4]);
          if (state - 3u < 2u)
            ++count;
        }
      }
      return count;
    }

    void Report()
    {
      // Once we sit in a live match, say so with the counters at zero. Without this a
      // run whose bots never score (the Wine harness at few bots: no frag in minutes) is
      // indistinguishable, from the console alone, from a probe whose hooks never armed.
      // "watching" never matches a deaths=[1-9] gate: an honest zero is not a pass.
      if (!g_Watching && Game::CL_GetLocalClientConnectionState(0) == Game::CA_ACTIVE)
      {
        g_Watching = true;
        const auto* enable = Game::Dvar_FindVar("ragdoll_enable");
        Logger::Print("IW4X32_RAGDOLL;watching;deaths=0;started=0;simulating={};enabled={}\n",
                      Simulating(), enable ? static_cast<long>(enable->current.enabled) : -1);
      }
      const long deaths = g_Deaths;
      if (deaths == 0 || deaths == g_LastDeaths)
        return;
      g_LastDeaths = deaths;
      const auto* enable = Game::Dvar_FindVar("ragdoll_enable");
      Logger::Print("IW4X32_RAGDOLL;deaths={};started={};simulating={};enabled={}\n", deaths,
                    static_cast<long>(g_Started), Simulating(),
                    enable ? static_cast<long>(enable->current.enabled) : -1);
    }
  }

  IW4x32RagdollProbe::IW4x32RagdollProbe()
  {
    if (Dedicated::IsEnabled())
      return;

    if (!SiteLooksStock(OBIT_CALL, OBITUARY) || !SiteLooksStock(ACQUIRE_CALL, ACQUIRE))
    {
      Logger::Print("IW4X32_RAGDOLL;disabled - the obituary/acquire calls are not where this was "
                    "written for\n");
      return;
    }

    Utils::Hook(OBIT_CALL, ObitStub, HOOK_CALL).install()->quick();
    Utils::Hook(ACQUIRE_CALL, AcquireStub, HOOK_CALL).install()->quick();
    Scheduler::Loop(Report, Scheduler::Pipeline::CLIENT, 30s);
    Logger::Print("IW4X32_RAGDOLL;probe on\n");
  }
}
