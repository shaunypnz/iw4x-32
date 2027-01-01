#include "IW4x32X64.hpp"

#include <csignal>
#include <psapi.h>
#include <array>
#include <tlhelp32.h>
#include <timeapi.h>
#include <cstdarg>
#include <cstring>
#include <exception>
#include <unordered_map>
#include <vector>
#include "Dedicated.hpp"
#include "Scheduler.hpp"
#include "Events.hpp"

#include "Game/IW4x32X64Engine.hpp"

// IW4x-32: see IW4x32X64.hpp and iw4x32/tools/gen_x64_engine.py (which writes the tables this file applies).

extern "C"
{
  // the CRT's array range-check reporter (int 0x29, FAST_FAIL_RANGE_CHECK_FAILURE): this DLL's own checks
  __declspec(noreturn) void __cdecl __report_rangecheckfailure();

  // needsSnapshot of SV_SendClientMessages, one per client slot (it was a bool[18] on the game's stack)
  unsigned char IW4x32X64_NeedSnapshot[IW4x32X64::PLAYERS];
  extern const std::uint32_t IW4x32X64_NeedSnapshotBytes = sizeof(IW4x32X64_NeedSnapshot); // what the stub clears
  // the client slots G_FreeEntity walks: the layout's live player count (the sv_maxclients profile)
  int IW4x32X64_LayoutClients = IW4x32X64::STOCK_PLAYERS;

  // IW4x-32: the counts behind the wide stubs of IW4x32X64.asm (the LAYOUT_CELLS of the generated header:
  // the image-pinned stock/wide pair). Stock values until SetLayout() picks a layout, so a stub replays
  // exactly the instruction it replaced; the two qwords are the ones a 64-bit register reads (the
  // g_entities byte offset of the first non-player entity, and the corpse row number into a 64-bit multiply).
  std::uint32_t IW4x32X64_Cell_body_clone = IW4x32X64::STOCK_PLAYERS;
  std::uint64_t IW4x32X64_Cell_free_client_loop = IW4x32X64::STOCK_PLAYERS * IW4x32X64::ENTITY_STRIDE;
  std::uint32_t IW4x32X64_Cell_scr_spectate = IW4x32X64::STOCK_PLAYERS;
  std::uint32_t IW4x32X64_Cell_scr_clientnum_le = IW4x32X64::STOCK_PLAYERS;
  std::uint32_t IW4x32X64_Cell_archive_write = IW4x32X64::STOCK_PLAYERS;
  std::uint32_t IW4x32X64_Cell_archive_read = IW4x32X64::STOCK_PLAYERS;
  std::uint32_t IW4x32X64_Cell_player_ent = IW4x32X64::STOCK_PLAYERS;
  std::uint32_t IW4x32X64_Cell_crosshair_hit = IW4x32X64::STOCK_PLAYERS;
  std::uint32_t IW4x32X64_Cell_corpse_actor = IW4x32X64::STOCK_PLAYERS;
  std::uint32_t IW4x32X64_Cell_actor_player = IW4x32X64::STOCK_PLAYERS;
  std::uint64_t IW4x32X64_Cell_stride_n = IW4x32X64::STOCK_ACTORS;
  std::uint64_t IW4x32X64_Cell_corpse_base = IW4x32X64::STOCK_PLAYERS;

  // CG_SetNextSnap: whose body model changed, one bit per client (it was 32 bits on the game's stack)
  std::uint32_t IW4x32X64_ModelBits[4];
  std::uint32_t IW4x32X64_ModelBitsHigh; // how often that was a client the 32 bits had no safe room for (64 and up)
  static_assert(IW4x32X64::PLAYERS <= 128);

  void IW4x32X64_ModelBitsClear_Stub();
  void IW4x32X64_ModelBitsSet_Stub();
  void IW4x32X64_ModelBitsGet_Stub();
  void IW4x32X64_FreeEntityClients_Stub();
  void IW4x32X64_NeedSnapshotClear_Stub();
  void IW4x32X64_NeedSnapshotSet_Stub();
  void IW4x32X64_NeedSnapshotTest_Stub();
  void IW4x32X64_Stub_BodyClone();
  void IW4x32X64_Stub_FreeLoop();
  void IW4x32X64_Stub_Spectate();
  void IW4x32X64_Stub_ClientnumLe();
  void IW4x32X64_Stub_ArchiveW();
  void IW4x32X64_Stub_ArchiveR();
  void IW4x32X64_Stub_PlayerEnt();
  void IW4x32X64_Stub_Crosshair();
  void IW4x32X64_Stub_CorpseActor();
  void IW4x32X64_Stub_ActorPlayer1();
  void IW4x32X64_Stub_ActorPlayer2();
  void IW4x32X64_Stub_Stride1();
  void IW4x32X64_Stub_Stride2();
  void IW4x32X64_Stub_Stride3();
  void IW4x32X64_Stub_Corpse1();
  void IW4x32X64_Stub_Corpse2();
  void IW4x32X64_Stub_Corpse3();
  void IW4x32X64_Stub_Corpse4();
}

static_assert(Game::MAX_CLIENTS == IW4x32X64::PLAYERS, "the DLL's slot count is the engine tables' player count");
static_assert(Game::STOCK_CLIENTS == IW4x32X64::STOCK_PLAYERS, "");

namespace Components
{
  namespace
  {
    using namespace IW4x32X64;

    // The cells the wide stubs of IW4x32X64.asm read, in the order of the generated LAYOUT_CELLS (the name
    // check below is that order's proof); `where` is the extern "C" global of this file.
    struct Cell
    {
      const char* hook;
      void* where;
      std::size_t size;
    };

    const std::array<Cell, std::size(LAYOUT_CELLS)>& Cells()
    {
      static constexpr std::array<Cell, std::size(LAYOUT_CELLS)> CELLS = {{
        {"bound_archive_gclient_read", &IW4x32X64_Cell_archive_read, sizeof(IW4x32X64_Cell_archive_read)},
        {"bound_archive_gclient_write", &IW4x32X64_Cell_archive_write, sizeof(IW4x32X64_Cell_archive_write)},
        {"bound_scr_clientnum_le", &IW4x32X64_Cell_scr_clientnum_le, sizeof(IW4x32X64_Cell_scr_clientnum_le)},
        {"bound_scr_spectate_client", &IW4x32X64_Cell_scr_spectate, sizeof(IW4x32X64_Cell_scr_spectate)},
        {"cl_layout_corpse_1", &IW4x32X64_Cell_corpse_base, sizeof(IW4x32X64_Cell_corpse_base)},
        {"cl_layout_corpse_2", &IW4x32X64_Cell_corpse_base, sizeof(IW4x32X64_Cell_corpse_base)},
        {"cl_layout_corpse_3", &IW4x32X64_Cell_corpse_base, sizeof(IW4x32X64_Cell_corpse_base)},
        {"cl_layout_corpse_4", &IW4x32X64_Cell_corpse_base, sizeof(IW4x32X64_Cell_corpse_base)},
        {"cl_layout_crosshair_hit", &IW4x32X64_Cell_crosshair_hit, sizeof(IW4x32X64_Cell_crosshair_hit)},
        {"cl_layout_player_1", &IW4x32X64_Cell_player_ent, sizeof(IW4x32X64_Cell_player_ent)},
        {"compass_corpse_actor", &IW4x32X64_Cell_corpse_actor, sizeof(IW4x32X64_Cell_corpse_actor)},
        {"compass_player_actor_1", &IW4x32X64_Cell_actor_player, sizeof(IW4x32X64_Cell_actor_player)},
        {"compass_player_actor_2", &IW4x32X64_Cell_actor_player, sizeof(IW4x32X64_Cell_actor_player)},
        {"compass_stride_n_ccf47", &IW4x32X64_Cell_stride_n, sizeof(IW4x32X64_Cell_stride_n)},
        {"compass_stride_n_cea12", &IW4x32X64_Cell_stride_n, sizeof(IW4x32X64_Cell_stride_n)},
        {"compass_stride_n_ceba6", &IW4x32X64_Cell_stride_n, sizeof(IW4x32X64_Cell_stride_n)},
        {"layout_body_clone", &IW4x32X64_Cell_body_clone, sizeof(IW4x32X64_Cell_body_clone)},
        {"layout_free_client_loop", &IW4x32X64_Cell_free_client_loop, sizeof(IW4x32X64_Cell_free_client_loop)},
      }};
      static_assert(CELLS.size() == std::size(LAYOUT_CELLS), "layout cells: the DLL and the generated tables differ");
      return CELLS;
    }

    // The profile for sv_maxclients: the smallest PROFILES row that covers it (the dvar itself clamps to
    // PLAYERS, so the last row takes everything above it).
    int ProfileCount(const int slots)
    {
      for (const auto p : PROFILES)
      {
        if (slots <= p)
        {
          return p;
        }
      }
      return PLAYERS;
    }

    std::uint8_t* g_Region[REGION_COUNT];
    // What a dual site holds in the layout given.
    const std::uint8_t* DualBytes(const Patch& p, const bool wide, const bool narrow)
    {
      return !wide ? p.stock : narrow ? p.narrow : p.ours;
    }

    int* g_ClampedClients = nullptr; // min(level.maxclients, 18), read by the CLAMPS sites
    bool g_Wide = false;      // the dual sites carry our bytes
    bool g_Narrow = false;    // ... those of a server of 19 to 32 slots: the entity layout v3.0 to v3.6 have
    int g_LiveCount = STOCK_PLAYERS; // the profile the wide walks stop at (0x298-loop counts)
    bool g_CellsChecked = false; // g_Cells() was matched against LAYOUT_CELLS once
    bool g_Applied = false;   // the tables are in the image
    HANDLE g_ClientLog = nullptr; // client.log, appended to (client only)

    // An operand a component moved to an array of its own afterwards, by
    // RetargetedOperand(). The claiming happens while the components load, one
    // after the other, and VerifyAfterLoad() is the only reader once they are
    // done, so the list needs no lock.
    //
    struct Retargeted
    {
      std::uint64_t va;
      std::uint64_t to;
    };

    std::vector<Retargeted> g_Retargeted;

    // Terminates the program and displays an error message if the game image does not match the build's engine
    // tables.
    [[noreturn]] void Refuse(const std::string& what)
    {
      // A half-patched image corrupts memory without a word; stop before the game runs instead.
      const auto msg = "IW4x-32: the game image does not match this build's x64 engine tables - " + what +
                       "\nUse the iw4x.exe this build was made for (or a matching IW4x-32 build).";
      OutputDebugStringA(msg.c_str());
      std::fprintf(stderr, "%s\n", msg.c_str());
      std::fflush(stderr);
      std::printf("%s\n", msg.c_str());
      std::fflush(stdout);
      if (!Dedicated::IsEnabled())
      {
        MessageBoxA(nullptr, msg.c_str(), "IW4x-32", MB_ICONERROR | MB_OK);
      }
      ExitProcess(1);
    }

    // Writes data to a specified memory address, changes memory protection, copies the bytes, restores protection,
    // and flushes the cache.
    void Write(std::uint64_t va, const void* bytes, std::size_t size)
    {
      auto* place = reinterpret_cast<void*>(va);
      DWORD old = 0;
      VirtualProtect(place, size, PAGE_EXECUTE_READWRITE, &old);
      std::memcpy(place, bytes, size);
      VirtualProtect(place, size, old, &old);
      FlushInstructionCache(GetCurrentProcess(), place, size);
    }

    // Compares a memory location with a provided byte array to check for an exact match.
    bool Holds(std::uint64_t va, const std::uint8_t* bytes, std::size_t size)
    {
      return std::memcmp(reinterpret_cast<const void*>(va), bytes, size) == 0;
    }

    // Reads a 32-bit integer displacement value from the provided operand structure.
    std::int32_t ReadDisp(const Operand& op)
    {
      std::int32_t disp;
      std::memcpy(&disp, reinterpret_cast<const void*>(op.va + op.dispAt), sizeof(disp));
      return disp;
    }

    // Where a stock address lives once the regions moved: the first region holding it (an inner region such as
    // cg.scores wins over cg around it), its grown bytes inserted at the region's split; outside them, itself.
    std::uint64_t Map(const std::uint64_t a)
    {
      for (int i = 0; i < REGION_COUNT; ++i)
      {
        const auto& r = REGIONS[i];
        if (a >= r.lo && a < r.lo + r.stockSize)
        {
          auto off = a - r.lo;
          if (off >= r.split)
          {
            off += r.size - r.stockSize;
          }
          return reinterpret_cast<std::uint64_t>(g_Region[i]) + off;
        }
      }
      return a;
    }

    // One block for every region, above the image and inside rel32 reach of all of its code: a RIP-relative
    // operand must reach it and an image-relative one ([reg + reg + rva32]) must hold its offset in 31 bits.
    std::uint8_t* AllocateRegions(std::size_t size)
    {
      const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(IMAGE_BASE);
      const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(IMAGE_BASE + dos->e_lfanew);
      const std::uint64_t end = IMAGE_BASE + nt->OptionalHeader.SizeOfImage;
      constexpr std::uint64_t granule = 0x10000;

      for (auto at = (end + granule - 1) & ~(granule - 1); at + size < IMAGE_BASE + 0x7FF00000ULL; at += granule)
      {
        if (auto* p = VirtualAlloc(reinterpret_cast<void*>(at), size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
        {
          return static_cast<std::uint8_t*>(p);
        }
      }

      return nullptr;
    }

    // Validates and updates various game memory locations to point to newly allocated and copied data structures.
    void Apply()
    {
      // 1. Every site holds the stock bytes, or nothing is written.
      for (const auto& op : OPERANDS)
      {
        if (ReadDisp(op) != op.disp)
        {
          Refuse(std::format("operand at {:#x} (into {}) is not the stock displacement", op.va, REGIONS[op.region].name));
        }
      }
      for (const auto& p : PATCHES)
      {
        if (!Holds(p.va, p.stock, p.len))
        {
          Refuse(std::format("site {} at {:#x} is not the stock bytes", p.name, p.va));
        }
      }
      for (const auto& h : HOOKS)
      {
        if (!Holds(h.va, h.stock, h.len))
        {
          Refuse(std::format("hook site {} at {:#x} is not the stock bytes", h.name, h.va));
        }
      }
      for (const auto& c : CLAMPS)
      {
        std::int32_t disp;
        std::memcpy(&disp, reinterpret_cast<const void*>(c.va + c.dispAt), sizeof(disp));
        if (disp != c.disp)
        {
          Refuse(std::format("clamp site at {:#x} is not the stock displacement", c.va));
        }
      }

      // 2. The grown arrays: one block, each region 64-byte aligned, the stock contents copied over.
      std::size_t total = 0;
      std::size_t offset[REGION_COUNT];
      for (int i = 0; i < REGION_COUNT; ++i)
      {
        offset[i] = total;
        total += (REGIONS[i].size + 63) & ~std::size_t(63);
      }
      const auto clampAt = total;
      total += 64;

      auto* block = AllocateRegions(total);
      if (!block)
      {
        Refuse(std::format("no room for {} bytes of player arrays within reach of the image", total));
      }

      g_ClampedClients = reinterpret_cast<int*>(block + clampAt);
      *g_ClampedClients = STOCK_PLAYERS;
      for (const auto& c : CLAMPS)
      {
        const auto disp = reinterpret_cast<std::int64_t>(g_ClampedClients) - static_cast<std::int64_t>(c.va + c.len);
        if (disp != static_cast<std::int32_t>(disp))
        {
          Refuse(std::format("clamp site at {:#x} cannot reach its count", c.va));
        }
        const auto value = static_cast<std::int32_t>(disp);
        Write(c.va + c.dispAt, &value, sizeof(value));
      }

      for (int i = 0; i < REGION_COUNT; ++i)
      {
        const auto& r = REGIONS[i];
        g_Region[i] = block + offset[i];
        std::memcpy(g_Region[i], reinterpret_cast<const void*>(r.lo), r.split);
        std::memcpy(g_Region[i] + r.split + (r.size - r.stockSize), reinterpret_cast<const void*>(r.lo + r.split), r.stockSize - r.split);
      }

      // 3. Every operand into a region now reaches the same byte of the new array.
      for (const auto& op : OPERANDS)
      {
        const auto& region = REGIONS[op.region];
        const std::uint64_t target = op.rip >= 2 ? op.foldBase + static_cast<std::int64_t>(op.disp)
                                   : op.rip ? op.va + op.len + static_cast<std::int64_t>(op.disp)
                                            : IMAGE_BASE + static_cast<std::uint32_t>(op.disp);
        const auto base = reinterpret_cast<std::uint64_t>(g_Region[op.region]);
        // a loop's end pointer past the array moves with the array's end
        const auto moved = op.end == 1 ? base + region.size + (target - (region.lo + region.stockSize))
                         : op.end == 2 ? base + (target - region.lo)
                                       : Map(target);
        // rip 3: the register holds the moved foldBase (its own lea is an operand)
        const std::int64_t disp = op.rip == 3 ? static_cast<std::int64_t>(moved - Map(op.foldBase))
                                : op.rip == 2 ? static_cast<std::int64_t>(moved - op.foldBase)
                                : op.rip ? static_cast<std::int64_t>(moved - (op.va + op.len))
                                         : static_cast<std::int64_t>(moved - IMAGE_BASE);
        if (disp != static_cast<std::int32_t>(disp) || (!op.rip && disp < 0))
        {
          Refuse(std::format("operand at {:#x} cannot reach the moved {}", op.va, region.name));
        }

        const auto value = static_cast<std::int32_t>(disp);
        Write(op.va + op.dispAt, &value, sizeof(value));
      }

      // 4. The slot count where the image hard-codes it; the layout rows wait for SetLayout().
      for (const auto& p : PATCHES)
      {
        if (!p.dual)
        {
          Write(p.va, p.ours, p.len);
        }
      }

      // 5. The game's own pointers in this DLL follow the arrays.
      Game::svs_clients = reinterpret_cast<Game::client_s*>(g_Region[REGION_SVS_CLIENTS]);
      Game::level_bgs = reinterpret_cast<Game::bgs_t*>(g_Region[REGION_LEVEL_BGS]);
      Game::cgArray = reinterpret_cast<Game::cg_s*>(g_Region[REGION_CG]);
      Game::cgClientInfo = reinterpret_cast<Game::clientInfo_t*>(Map(reinterpret_cast<std::uint64_t>(Game::cgClientInfo)));
      Game::s_compassActors = reinterpret_cast<Game::CompassActor*>(g_Region[REGION_COMPASS_ACTORS]);

      g_Applied = true;
    }

    // Session users[] and the per-client net stats keep 18 rows (nothing in them is needed above slot 17):
    // their accessors answer "no user" for a higher slot instead of reading past the array.
    constexpr auto SESSION_USERS = 0x238;
    constexpr auto SESSION_USER_SIZE = 0x38;

    // Retrieves a user ID for a given slot, returning zero if the slot index is out of bounds.
    std::uint64_t Session_GetXuidForSlot_Hk(std::uint8_t* session, int slot)
    {
      if (static_cast<unsigned>(slot) >= static_cast<unsigned>(STOCK_PLAYERS))
      {
        return 0;
      }

      auto* user = session + slot * SESSION_USER_SIZE;
      return user[SESSION_USERS] ? *reinterpret_cast<std::uint64_t*>(user + SESSION_USERS + 8) : 0;
    }

    // Retrieves the active status byte for a given player slot, returning zero if the slot index is out of bounds.
    std::uint8_t Session_SlotActive_Hk(std::uint8_t* session, int slot)
    {
      if (static_cast<unsigned>(slot) >= static_cast<unsigned>(STOCK_PLAYERS))
      {
        return 0;
      }

      return session[slot * SESSION_USER_SIZE + SESSION_USERS];
    }

    // Checks if the session slot at the given index has a specific state value of 2.
    bool Session_SlotStateIs2_Hk(std::uint8_t* session, int slot)
    {
      if (static_cast<unsigned>(slot) >= static_cast<unsigned>(STOCK_PLAYERS))
      {
        return false;
      }

      return *reinterpret_cast<int*>(session + slot * SESSION_USER_SIZE + SESSION_USERS + 0x14) == 2;
    }

    // 0x1402414B0: the totals for everyone, the 8-deep history only for clients < 18 (it has 18 rows).
    void NetStats_Client_Hk(int client, int bytes, int msec)
    {
      auto& count = *reinterpret_cast<int*>(0x14650C260);
      auto& total = *reinterpret_cast<int*>(0x14650C264);
      ++count;
      total += msec;

      if (static_cast<unsigned>(client) >= static_cast<unsigned>(STOCK_PLAYERS))
      {
        return;
      }

      auto& head = *reinterpret_cast<std::uint32_t*>(0x14650BDC0 + client * 0x44);
      const auto row = (head & 7) + client * 0x11;
      reinterpret_cast<int*>(0x14650BDA0)[row] = msec;
      reinterpret_cast<int*>(0x14650BD80)[row] = bytes;
      ++head;
    }

    // The lobby party keeps 18 members: the server's calls with a client number pass slots < 18 through and
    // answer the stock "no such member" for the others.
    bool SlotHasPartyRow(int slot)
    {
      return static_cast<unsigned>(slot) < static_cast<unsigned>(STOCK_PLAYERS);
    }

    // Answers for a slot past the party's 18 rows with 1, as the game does when there is no member.
    int Party_MemberValue_Hk(void* party, int slot)
    {
      // the callers fall back to 1 when they have no member
      return SlotHasPartyRow(slot) ? reinterpret_cast<int(*)(void*, int)>(0x14010A3E0)(party, slot) : 1;
    }

    // Calls the game's own function only for a slot that has a party row.
    void Party_MemberScore_Hk(void* party, int slot, int a, int b)
    {
      if (SlotHasPartyRow(slot)) reinterpret_cast<void(*)(void*, int, int, int)>(0x140111C20)(party, slot, a, b);
    }

    // Asks the game for a member's address only when the slot has a party row, otherwise false.
    bool Party_MemberAddress_Hk(void* party, int slot, void* out)
    {
      return SlotHasPartyRow(slot) && reinterpret_cast<bool(*)(void*, int, void*)>(0x140109DC0)(party, slot, out);
    }

    // Calls the game's own function only for a slot that has a party row.
    void Party_MemberSet_Hk(void* party, int slot, int value)
    {
      if (SlotHasPartyRow(slot)) reinterpret_cast<void(*)(void*, int, int)>(0x140112B00)(party, slot, value);
    }

    // Removes a party member only when the slot has a party row.
    void Party_RemoveMember_Hk(void* party, int slot, bool a, void* b)
    {
      if (SlotHasPartyRow(slot)) reinterpret_cast<void(*)(void*, int, bool, void*)>(0x140110F70)(party, slot, a, b);
    }

    // Diagnostics never take the CRT's stdout lock: a thread stuck inside printf would hold it and silence them.
    void Out(const char* fmt, ...)
    {
      char buf[1024];
      va_list ap;
      va_start(ap, fmt);
      const int n = std::vsnprintf(buf, sizeof(buf), fmt, ap);
      va_end(ap);
      DWORD written = 0;
      const auto len = static_cast<DWORD>(std::min(n, static_cast<int>(sizeof(buf) - 1)));
      if (n > 0) WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), buf, len, &written, nullptr);
      // IW4x-32: the client's stdout goes nowhere under the live test's Wine desktop: client.log as well
      if (n > 0 && g_ClientLog) WriteFile(g_ClientLog, buf, len, &written, nullptr);
    }

    void PrintCallerFrames(const char* what, unsigned code);

    // Retrieves and caches the base address of the loaded module.
    std::uint64_t DllBase()
    {
      static std::uint64_t base = 0;
      if (!base)
      {
        HMODULE module = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&DllBase), &module);
        base = reinterpret_cast<std::uint64_t>(module);
      }
      return base;
    }

    // Calculates the size of the loaded DLL by reading the image size from the PE header.
    std::uint64_t DllSize()
    {
      const auto base = DllBase();
      if (!base) return 0;
      const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
      return reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew)->OptionalHeader.SizeOfImage;
    }

    // Prints the first 32 stack values if they fall within specific memory ranges.
    void PrintStackCode(const std::uint64_t* sp)
    {
      Out("iw4x32:   stack code:");
      // not past the end of the stack: a worker's is shallow, and reading beyond it faulted in here, so the report
      // of the crash itself was lost. By memory region, as sp may be another thread's.
      MEMORY_BASIC_INFORMATION mbi{};
      std::uint64_t limit = 0;
      if (VirtualQuery(sp, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT)
      {
        const auto end = reinterpret_cast<std::uint64_t>(mbi.BaseAddress) + mbi.RegionSize;
        limit = std::min<std::uint64_t>(1024, (end - reinterpret_cast<std::uint64_t>(sp)) / sizeof(*sp));
      }
      for (std::uint64_t i = 0, n = 0; i < limit && n < 32; ++i)
      {
        if (sp[i] >= IMAGE_BASE + 0x1000 && sp[i] < IMAGE_BASE + 0x361000)
        {
          Out(" %llX", sp[i]);
          ++n;
        }
        else if (sp[i] >= DllBase() + 0x1000 && sp[i] < DllBase() + DllSize())
        {
          Out(" dll+%llX", sp[i] - DllBase());
          ++n;
        }
      }
      Out("\n");
      
    }

    // A crash in the image says where: dedicated x64 servers write no minidump of their own (no Sentry DSN), so
    // the first faults are printed to the console with the image-relative address and the code addresses on the
    // stack. It only reads; the exception goes on to the game's own handlers.
    LONG CALLBACK FaultLogger(EXCEPTION_POINTERS* info)
    {
      static volatile LONG printed = 0;
      const auto code = info->ExceptionRecord->ExceptionCode;
      // everything but the routine ones: thread names, debug strings, C++ throws (handled), the game's own float
      // and integer overflow traps (Exception.cpp continues those)
      if (code == 0x406D1388 || code == 0x40010006 || code == 0x4001000A ||
          code == STATUS_INTEGER_OVERFLOW || code == STATUS_FLOAT_OVERFLOW)
      {
        return EXCEPTION_CONTINUE_SEARCH;
      }
      if (InterlockedIncrement(&printed) > 8)
      {
        return EXCEPTION_CONTINUE_SEARCH;
      }

      // first, with almost no stack: a stack overflow leaves the handler very little room
      {
        char line[80] = "iw4x32: exception ";
        int n = 18;
        const auto hex = [&](std::uint64_t v, int digits)
        {
          for (int d = digits - 1; d >= 0; --d) line[n++] = "0123456789ABCDEF"[(v >> (d * 4)) & 15];
        };
        hex(code, 8);
        for (const char ch : {' ', 'a', 't', ' '}) line[n++] = ch;
        hex(info->ContextRecord->Rip, 12);
        for (const char ch : {' ', 's', 'p', ' '}) line[n++] = ch;
        hex(info->ContextRecord->Rsp, 12);
        line[n++] = '\n';
        DWORD written = 0;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, n, &written, nullptr);
        if (g_ClientLog) WriteFile(g_ClientLog, line, n, &written, nullptr);
      }
      if (code == EXCEPTION_STACK_OVERFLOW)
      {
        return EXCEPTION_CONTINUE_SEARCH;
      }

      const auto* c = info->ContextRecord;
      const auto* r = info->ExceptionRecord;
      Out("iw4x32: fault %08lX at rip %llX (%s), %s %llX\n", code, c->Rip,
                  c->Rip >= IMAGE_BASE && c->Rip < IMAGE_BASE + 0x10000000 ? "game image" : "outside the image",
                  r->NumberParameters > 0 && r->ExceptionInformation[0] ? "writing" : "reading",
                  r->NumberParameters > 1 ? static_cast<unsigned long long>(r->ExceptionInformation[1]) : 0ULL);
      Out("iw4x32:   rax %llX rbx %llX rcx %llX rdx %llX rsi %llX rdi %llX rbp %llX rsp %llX\n", c->Rax, c->Rbx,
                  c->Rcx, c->Rdx, c->Rsi, c->Rdi, c->Rbp, c->Rsp);
      Out("iw4x32:   r8 %llX r9 %llX r10 %llX r11 %llX r12 %llX r13 %llX r14 %llX r15 %llX\n", c->R8, c->R9,
                  c->R10, c->R11, c->R12, c->R13, c->R14, c->R15);
      Out("iw4x32:   regions svs %p gclients %p bgs %p sorted %p\n", g_Region[0], g_Region[1], g_Region[2], g_Region[3]);
      PrintStackCode(reinterpret_cast<const std::uint64_t*>(c->Rsp));

      // the exact frames: unwind from the faulting context with the image's .pdata
      CONTEXT u = *c;
      Out("iw4x32:   frames:");
      for (int depth = 0; depth < 24 && u.Rip; ++depth)
      {
        const auto rip = u.Rip;
        Out(rip >= DllBase() && rip < DllBase() + DllSize() ? " dll+%llX" : " %llX",
                    rip >= DllBase() && rip < DllBase() + DllSize() ? rip - DllBase() : rip);
        DWORD64 imageBase = 0;
        auto* fn = RtlLookupFunctionEntry(rip, &imageBase, nullptr);
        if (!fn)
        {
          u.Rip = *reinterpret_cast<DWORD64*>(u.Rsp);   // a leaf: the return address is on top
          u.Rsp += 8;
          continue;
        }
        void* handlerData = nullptr;
        DWORD64 establisher = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, rip, fn, &u, &handlerData, &establisher, nullptr);
      }
      Out("\n");
      
      return EXCEPTION_CONTINUE_SEARCH;
    }

    // __report_gsfailure (0x1402FC1A4): a stack cookie check failed - an array on a game function's stack overran.
    // The process ends with __fastfail, which no exception handler sees; say which functions were on the stack.
    void ReportGsFailure_Hk(std::uint64_t cookie)
    {
      Out("iw4x32: stack cookie check failed (cookie %llX): a stack array overran in the game image\n", cookie);
      std::uint64_t marker = 0;
      PrintStackCode(&marker);
      ExitProcess(3);
    }

    // Watchdog: a server frame counter the main thread bumps; a thread checks it each second and, when it stops,
    // prints where the main thread is. A stalled or spinning server says where it is instead of vanishing.
    volatile LONG g_Frames = 0;
    HANDLE g_MainThread = nullptr;
    volatile LONG g_MainFrames = 0; // the game's own loop: it turns without a map too

    // The processor time this process has used, in milliseconds.
    std::uint64_t ProcessCpuMs()
    {
      FILETIME a, b, k{}, u{};
      GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u);
      return ((static_cast<std::uint64_t>(k.dwHighDateTime) << 32 | k.dwLowDateTime) +
              (static_cast<std::uint64_t>(u.dwHighDateTime) << 32 | u.dwLowDateTime)) / 10000;
    }

    // Where every other thread of this process is.
    void ReportThreads()
    {
      const auto snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
      if (snap == INVALID_HANDLE_VALUE) return;
      THREADENTRY32 te{sizeof(te)};
      for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
      {
        if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
        const auto h = OpenThread(THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
        if (!h) continue;
        CONTEXT c{};
        c.ContextFlags = CONTEXT_FULL;
        if (SuspendThread(h) != static_cast<DWORD>(-1))
        {
          const bool got = GetThreadContext(h, &c) != FALSE;
          ResumeThread(h); // before printing: the thread may hold a lock the printing needs
          if (got)
          {
            Out("iw4x32: thread %lu rip %llX rsp %llX\n", te.th32ThreadID, c.Rip, c.Rsp);
            PrintStackCode(reinterpret_cast<const std::uint64_t*>(c.Rsp));
          }
        }
        CloseHandle(h);
      }
      CloseHandle(snap);
    }

    // A dedicated server that stopped before its first frame (one run on 2026-12-26: silent, no processor time, no
    // map; not seen again in 228 starts, cause not proven) never comes back by itself. A slow start uses the processor and is left alone. After a
    // minute of nothing it says where every thread is; after another it ends, so that whatever runs it starts it anew.
    // Returns true while the start is still being watched.
    bool WatchStart()
    {
      static std::uint64_t used = 0;
      static int idle = 0;
      if (!Dedicated::IsEnabled() || g_MainFrames) return false;

      const auto now = ProcessCpuMs();
      idle = now - used < 20 ? idle + 1 : 0; // called once a second
      used = now;
      if (idle == 60)
      {
        Out("iw4x32: this server stopped while starting, 60 s without a sign of life\n");
        ReportThreads();
      }
      if (idle >= 120)
      {
        Out("iw4x32: still nothing - ending, so that it can be started again\n");
        TerminateProcess(GetCurrentProcess(), 3); // no clean exit: that waits for the threads that are stuck
      }
      return true;
    }

    // Periodically checks client connection status and reports thread context when the game appears stalled.
    DWORD WINAPI Watchdog(LPVOID)
    {
      LONG last = -1;
      int still = 0, reports = 0, beat = 0;
      while (reports < 12)
      {
        Sleep(1000);
        if (WatchStart()) continue;
        const auto now = g_Frames;
        if (now == 0) continue;           // not running frames yet
        if (++beat % 10 == 0 && Dedicated::IsEnabled())
        {
          int active = 0;
          for (int i = 0; i < *Game::svs_clientCount && i < PLAYERS; ++i)
            if (Game::svs_clients[i].header.state >= Game::CS_CONNECTED) ++active;
          Out("iw4x32: alive, frame %ld, %d clients connected\n", now, active);
          
        }
        still = now == last ? still + 1 : 0;
        last = now;
        // a client loading a map stalls for seconds on purpose: say where it is at 3, 10 and 30 s of one stall
        if ((still == 3 || still == 10 || still == 30) && g_MainThread)
        {
          ++reports;
          CONTEXT c{};
          c.ContextFlags = CONTEXT_FULL;
          SuspendThread(g_MainThread);
          GetThreadContext(g_MainThread, &c);
          Out("iw4x32: frame stalled %d s at frame %ld: main thread rip %llX rsp %llX rax %llX rcx %llX rdx %llX\n",
                      still, now, c.Rip, c.Rsp, c.Rax, c.Rcx, c.Rdx);
          PrintStackCode(reinterpret_cast<const std::uint64_t*>(c.Rsp));
          ResumeThread(g_MainThread);
        }
      }
      return 0;
    }

    // How full the engine's 2048 entities are, and of what: a match ends when they run out.
    void PrintEntities()
    {
      if ((*Game::sv_maxclients)->current.integer <= 32) return;

      std::unordered_map<unsigned int, int> kinds;
      int used = 0, sent = 0;
      for (int i = 0; i < Game::level->num_entities; ++i)
      {
        const auto& ent = Game::g_entities[i];
        const auto* const raw = reinterpret_cast<const std::uint8_t*>(&ent);
        if (!ent.classname) continue;
        ++used;
        ++kinds[ent.classname];
        if (raw[0x100] && !(raw[0x102] & 1)) ++sent; // linked, and not kept from the clients
      }

      std::vector<std::pair<int, unsigned int>> most;
      for (const auto& [name, n] : kinds) most.emplace_back(n, name);
      std::sort(most.rbegin(), most.rend());
      std::string list;
      for (std::size_t i = 0; i < most.size() && i < 6; ++i)
      {
        const auto* const name = Game::SL_ConvertToString(static_cast<Game::scr_string_t>(most[i].second));
        list += std::format(",{}:{}", name ? name : "?", most[i].first);
      }
      Out("IW4X32_ENTITIES;used=%d/2048;sent=%d;rows=%d%s\n", used, sent, Game::level->num_entities, list.data());
    }

    // A test aid, off unless the command line says `iw4x32_sampler N`: from N seconds after the start it looks 30 s
    // long, about 700 times a second, at where the four busiest threads are, and prints the addresses it met. Code
    // outside the game and this DLL (the driver, Windows) counts for the DLL or game function that called it.
    DWORD WINAPI Sampler(LPVOID delay)
    {
      struct Thread { HANDLE handle; DWORD id; std::uint64_t cpu; std::unordered_map<std::uint64_t, int> self, below; int seen; };
      const auto threads = []
      {
        std::vector<Thread> list;
        const auto snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        THREADENTRY32 te{sizeof(te)};
        for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
        {
          if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
          const auto h = OpenThread(THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
          if (h) list.push_back({h, te.th32ThreadID, 0, {}, {}, 0});
        }
        CloseHandle(snap);
        return list;
      };
      const auto cpu = [](const HANDLE h)
      {
        FILETIME a, b, k{}, u{};
        GetThreadTimes(h, &a, &b, &k, &u);
        return (static_cast<std::uint64_t>(k.dwHighDateTime) << 32 | k.dwLowDateTime) +
               (static_cast<std::uint64_t>(u.dwHighDateTime) << 32 | u.dwLowDateTime);
      };
      Sleep(static_cast<DWORD>(reinterpret_cast<std::uintptr_t>(delay)) * 1000);
      auto list = threads();
      for (auto& t : list) t.cpu = cpu(t.handle);
      Sleep(3000);
      for (auto& t : list) t.cpu = cpu(t.handle) - t.cpu;
      std::sort(list.begin(), list.end(), [](const Thread& a, const Thread& b) { return a.cpu > b.cpu; });
      if (list.size() > 4) list.resize(4);
      for (auto& t : list) { t.self.reserve(20000); t.below.reserve(20000); }

      const auto game = reinterpret_cast<std::uint64_t>(GetModuleHandleA(nullptr));
      const auto ours = [game](const std::uint64_t a)
      {
        return (a >= DllBase() + 0x1000 && a < DllBase() + DllSize()) || (a >= game + 0x1000 && a < game + 0x380000);
      };
      const auto begin = GetTickCount64(), first = static_cast<std::uint64_t>(g_Frames);
      timeBeginPeriod(1);
      while (GetTickCount64() - begin < 30000)
      {
        for (auto& t : list)
        {
          CONTEXT c{};
          c.ContextFlags = CONTEXT_CONTROL;
          std::uint64_t at = 0, stack[96];
          SIZE_T got = 0;
          if (SuspendThread(t.handle) == static_cast<DWORD>(-1)) continue;
          if (GetThreadContext(t.handle, &c))
          {
            at = c.Rip;      // nothing between here and ResumeThread may take a lock the thread could hold
            if (!ours(at)) ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(c.Rsp), stack, sizeof(stack), &got);
          }
          ResumeThread(t.handle);
          if (!at) continue;
          ++t.seen;
          if (ours(at)) { ++t.self[at]; continue; }
          for (std::size_t i = 0; i < got / 8; ++i)
          {
            if (ours(stack[i])) { ++t.below[stack[i]]; break; }
          }
        }
        Sleep(1);
      }
      timeEndPeriod(1);
      Out("IW4X32_SAMPLER;frames=%llu;dll=%llX\n", static_cast<std::uint64_t>(g_Frames) - first, DllBase());
      for (std::size_t n = 0; n < list.size(); ++n)
      {
        const auto& t = list[n];
        Out("IW4X32_SAMPLER_THREAD;%u;cpu=%u%%;samples=%d\n", static_cast<unsigned>(n), static_cast<unsigned>(t.cpu / 300000), t.seen);
        for (int kind = 0; kind < 2; ++kind)
        {
          for (const auto& [at, count] : kind ? t.below : t.self)
          {
            const bool dll = at >= DllBase() && at < DllBase() + DllSize();
            Out("IW4X32_SAMPLER_AT;%u;%s;%s%llX;%d\n", static_cast<unsigned>(n), kind ? "below" : "self", dll ? "dll+" : "", dll ? at - DllBase() : at, count);
          }
        }
      }
      Out("IW4X32_SAMPLER_END\n");
      return 0;
    }

    // the image's other __fastfail reporters (security / range-check failures) and the DLL's own abort paths
    void ReportSecurityFailure_Hk(unsigned code)
    {
      Out("iw4x32: security failure %u in the game image (a fastfail)\n", code);
      std::uint64_t marker = 0;
      PrintStackCode(&marker);
      ExitProcess(3);
    }

    // Reports an array range check failure, prints the call stack, and terminates the process.
    void ReportRangeFailure_Hk()
    {
      Out("iw4x32: array range check failure (a fastfail)\n");
      PrintCallerFrames("range check failure", 8);
      ExitProcess(3);
    }

    // Prints a message and captures the current call stack upon an abort event.
    void OnAbort(int)
    {
      Out("iw4x32: abort() in the DLL\n");
      std::uint64_t marker = 0;
      PrintStackCode(&marker);
    }

    // Terminates the process after printing a message and the current stack code.
    void OnTerminate()
    {
      Out("iw4x32: std::terminate (an uncaught C++ exception)\n");
      std::uint64_t marker = 0;
      PrintStackCode(&marker);
      ExitProcess(3);
    }

    // Who ends the process: kernel32's TerminateProcess / ExitProcess print the caller's frames first, then go
    // straight to ntdll (the hook replaces their first bytes, so there is no original to return to).
    void PrintCallerFrames(const char* what, unsigned code)
    {
      void* frames[32] = {};
      const auto n = RtlCaptureStackBackTrace(1, 32, frames, nullptr);
      Out("iw4x32: %s(%u) called; frames:", what, code);
      for (USHORT i = 0; i < n; ++i)
      {
        const auto a = reinterpret_cast<std::uint64_t>(frames[i]);
        if (a >= DllBase() && a < DllBase() + DllSize()) Out(" dll+%llX", a - DllBase());
        else Out(" %llX", a);
      }
      Out("\n");
      
    }

    using NtTerminateProcess_t = LONG(NTAPI*)(HANDLE, LONG);
    using RtlExitUserProcess_t = void(NTAPI*)(ULONG);

    // Intercepts process termination calls to print caller frames if the target process is the current process.
    BOOL WINAPI TerminateProcess_Hk(HANDLE process, UINT code)
    {
      if (process == GetCurrentProcess() || GetProcessId(process) == GetCurrentProcessId())
      {
        PrintCallerFrames("TerminateProcess", code);
      }
      static const auto nt = reinterpret_cast<NtTerminateProcess_t>(GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtTerminateProcess"));
      return nt(process, static_cast<LONG>(code)) >= 0;
    }

    // Calls the system's exit process function after printing the caller frames.
    void WINAPI ExitProcess_Hk(UINT code)
    {
      PrintCallerFrames("ExitProcess", code);
      static const auto rtl = reinterpret_cast<RtlExitUserProcess_t>(GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlExitUserProcess"));
      rtl(code);
    }

    // SV_InitGameProgs -> G_InitGame: pick the layout for this map before the game lays out its entities.
    using G_InitGame_t = void(*)(int, int, int, int, int, int);
    const auto G_InitGame = reinterpret_cast<G_InitGame_t>(0x14019CF70);

    // Initializes game settings, prints module information, sets server variables, and calls the base game
    // initialization.
    void G_InitGame_Hk(int levelTime, int randomSeed, int restart, int registerDvars, int savepersist, int arg6)
    {
      const auto slots = *Game::svs_clientCount;
      const auto wide = slots > STOCK_PLAYERS;

      IW4x32X64::SetLayout(wide, slots);
      *g_ClampedClients = std::min(slots, STOCK_PLAYERS);

      static bool announced = false;
      if (!announced)
      {
        announced = true;
        // where every module sits, so an address in a crash line names its module
        HMODULE mods[512];
        DWORD needed = 0;
        if (K32EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed))
        {
          for (DWORD i = 0; i < needed / sizeof(HMODULE) && i < 512; ++i)
          {
            MODULEINFO mi{};
            char name[MAX_PATH] = {};
            K32GetModuleInformation(GetCurrentProcess(), mods[i], &mi, sizeof(mi));
            K32GetModuleBaseNameA(GetCurrentProcess(), mods[i], name, sizeof(name));
            Out("iw4x32: module %p..%p %s\n", mi.lpBaseOfDll, static_cast<char*>(mi.lpBaseOfDll) + mi.SizeOfImage, name);
          }
        }
        Logger::Print("iw4x32: patched the stock iw4x.exe in memory: {} operands into {} grown arrays, {} sites, {} hooks "
                      "- up to {} players\n", std::size(OPERANDS), static_cast<int>(REGION_COUNT), std::size(PATCHES),
                      static_cast<int>(HOOK_COUNT), PLAYERS);
      }

      // the marker a client reads to know the entity layout before it draws a frame
      const auto marker = Game::Dvar_RegisterBool("sv_iw4x32", wide, Game::DVAR_SERVERINFO | Game::DVAR_ROM,
                                                  "IW4x-32 server: 1 = more than 18 slots, iw4x32 player/body layout");
      if (marker)
      {
        Game::Dvar_SetBool(marker, wide);
      }

      const auto count = Game::Dvar_RegisterInt("sv_iw4x32n", PLAYERS, 0, PLAYERS, Game::DVAR_SERVERINFO | Game::DVAR_ROM,
                                                "IW4x-32 server: the player count its entity layout is built for");
      if (count)
      {
        Game::Dvar_SetInt(count, slots <= NARROW_PLAYERS ? NARROW_PLAYERS : PLAYERS);
      }

      Logger::Print("iw4x32: {}-slot server - {}\n", slots,
                    wide ? "iw4x32 layout (more than 18 slots)" : "stock layout, every client can join");

      G_InitGame(levelTime, randomSeed, restart, registerDvars, savepersist, arg6);
    }
  }

  // Returns the boolean value of the g_Wide member variable.
  bool IW4x32X64::IsWide()
  {
    return g_Wide;
  }

  // Returns the player client numbers, using a stored array if the game has been modified, otherwise using the
  // game's default array.
  const int* IW4x32X64::UiPlayerClientNums() // IW4x-32
  {
    if (!g_Applied)
    {
      return Game::sharedUiInfo->playerClientNums; // the tables are not in: the stock array is the game's own
    }
    return reinterpret_cast<const int*>(g_Region[REGION_UI_PLAYER_CLIENT_NUMS]);
  }

  // Updates the module's internal state and writes layout bytes if the desired layout differs from the current
  // one; `slots` is sv_maxclients and picks the live profile (the smallest PROFILES row that covers it).
  void IW4x32X64::SetLayout(const bool wide, const int slots)
  {
    if (!g_Applied)
    {
      return;
    }

    // the live count: the smallest profile that covers sv_maxclients (over 128 the dvar clamps to the last
    // one); the arrays keep PLAYERS rows either way, the walk loops and the FreeEntity client refs stop here
    const int live = wide ? ProfileCount(slots) : STOCK_PLAYERS;
    const bool narrow = wide && live <= NARROW_PLAYERS;
    const bool layoutChanged = wide != g_Wide || narrow != g_Narrow;
    if (!layoutChanged && live == g_LiveCount)
    {
      return;
    }

    // the cells behind the wide stubs, paired with the generated LAYOUT_CELLS by name (checked once): a cell
    // the asm renamed, or a row this file lost, refuses the switch instead of letting a stub compare against
    // the wrong count
    if (!g_CellsChecked)
    {
      for (std::size_t i = 0; i < Cells().size(); ++i)
      {
        if (std::strcmp(Cells()[i].hook, LAYOUT_CELLS[i].hook) != 0)
        {
          Refuse(std::format("layout cell {}: the DLL holds it at slot {} of the generated order", Cells()[i].hook, i));
        }
      }
      g_CellsChecked = true;
    }

    for (std::size_t i = 0; i < Cells().size(); ++i)
    {
      const auto& cell = Cells()[i];
      const std::uint64_t value = !wide ? LAYOUT_CELLS[i].stock : narrow ? LAYOUT_CELLS[i].narrow : LAYOUT_CELLS[i].wide;
      Write(reinterpret_cast<std::uint64_t>(cell.where), &value, cell.size);
    }

    if (layoutChanged)
    {
      for (const auto& p : PATCHES)
      {
        if (p.dual)
        {
          // the site holds the other layout's bytes, or something else wrote over it
          if (!Holds(p.va, DualBytes(p, g_Wide, g_Narrow), p.len))
          {
            Refuse(std::format("site {} at {:#x} changed under the layout switch", p.name, p.va));
          }

          Write(p.va, DualBytes(p, wide, narrow), p.len);
        }
      }
    }

    IW4x32X64_LayoutClients = live;
    g_LiveCount = live;
    g_Wide = wide;
    g_Narrow = narrow;
  }

  // Remembers that another module now points this instruction at a new address, so VerifyAfterLoad accepts it.
  void IW4x32X64::RetargetedOperand(const std::uint64_t va, const std::uint64_t to)
  {
    for (auto& r : g_Retargeted)
    {
      if (r.va == va)
      {
        r.to = to; // claimed twice for the same site: the last word is the live one
        return;
      }
    }

    g_Retargeted.push_back({va, to});
  }

  // Verifies that operands and patches were not rewritten after the tables were loaded.
  void IW4x32X64::VerifyAfterLoad()
  {
    if (!g_Applied)
    {
      return;
    }

    for (const auto& op : OPERANDS)
    {
      const auto& region = REGIONS[op.region];
      const std::uint64_t target = op.rip == 3 ? Map(op.foldBase) + static_cast<std::int64_t>(ReadDisp(op))
                                 : op.rip == 2 ? op.foldBase + static_cast<std::int64_t>(ReadDisp(op))
                                 : op.rip ? op.va + op.len + static_cast<std::int64_t>(ReadDisp(op))
                                          : IMAGE_BASE + static_cast<std::uint32_t>(ReadDisp(op));

      // A component that moved this site to an array of its own said so, and
      // then it has to reach that array and no other address; a site nobody
      // claimed has to reach its region below.
      //
      bool claimed = false;
      for (const auto& r : g_Retargeted)
      {
        if (r.va != op.va)
        {
          continue;
        }

        if (target != r.to)
        {
          Refuse(std::format("operand at {:#x} reaches {:#x} rather than the {:#x} it was retargeted to",
                             op.va, target, r.to));
        }

        claimed = true;
        break;
      }

      if (claimed)
      {
        continue;
      }

      const auto lo = reinterpret_cast<std::uint64_t>(g_Region[op.region]);
      if (target < lo || target >= lo + region.size + (op.end ? 0x10000 : 0))
      {
        Refuse(std::format("operand at {:#x} was rewritten after the tables went in", op.va));
      }
    }

    for (const auto& p : PATCHES)
    {
      if (!Holds(p.va, p.dual ? DualBytes(p, g_Wide, g_Narrow) : p.ours, p.len))
      {
        Refuse(std::format("site {} at {:#x} was rewritten after the tables went in", p.name, p.va));
      }
    }
  }

  // Sets up hooks, registers handlers, and initializes logging and background threads for game modification.
  IW4x32X64::IW4x32X64()
  {
    Apply();
    AddVectoredExceptionHandler(0, FaultLogger);

    for (const auto& h : HOOKS)
    {
      if (!Holds(h.va, h.stock, h.len))
      {
        Refuse(std::format("hook site {} at {:#x} is not the stock bytes", h.name, h.va));
      }
    }

    Utils::Hook(HOOKS[HOOK_FREE_ENTITY_CLIENT_REFS].va, IW4x32X64_FreeEntityClients_Stub, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_NEEDSNAPSHOT_CLEAR].va, IW4x32X64_NeedSnapshotClear_Stub, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_NEEDSNAPSHOT_SET].va, IW4x32X64_NeedSnapshotSet_Stub, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_NEEDSNAPSHOT_TEST].va, IW4x32X64_NeedSnapshotTest_Stub, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_SESSION_XUID_FOR_SLOT].va, Session_GetXuidForSlot_Hk, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_SESSION_SLOT_ACTIVE].va, Session_SlotActive_Hk, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_SESSION_SLOT_STATE2].va, Session_SlotStateIs2_Hk, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_NET_STATS_CLIENT].va, NetStats_Client_Hk, HOOK_JUMP).install()->quick();

    Utils::Hook(HOOKS[HOOK_PARTY_MEMBER_VALUE_1].va, Party_MemberValue_Hk, HOOK_CALL).install()->quick();
    Utils::Hook(HOOKS[HOOK_PARTY_MEMBER_VALUE_2].va, Party_MemberValue_Hk, HOOK_CALL).install()->quick();
    Utils::Hook(HOOKS[HOOK_PARTY_MEMBER_SCORE].va, Party_MemberScore_Hk, HOOK_CALL).install()->quick();
    Utils::Hook(HOOKS[HOOK_PARTY_MEMBER_ADDRESS].va, Party_MemberAddress_Hk, HOOK_CALL).install()->quick();
    Utils::Hook(HOOKS[HOOK_PARTY_MEMBER_SET].va, Party_MemberSet_Hk, HOOK_CALL).install()->quick();
    for (const auto id : {HOOK_PARTY_REMOVE_MEMBER_1, HOOK_PARTY_REMOVE_MEMBER_2, HOOK_PARTY_REMOVE_MEMBER_3, HOOK_PARTY_REMOVE_MEMBER_4})
    {
      Utils::Hook(HOOKS[id].va, Party_RemoveMember_Hk, HOOK_CALL).install()->quick();
    }

    // IW4x-32: the wide rows - where 128 / 132 has no imm8 form the stub in IW4x32X64.asm replays the pinned
    // instruction against its cell (SetLayout() keeps the cells at stock until a layout is chosen, so until
    // then every one of these computes exactly what the bytes it replaced computed)
    Utils::Hook(HOOKS[HOOK_LAYOUT_BODY_CLONE].va, IW4x32X64_Stub_BodyClone, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_LAYOUT_FREE_CLIENT_LOOP].va, IW4x32X64_Stub_FreeLoop, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_BOUND_SCR_SPECTATE_CLIENT].va, IW4x32X64_Stub_Spectate, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_BOUND_SCR_CLIENTNUM_LE].va, IW4x32X64_Stub_ClientnumLe, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_BOUND_ARCHIVE_GCLIENT_WRITE].va, IW4x32X64_Stub_ArchiveW, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_BOUND_ARCHIVE_GCLIENT_READ].va, IW4x32X64_Stub_ArchiveR, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_CL_LAYOUT_PLAYER_1].va, IW4x32X64_Stub_PlayerEnt, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_CL_LAYOUT_CROSSHAIR_HIT].va, IW4x32X64_Stub_Crosshair, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_COMPASS_CORPSE_ACTOR].va, IW4x32X64_Stub_CorpseActor, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_COMPASS_PLAYER_ACTOR_1].va, IW4x32X64_Stub_ActorPlayer1, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_COMPASS_PLAYER_ACTOR_2].va, IW4x32X64_Stub_ActorPlayer2, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_COMPASS_STRIDE_N_CCF47].va, IW4x32X64_Stub_Stride1, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_COMPASS_STRIDE_N_CEA12].va, IW4x32X64_Stub_Stride2, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_COMPASS_STRIDE_N_CEBA6].va, IW4x32X64_Stub_Stride3, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_CL_LAYOUT_CORPSE_1].va, IW4x32X64_Stub_Corpse1, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_CL_LAYOUT_CORPSE_2].va, IW4x32X64_Stub_Corpse2, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_CL_LAYOUT_CORPSE_3].va, IW4x32X64_Stub_Corpse3, HOOK_JUMP).install()->quick();
    Utils::Hook(HOOKS[HOOK_CL_LAYOUT_CORPSE_4].va, IW4x32X64_Stub_Corpse4, HOOK_JUMP).install()->quick();

    Utils::Hook(0x1402FC1A4, ReportGsFailure_Hk, HOOK_JUMP).install()->quick();
    Utils::Hook(0x1402FC28C, ReportSecurityFailure_Hk, HOOK_JUMP).install()->quick();
    Utils::Hook(0x1402FC49C, ReportRangeFailure_Hk, HOOK_JUMP).install()->quick();
    Utils::Hook(reinterpret_cast<void*>(&__report_rangecheckfailure), ReportRangeFailure_Hk, HOOK_JUMP).install()->quick();
    std::signal(SIGABRT, OnAbort);
    if (Dedicated::IsEnabled())
    {
      const auto k32 = GetModuleHandleA("kernel32.dll");
      Utils::Hook(GetProcAddress(k32, "TerminateProcess"), TerminateProcess_Hk, HOOK_JUMP).install()->quick();
      Utils::Hook(GetProcAddress(k32, "ExitProcess"), ExitProcess_Hk, HOOK_JUMP).install()->quick();
    }
    std::set_terminate(OnTerminate);

    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_MainThread, 0, FALSE, DUPLICATE_SAME_ACCESS);
    Scheduler::Loop([] { InterlockedIncrement(&g_Frames); },
                    Dedicated::IsEnabled() ? Scheduler::Pipeline::SERVER : Scheduler::Pipeline::CLIENT);
    Scheduler::Loop([] { InterlockedIncrement(&g_MainFrames); }, Scheduler::Pipeline::MAIN);
    if (Dedicated::IsEnabled()) Scheduler::Loop(PrintEntities, Scheduler::Pipeline::SERVER, 10s);
    CreateThread(nullptr, 0, Watchdog, nullptr, 0, nullptr);
    if (const auto* sampler = std::strstr(GetCommandLineA(), "iw4x32_sampler "))
    {
      CreateThread(nullptr, 0, Sampler, reinterpret_cast<void*>(static_cast<std::uintptr_t>(std::clamp(std::atoi(sampler + 15), 1, 3600))), 0, nullptr);
    }

    // IW4x-32: the client takes the layout of the server it joins once the gamestate is in, before the cgame
    // starts (as the x86 client does from CG_ParseServerinfo): its own arrays have PLAYERS rows either way, the dual
    // rows (who is a player, where the body clones are) follow the server. A wide server of another build
    // (sv_iw4x32n) has another entity layout: the client leaves it.
    if (!Dedicated::IsEnabled())
    {
      // What this client can join, in the userinfo of its connect (Auth::ParseConnectData reads it): servers with more
      // than 18 slots, and the largest entity layout it knows. Without the first every such server refused us, except
      // one on the same machine.
      Scheduler::Once([]
      {
        Game::Dvar_RegisterBool("iw4x32", true, Game::DVAR_USERINFO | Game::DVAR_ROM,
                                "This client can join servers with more than 18 slots");
        const auto most = Game::Dvar_RegisterInt("iw4x32n", PLAYERS, 0, PLAYERS, Game::DVAR_USERINFO | Game::DVAR_ROM,
                                                 "The most slots a server this client joins can have");
        if (most) Game::Dvar_SetInt(most, PLAYERS);
      }, Scheduler::Pipeline::MAIN);

      // IW4x-32: whose body model changed, off the stack and wide enough (see IW4x32X64.asm)
      {
        static constexpr std::uint8_t CLEAR[] = {0xC7, 0x84, 0x24, 0x58, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
        static constexpr std::uint8_t SET[] = {0x09, 0x84, 0x94, 0x58, 0x01, 0x00, 0x00};
        static constexpr std::uint8_t GET[] = {0x42, 0x8B, 0x84, 0x84, 0x58, 0x01, 0x00, 0x00};
        const auto same = [](const std::uintptr_t at, const auto& bytes)
        {
          return std::memcmp(reinterpret_cast<const void*>(at), bytes, sizeof(bytes)) == 0;
        };
        if (same(0x1400E9A76, CLEAR) && same(0x1400E9BE8, SET) && same(0x1400EA179, GET))
        {
          Utils::Hook::Nop(0x1400E9A76, sizeof(CLEAR));
          Utils::Hook::Nop(0x1400E9BE8, sizeof(SET));
          Utils::Hook::Nop(0x1400EA179, sizeof(GET));
          Utils::Hook(0x1400E9A76, IW4x32X64_ModelBitsClear_Stub, HOOK_CALL).install()->quick();
          Utils::Hook(0x1400E9BE8, IW4x32X64_ModelBitsSet_Stub, HOOK_CALL).install()->quick();
          Utils::Hook(0x1400EA179, IW4x32X64_ModelBitsGet_Stub, HOOK_CALL).install()->quick();
          Scheduler::Loop([]
          {
            static std::uint32_t said = 0;
            if (IW4x32X64_ModelBitsHigh == said) return;
            said = IW4x32X64_ModelBitsHigh;
            Out("IW4X32_MODEL_BITS;high=%u\n", said);
          }, Scheduler::Pipeline::MAIN, 60s);
        }
        else
        {
          Out("iw4x32: CG_SetNextSnap is not the code its patch was made for\n");
        }
      }

      // IW4x-32: every knife hit nearby (EV 0x40) asks for blood on the own weapon model, also when there is none:
      // who had just joined and had not spawned read a null DObj at 0x1402AA7B6 and crashed. A stock fault, but one
      // knife among 127 bots finds it at once. The count's address is read out of the function, cg_s is moved.
      Utils::Hook(0x1400B8B0E, +[](const int localClientNum)
      {
        if (*reinterpret_cast<const void* const*>(0x14059C960)) // the weapon model's DObj
        {
          reinterpret_cast<void(*)(int)>(0x1400C7D10)(localClientNum);
          return;
        }
        *reinterpret_cast<int*>(0x1400C7D2EULL + *reinterpret_cast<const std::int32_t*>(0x1400C7D2A)) = 0;
      }, HOOK_CALL).install()->quick();

      // IW4x-32: the x64 client's console into client.log next to the game (the live test reads it). Under
      // `wine explorer /desktop=` the game's -stdout never reaches the shell, and logfile 1 writes nothing here.
      // a raw handle, no CRT lock: the fault logger writes through it from the exception handler too
      // One old log is kept: appended to for ever, it grew by megabytes with every match played.
      WIN32_FILE_ATTRIBUTE_DATA had{};
      if (GetFileAttributesExA("client.log", GetFileExInfoStandard, &had) && (had.nFileSizeHigh || had.nFileSizeLow > 16u * 1024 * 1024))
      {
        MoveFileExA("client.log", "client.old.log", MOVEFILE_REPLACE_EXISTING);
      }
      g_ClientLog = CreateFileA("client.log", FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (g_ClientLog == INVALID_HANDLE_VALUE)
      {
        g_ClientLog = nullptr;
      }
      if (g_ClientLog)
      {
        Logger::MirrorOutput([](const char* msg)
        {
          DWORD written = 0;
          WriteFile(g_ClientLog, msg, static_cast<DWORD>(std::strlen(msg)), &written, nullptr);
        });
      }

      // An error that drops the player to the menu shows in a popup, or behind one, and nowhere else.
      Scheduler::Loop([]
      {
        static std::string last;
        const char* text = Game::com_errorMessage;
        const std::string_view now(text, strnlen(text, 1024));
        if (now != last)
        {
          last = now;
          if (!last.empty())
          {
            Logger::Print("iw4x32: the game stopped with: {}\n", last);
          }
        }
      }, Scheduler::Pipeline::MAIN, 250ms);

      Events::OnCGameInit([]
      {
        const char* info = Game::CL_GetConfigString(0); // CS_SERVERINFO
        const char* marker = info ? Game::Info_ValueForKey(info, "sv_iw4x32") : nullptr;
        const bool wide = marker && marker[0] == '1' && marker[1] == '\0';
        const char* maxc = Game::Info_ValueForKey(info, "sv_maxclients");
        const int slots = maxc && maxc[0] ? std::atoi(maxc) : 0;
        if (wide)
        {
          const char* n = Game::Info_ValueForKey(info, "sv_iw4x32n");
          const int layout = n ? std::atoi(n) : 0;
          if (layout != (slots <= NARROW_PLAYERS ? NARROW_PLAYERS : PLAYERS))
          {
            Logger::Print("^1iw4x32: server is built for {} players, this client for {} - disconnecting\n",
                          n && n[0] ? n : "?", PLAYERS);
            IW4x32X64::SetLayout(false, STOCK_PLAYERS);
            Game::Cbuf_AddText(0, "disconnect\n");
            return;
          }
        }

        IW4x32X64::SetLayout(wide, slots);
        // the live test reads these lines word for word (client_stock_layout)
        if (wide)
        {
          Logger::Print("iw4x32: server is {}-slot - using the iw4x32 {}-player player/body layout\n",
                        maxc && maxc[0] ? maxc : "?", PLAYERS);
        }
        else
        {
          Logger::Print("iw4x32: server is stock 18-slot - using the stock player/body layout\n");
        }
      });
    }

    // SV_InitGameProgs calls G_InitGame here
    Utils::Hook(0x140231AEC, G_InitGame_Hk, HOOK_CALL).install()->quick();
  }
}
