#include "IW4x32ScriptPool.hpp"
#include "IW4x32Endon.hpp"

#include "Dedicated.hpp"
#include "Scheduler.hpp"

#include <Game/IW4x32X64ScriptPool.hpp>

#include <bit>
#include <cstdio>
#include <cstring>

extern "C" void ScriptPool_GameFree(void* p, int size);

namespace Components
{
  namespace
  {
    using namespace IW4x32X64ScriptPool;

    constexpr std::uint64_t IMAGE = 0x140000000;

    std::uint8_t* g_Block = nullptr;

    [[noreturn]] void Refuse(const std::string& what)
    {
      // A half-patched script VM corrupts memory without a word; stop before the game runs instead.
      const auto msg = "IW4x-32: the game image does not match this build's script pool tables - " + what +
                       "\nUse the iw4x.exe this build was made for (or a matching IW4x-32 build).";
      std::fprintf(stderr, "%s\n", msg.c_str());
      std::fflush(stderr);
      if (!Dedicated::IsEnabled())
      {
        MessageBoxA(nullptr, msg.c_str(), "IW4x-32", MB_ICONERROR | MB_OK);
      }
      ExitProcess(1);
    }

    std::uint32_t Read32(const std::uint32_t at)
    {
      std::uint32_t v;
      std::memcpy(&v, reinterpret_cast<const void*>(IMAGE + at), sizeof(v));
      return v;
    }

    void Write(const std::uint32_t at, const void* bytes, const std::size_t size)
    {
      auto* place = reinterpret_cast<void*>(IMAGE + at);
      DWORD old = 0;
      VirtualProtect(place, size, PAGE_EXECUTE_READWRITE, &old);
      std::memcpy(place, bytes, size);
      VirtualProtect(place, size, old, &old);
      FlushInstructionCache(GetCurrentProcess(), place, size);
    }

    // Above the image and in reach of its code: some operands are relative to the instruction, some to the image.
    std::uint8_t* Allocate(const std::size_t size)
    {
      const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(IMAGE);
      const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(IMAGE + dos->e_lfanew);
      constexpr std::uint64_t granule = 0x10000;

      for (auto at = (IMAGE + nt->OptionalHeader.SizeOfImage + granule - 1) & ~(granule - 1);
           at + size < IMAGE + 0x7FF00000ULL; at += granule)
      {
        if (auto* p = VirtualAlloc(reinterpret_cast<void*>(at), size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
        {
          return static_cast<std::uint8_t*>(p);
        }
      }
      return nullptr;
    }

    // Where an operand points once the block moved: entries 0 and 1 stay in front, the head of the first bank moves up.
    std::uint32_t MovedOffset(const std::uint32_t offset)
    {
      return offset >= STOCK_CHILD0 * ENTRY_SIZE ? offset + (CHILD0 - STOCK_CHILD0) * ENTRY_SIZE : offset;
    }

    std::uint32_t AddressValue(const Address& a)
    {
      const auto to = reinterpret_cast<std::uint64_t>(g_Block) + MovedOffset(a.offset);
      const auto from = a.tail ? IMAGE + a.at + a.tail : IMAGE;
      const auto disp = static_cast<std::int64_t>(to - from);
      if (disp < 0 || disp > 0x7FFFFFFF)
      {
        Refuse(std::format("the operand at {:#x} cannot reach the block", IMAGE + a.at));
      }
      return static_cast<std::uint32_t>(disp);
    }

    void Apply()
    {
      // Every site holds the stock bytes, or nothing is written.
      for (const auto& a : ADDRESSES)
      {
        if (Read32(a.at) != a.stock) Refuse(std::format("the address at {:#x} is not the stock one", IMAGE + a.at));
      }
      for (const auto& v : VALUES)
      {
        if (Read32(v.at) != v.stock) Refuse(std::format("the constant at {:#x} is not the stock one", IMAGE + v.at));
      }
      for (const auto& b : BYTES)
      {
        if (std::memcmp(reinterpret_cast<const void*>(IMAGE + b.at), b.stock, b.size) != 0)
        {
          Refuse(std::format("the code at {:#x} is not the stock one", IMAGE + b.at));
        }
      }

      g_Block = Allocate(static_cast<std::size_t>(ENTRIES) * ENTRY_SIZE);
      if (!g_Block)
      {
        Refuse("no free memory near the game image");
      }

      for (const auto& a : ADDRESSES)
      {
        const auto value = AddressValue(a);
        Write(a.at, &value, sizeof(value));
      }
      for (const auto& v : VALUES)
      {
        Write(v.at, &v.ours, sizeof(v.ours));
      }
      for (const auto& b : BYTES)
      {
        Write(b.at, b.ours, b.size);
      }
    }

    // The stacks of waiting threads.
    //
    // A thread that waits has its stack copied into the game's script memory: 65,536 slots of 12 bytes that also hold
    // every string, and that cannot grow because strings are 16-bit numbers in it. 96 players with Bot Warfare fill it
    // with stacks. A stack is known by its address and not by a number, so the stacks live here instead. A size gets
    // a block of the same class as in the game's memory: a notify grows a stack in place while its class allows it.
    namespace Stacks
    {
      constexpr std::size_t SIZE = 32 << 20;
      constexpr int CLASSES = 17;

      std::uint8_t* area = nullptr;
      std::size_t top = 0;
      void* spare[CLASSES]{};
      int live = 0;
      int most = 0;
      int elsewhere = 0; // had to go to the game's memory
      SRWLOCK lock = SRWLOCK_INIT;

      int ClassOf(const int size)
      {
        int c = 0;
        while (c < CLASSES && (12 << c) < size) ++c;
        return c;
      }

      void* Alloc(const int size, const int type)
      {
        const auto c = ClassOf(size);
        if (c < CLASSES)
        {
          const auto block = std::size_t{16} << c;
          void* p = nullptr;
          AcquireSRWLockExclusive(&lock);
          if (spare[c])
          {
            p = spare[c];
            std::memcpy(&spare[c], p, sizeof(void*));
          }
          else if (top + block <= SIZE)
          {
            p = area + top;
            top += block;
          }
          if (p) most = std::max(most, ++live);
          else ++elsewhere;
          ReleaseSRWLockExclusive(&lock);
          if (p) return p;
        }
        return Utils::Hook::Call<void*(int, int)>(0x14021C5D0)(size, type);
      }

      void Free(void* p, const int size)
      {
        const auto at = static_cast<std::uint8_t*>(p);
        if (at < area || at >= area + SIZE)
        {
          ScriptPool_GameFree(p, size);
          return;
        }
        const auto c = ClassOf(size);
        AcquireSRWLockExclusive(&lock);
        std::memcpy(p, &spare[c], sizeof(void*));
        spare[c] = p;
        --live;
        ReleaseSRWLockExclusive(&lock);
      }

      // The game forgets everything in its script memory here, so nothing in ours is in use either.
      void Init()
      {
        AcquireSRWLockExclusive(&lock);
        top = 0;
        live = 0;
        std::memset(spare, 0, sizeof(spare));
        ReleaseSRWLockExclusive(&lock);
        Utils::Hook::Call<void()>(0x14021CF00)();
      }

      void Install()
      {
        constexpr std::uint8_t head[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x44, 0x8B, 0xC2};
        if (std::memcmp(reinterpret_cast<const void*>(0x14021CC30), head, sizeof(head)) != 0)
        {
          Refuse("the function that frees script memory is not the stock one");
        }
        area = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        if (!area) Refuse("no memory for the stacks of waiting threads");

        Utils::Hook(0x14021CC30, Free, HOOK_JUMP).install()->quick();   // MT_Free
        Utils::Hook(0x1402299FE, Alloc, HOOK_CALL).install()->quick();  // VM_ArchiveStack: the copy of the stack
        Utils::Hook(0x14022D263, Alloc, HOOK_CALL).install()->quick();  // notify: a bigger copy, for the values it adds
        Utils::Hook(0x140220064, Init, HOOK_CALL).install()->quick();   // MT_Init
      }
    }

    int GameSlotsInUse()
    {
      const auto* words = reinterpret_cast<const volatile std::uint32_t*>(0x141EED480); // a set bit is a free slot
      int free = 0;
      for (int i = 0; i < 2048; ++i) free += std::popcount(static_cast<std::uint32_t>(words[i]));
      return 65536 - free;
    }

    // One line whenever the use reaches a new high, in steps of 1/32 of the room: the live tests read it, and the
    // console of a server that ran out says so beforehand.
    void Watch()
    {
      static int next = 0;
      static int nextField = 0;
      const auto u = IW4x32ScriptPool::Count();
      if (u.objects < next && u.fields < nextField)
      {
        return;
      }
      next = std::max(next, u.objects + u.objectsMax / 32);
      nextField = std::max(nextField, u.fields + u.fieldsMax / 32);
      Logger::Print("IW4X32_SCRIPTPOOL;objects={}/{};fields={}/{};banks={},{},{},{}\n", u.objects, u.objectsMax, u.fields,
                    u.fieldsMax, u.bank[0], u.bank[1], u.bank[2], u.bank[3]);
      Logger::Print("IW4X32_SCRIPTMEMORY;slots={}/65536;stacks={};stacksmost={};stackbytes={}/{};stackselsewhere={};endons={};endonsmost={}\n",
                    GameSlotsInUse(), Stacks::live, Stacks::most, Stacks::top, Stacks::SIZE, Stacks::elsewhere,
                    IW4x32Endon::Live(), IW4x32Endon::Most());
    }
  }

  void IW4x32ScriptPool::Refuse(const std::string& what)
  {
    Components::Refuse(what);
  }

  void* IW4x32ScriptPool::AllocStack(const int size)
  {
    return Stacks::Alloc(size, 1);
  }

  const void* IW4x32ScriptPool::Block()
  {
    return g_Block;
  }

  IW4x32ScriptPool::Usage IW4x32ScriptPool::Count()
  {
    constexpr std::uint32_t IN_USE = 0x60;
    const auto used = [](const std::uint32_t first, const std::uint32_t last)
    {
      int n = 0;
      for (auto i = first; i < last; ++i)
      {
        std::uint32_t status;
        std::memcpy(&status, g_Block + static_cast<std::size_t>(i) * ENTRY_SIZE + 0x10, sizeof(status));
        n += (status & IN_USE) != 0;
      }
      return n;
    };

    Usage u{};
    // entries 1 and 2 are the heads of the two free lists, the last entry of a bank is never handed out
    u.objects = used(3, PARENTS);
    u.objectsMax = PARENTS - 3;
    for (std::uint32_t b = 0; b < BANKS; ++b)
    {
      u.bank[b] = used(CHILD0 + b * BANK + 1, CHILD0 + (b + 1) * BANK - 1);
      u.fields += u.bank[b];
      u.fieldsMax += BANK - 2;
    }
    return u;
  }

  void IW4x32ScriptPool::VerifyAfterLoad()
  {
    for (const auto& a : ADDRESSES)
    {
      if (Read32(a.at) != AddressValue(a)) Refuse(std::format("another hook changed the address at {:#x}", IMAGE + a.at));
    }
    for (const auto& v : VALUES)
    {
      if (Read32(v.at) != v.ours) Refuse(std::format("another hook changed the constant at {:#x}", IMAGE + v.at));
    }
    for (const auto& b : BYTES)
    {
      if (std::memcmp(reinterpret_cast<const void*>(IMAGE + b.at), b.ours, b.size) != 0)
      {
        Refuse(std::format("another hook changed the code at {:#x}", IMAGE + b.at));
      }
    }
  }

  IW4x32ScriptPool::IW4x32ScriptPool()
  {
    Apply();
    Stacks::Install();

    if (Dedicated::IsEnabled())
    {
      Scheduler::Loop(Watch, Scheduler::Pipeline::SERVER, 10s);
    }
  }
}
