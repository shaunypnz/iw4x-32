#include "IW4x32Endon.hpp"
#include "IW4x32ScriptPool.hpp"

#include "Game/IW4x32X64ScriptPool.hpp"

#include <cstddef>

namespace Components
{
  namespace
  {
    // ---- the game's functions ---------------------------------------------------------------------------------------

    struct Value // VariableValue
    {
      std::uint64_t u;
      int type;
      int pad;
    };
    static_assert(sizeof(Value) == 0x10);

    constexpr int TYPE_END = 8;     // VAR_CODEPOS: below the last argument of a notify
    constexpr int TYPE_INTEGER = 6;
    constexpr int TYPE_STACK = 0xC; // a waiting thread's stack
    constexpr std::uint8_t OP_WAITTILLMATCH = 0x84;

    template <typename T, std::uintptr_t At, typename... Args>
    T Engine(Args... args)
    {
      return reinterpret_cast<T(*)(Args...)>(At)(args...);
    }

    void AddRefToObject(const unsigned int id) { Engine<void, 0x140220C10>(id); }
    void RemoveRefToObject(const unsigned int id) { Engine<void, 0x1402233A0>(id); }
    void RemoveRefToString(const unsigned int s) { Engine<void, 0x1402200F0>(s); }
    void AddRefToValue(const int type, const std::uint64_t u) { Engine<void, 0x140220C30>(type, u); }

    unsigned int FindObjectVariable(const unsigned int parent, const unsigned int id) { return Engine<unsigned int, 0x140221CA0>(parent, id); }
    unsigned int FindVariable(const unsigned int parent, const unsigned int name) { return Engine<unsigned int, 0x140221D30>(parent, name); }
    unsigned int FindObject(const unsigned int parent, const unsigned int index) { return Engine<unsigned int, 0x140221C80>(parent, index); }
    unsigned int GetVariable(const unsigned int parent, const unsigned int name) { return Engine<unsigned int, 0x140222DD0>(parent, name); }
    unsigned int GetObjectAt(const unsigned int parent, const unsigned int index) { return Engine<unsigned int, 0x140222110>(parent, index); }
    unsigned int NewObjectVariable(const unsigned int parent, const unsigned int id) { return Engine<unsigned int, 0x140222370>(parent, id); }
    void SetNewValue(const unsigned int parent, const unsigned int index, Value* v) { Engine<void, 0x140227410>(parent, index, v); }
    std::uint64_t* ValueAt(const unsigned int parent, const unsigned int index) { return Engine<std::uint64_t*, 0x140222F00>(parent, index); }
    void RemoveObjectVariable(const unsigned int parent, const unsigned int id) { Engine<void, 0x140223290>(parent, id); }
    void RemoveVariable(const unsigned int parent, const unsigned int name) { Engine<void, 0x140223590>(parent, name); }

    // The number of variables of an array, and the self of a thread: one field.
    unsigned int CountOrSelf(const unsigned int id) { return Engine<std::uint16_t, 0x140222190>(id); }

    unsigned int StartThread(const unsigned int thread) { return Engine<unsigned int, 0x140222D70>(thread); }
    void ClearWaitName(const unsigned int thread) { Engine<void, 0x1402271C0>(thread); }
    void SetWaitTime(const unsigned int thread, const unsigned int time) { Engine<void, 0x1402272B0>(thread, time); }
    void Terminate(const unsigned int thread) { Engine<void, 0x1402296E0>(thread); }

    unsigned int TimeArray() { return *reinterpret_cast<const unsigned int*>(0x141F27790); }
    unsigned int PauseArray() { return *reinterpret_cast<const unsigned int*>(0x141F27794); }
    unsigned int NotifyArray() { return *reinterpret_cast<const unsigned int*>(0x141F27798); }
    unsigned int FrozenArray() { return *reinterpret_cast<const unsigned int*>(0x141F2779C); }
    unsigned int Now() { return *reinterpret_cast<const unsigned int*>(0x141F2778C); }
    unsigned int RunningThread() { return *reinterpret_cast<const unsigned int*>(0x142287F80); }
    void SetEvaluating(const bool on) { *reinterpret_cast<volatile std::uint8_t*>(0x141F2778B) = on; }

    // ---- the records ------------------------------------------------------------------------------------------------

    constexpr std::uint32_t IDS = 0x10000;
    constexpr std::uint32_t RECORDS = 1 << 18; // 128 players have about 32,000
    constexpr std::uint32_t PAIRS = 1 << 16;

    // Three lists, each with the oldest first: by object and string, by object, by thread.
    enum List { PAIR, OBJECT, THREAD, LISTS };

    struct Record
    {
      std::uint32_t next[LISTS];
      std::uint32_t prev[LISTS];
      std::uint64_t order;
      std::uint32_t name;
      std::uint16_t object;
      std::uint16_t thread;
    };

    struct Ends
    {
      std::uint32_t first;
      std::uint32_t last;
    };

    Record* g_Records = nullptr; // 0 is "none"
    Ends g_Pair[PAIRS]{};
    Ends g_Object[IDS]{};
    Ends g_Thread[IDS]{};
    std::uint32_t g_ThreadCount[IDS]{};
    std::uint64_t g_WaitOrder[IDS]{}; // when a waiting thread began its waittill
    std::uint64_t g_Order = 0;
    std::uint32_t g_Free = 0;
    std::uint32_t g_Top = 1;
    int g_Live = 0;
    int g_Most = 0;
    bool g_Active = false;

    Ends& EndsOf(const List list, const Record& r)
    {
      if (list == OBJECT) return g_Object[r.object];
      if (list == THREAD) return g_Thread[r.thread];
      return g_Pair[((r.object * 0x9E3779B1u) ^ (r.name * 0x85EBCA6Bu)) >> 16];
    }

    // The oldest endon of this object for this string.
    std::uint32_t Oldest(const unsigned int object, const unsigned int name)
    {
      Record key{};
      key.object = static_cast<std::uint16_t>(object);
      key.name = name;
      auto i = EndsOf(PAIR, key).first;
      while (i && (g_Records[i].object != key.object || g_Records[i].name != name)) i = g_Records[i].next[PAIR];
      return i;
    }

    // Takes over the caller's reference to the object and to the string.
    void Add(const unsigned int thread, const unsigned int object, const unsigned int name)
    {
      auto i = g_Free;
      if (i) g_Free = g_Records[i].next[0];
      else if (g_Top < RECORDS) i = g_Top++;
      else Game::Com_Error(Game::ERR_DROP, "IW4x-32: more than %u script endon entries", RECORDS);

      auto& r = g_Records[i];
      r = {};
      r.object = static_cast<std::uint16_t>(object);
      r.thread = static_cast<std::uint16_t>(thread);
      r.name = name;
      r.order = ++g_Order;
      AddRefToObject(thread);

      for (const auto list : {PAIR, OBJECT, THREAD})
      {
        auto& e = EndsOf(list, r);
        r.prev[list] = e.last;
        if (e.last) g_Records[e.last].next[list] = i;
        else e.first = i;
        e.last = i;
      }
      ++g_ThreadCount[r.thread];
      g_Most = std::max(g_Most, ++g_Live);
    }

    // Returns the record; its references are the caller's to give back.
    Record Take(const std::uint32_t i)
    {
      const auto r = g_Records[i];
      for (const auto list : {PAIR, OBJECT, THREAD})
      {
        auto& e = EndsOf(list, r);
        if (r.prev[list]) g_Records[r.prev[list]].next[list] = r.next[list];
        else e.first = r.next[list];
        if (r.next[list]) g_Records[r.next[list]].prev[list] = r.prev[list];
        else e.last = r.prev[list];
      }
      --g_ThreadCount[r.thread];
      --g_Live;
      g_Records[i].next[0] = g_Free;
      g_Free = i;
      return r;
    }

    void Forget()
    {
      std::memset(g_Pair, 0, sizeof(g_Pair));
      std::memset(g_Object, 0, sizeof(g_Object));
      std::memset(g_Thread, 0, sizeof(g_Thread));
      std::memset(g_ThreadCount, 0, sizeof(g_ThreadCount));
      g_Free = 0;
      g_Top = 1;
      g_Live = 0;
    }

    // ---- what the script machine calls ------------------------------------------------------------------------------

    // The endon instruction: the values on the stack hold the references that Add() takes over.
    void EndonInstruction(const unsigned int thread, const unsigned int object, const unsigned int name)
    {
      Add(thread, object, name);
    }

    // Scr_KillThread: a thread, or one call level of it, is over.
    void KillThread(const unsigned int thread)
    {
      while (const auto i = g_Thread[thread & 0xFFFF].first)
      {
        const auto r = Take(i);
        RemoveRefToString(r.name);
        RemoveRefToObject(r.thread);
        RemoveRefToObject(r.object);
      }
      Engine<void, 0x140226DE0>(thread);
    }

    // AllocChildThread: a childthread also ends with everything that ends its callers. The game copies the newest
    // endon first, and so does this.
    unsigned int AllocChildThread(const unsigned int self, const unsigned int parent)
    {
      const auto child = Engine<std::uint16_t, 0x140220C70>(self, parent);
      constexpr std::uint32_t CHILD = 0x13;

      for (auto from = parent;;)
      {
        for (auto i = g_Thread[from & 0xFFFF].last; i; i = g_Records[i].prev[THREAD])
        {
          const auto r = g_Records[i];
          AddRefToObject(r.object);
          Engine<void, 0x14021FB10>(r.name); // SL_AddRefToString
          Add(child, r.object, r.name);
        }

        std::uint32_t status;
        std::memcpy(&status, static_cast<const std::uint8_t*>(IW4x32ScriptPool::Block()) + (from + 1) * std::size_t{0x18} + 0x10, sizeof(status));
        if ((status & 0x1F) != CHILD || (status >> 8) == 0) return child;
        from = status >> 8;
      }
    }

    // Scr_CancelNotifyList: the object goes away. Its endon entries go with it, and a thread that was only kept for
    // them (its innermost wait was on an object that is gone) ends as far as nothing else can wake it.
    void CancelObject(const unsigned int object)
    {
      while (const auto i = g_Object[object & 0xFFFF].first)
      {
        const auto r = Take(i);
        RemoveRefToString(r.name);
        RemoveRefToObject(r.object);

        const auto start = StartThread(r.thread);
        if (const auto at = FindObjectVariable(FrozenArray(), start))
        {
          Engine<void, 0x14022D6A0>(start, *ValueAt(FrozenArray(), at), static_cast<char>(1));
        }
        RemoveRefToObject(r.thread);
      }
    }

    void CancelObject_Hk(const unsigned int object)
    {
      CancelObject(object);
      Engine<void, 0x140227B10>(object);
    }

    // Asked for every call level of a thread that lost its wait: can an endon still end this level?
    unsigned int FindPause_Hk(const unsigned int parent, const unsigned int thread)
    {
      if (g_Thread[thread & 0xFFFF].first) return 1;
      return FindObjectVariable(parent, thread);
    }

    // Scr_ShutdownSystem, before it takes its own lists down.
    void Shutdown_Hk()
    {
      if (TimeArray())
      {
        for (std::uint32_t id = 0; id < IDS; ++id)
        {
          if (!g_Object[id].first) continue;
          AddRefToObject(id);
          CancelObject(id);
          RemoveRefToObject(id);
        }
      }
      Engine<void, 0x140226620>();
    }

    // The variables start from nothing (Var_Init): so do the entries.
    void ScrInit_Hk()
    {
      Forget();
      Engine<void, 0x140226C10>();
    }

#pragma pack(push, 1)
    struct Stack // VariableStackBuffer
    {
      const std::uint8_t* pos;
      std::uint16_t size;    // values
      std::uint16_t bytes;
      std::uint16_t thread;
      std::uint8_t time;
      std::uint8_t values[1]; // 9 bytes each: type, value
    };
#pragma pack(pop)
    static_assert(offsetof(Stack, values) == 0xF);

    // Does this waiting thread want these arguments? without is set when the thread gets no arguments (waittillmatch).
    bool Wants(const Stack* stack, const Value* top, bool& without)
    {
      without = top->type == TYPE_END;
      if (stack->pos[-1] != OP_WAITTILLMATCH) return true;

      int left = static_cast<std::int8_t>(stack->pos[-2]);
      const auto* want = stack->values + static_cast<std::ptrdiff_t>(stack->size - left) * 9;
      for (;; top -= 1)
      {
        without = true;
        if (left == 0) return true;
        if (top->type == TYPE_END) return false;
        --left;

        Value a{};
        a.type = *want;
        if (a.type == TYPE_END) return true;
        std::memcpy(&a.u, want + 1, sizeof(a.u));
        want += 9;
        AddRefToValue(a.type, a.u);
        auto b = *top;
        AddRefToValue(b.type, b.u);
        Engine<void, 0x140225520>(&a, &b); // Scr_EvalEquality
        if (a.type != TYPE_INTEGER || static_cast<int>(a.u) == 0) return false;
      }
    }

    void Wake(const unsigned int object, const unsigned int lists, const unsigned int list, const unsigned int name,
              const unsigned int thread, Stack* stack, const Value* top, const bool without)
    {
      const auto self = CountOrSelf(thread);
      const auto pause = FindObject(PauseArray(), FindObjectVariable(PauseArray(), self));

      Value v{reinterpret_cast<std::uint64_t>(stack), TYPE_STACK, 0};
      const auto due = GetObjectAt(TimeArray(), GetVariable(TimeArray(), Now()));
      const auto at = NewObjectVariable(due, thread);
      SetNewValue(due, at, &v);
      auto* const stored = ValueAt(due, at);

      ClearWaitName(thread);
      RemoveObjectVariable(list, thread);
      if (CountOrSelf(list) == 0)
      {
        RemoveVariable(lists, name);
        if (CountOrSelf(lists) == 0) RemoveObjectVariable(NotifyArray(), object);
      }
      RemoveObjectVariable(pause, thread);
      if (CountOrSelf(pause) == 0) RemoveObjectVariable(PauseArray(), self);
      SetWaitTime(thread, Now());

      if (without) return;

      const int had = stack->size;
      int size = had;
      auto* below = top;
      do
      {
        --below;
        ++size;
      }
      while (below->type != TYPE_END);

      const auto bytes = static_cast<int>(offsetof(Stack, values)) + size * 9;
      if (!Engine<int, 0x14021CFB0>(static_cast<int>(stack->bytes), bytes)) // MT_Realloc: does it still fit?
      {
        auto* const bigger = IW4x32ScriptPool::AllocStack(bytes);
        std::memcpy(bigger, stack, offsetof(Stack, values) + static_cast<std::size_t>(had) * 9);
        static_cast<Stack*>(bigger)->bytes = static_cast<std::uint16_t>(bytes);
        Engine<void, 0x14021CC30>(static_cast<void*>(stack), static_cast<int>(stack->bytes));
        stack = static_cast<Stack*>(bigger);
        *stored = reinterpret_cast<std::uint64_t>(stack);
      }
      stack->size = static_cast<std::uint16_t>(size);

      auto* to = stack->values + static_cast<std::ptrdiff_t>(had) * 9;
      for (int i = had; i < size; ++i, to += 9)
      {
        ++below;
        AddRefToValue(below->type, below->u);
        *to = static_cast<std::uint8_t>(below->type);
        std::memcpy(to + 1, &below->u, sizeof(below->u));
      }
    }

    // VM_Notify. The game keeps waits and endons in one list and works through it from the oldest entry on, starting
    // over after every thread it woke or ended. With the endons elsewhere, the two lists are walked as one.
    void Notify_Hk(const unsigned int object, const unsigned int name, const Value* top)
    {
      if (!Oldest(object, name))
      {
        Engine<void, 0x14022CF30>(object, name, top);
        return;
      }

      unsigned int lists = 0, list = 0, base = 0;
      if (const auto at = FindObjectVariable(NotifyArray(), object))
      {
        lists = FindObject(NotifyArray(), at);
        if (const auto entry = FindVariable(lists, name))
        {
          list = FindObject(lists, entry);
          base = (list & (IW4x32X64ScriptPool::BANKS - 1)) * IW4x32X64ScriptPool::BANK + IW4x32X64ScriptPool::CHILD0;
          AddRefToObject(list);
        }
      }

      SetEvaluating(true);
      const auto firstWait = [&] { return list ? Engine<unsigned int, 0x140221BD0>(list) & 0xFFFF : 0u; };
      auto wait = firstWait();

      for (;;)
      {
        const auto endon = Oldest(object, name);
        if (!wait && !endon) break;

        unsigned int index = 0, thread = 0;
        if (wait)
        {
          index = Engine<std::uint16_t, 0x140226B10>(base, wait);
          thread = Engine<unsigned int, 0x140222EB0>(base, index);
        }

        if (endon && (!wait || g_Records[endon].order < g_WaitOrder[thread & 0xFFFF]))
        {
          const auto r = Take(endon);
          RemoveRefToString(r.name);
          RemoveRefToObject(r.thread);
          RemoveRefToObject(r.object);
          Terminate(r.thread);
          wait = firstWait();
          continue;
        }

        auto* const stack = reinterpret_cast<Stack*>(*ValueAt(list, index));
        auto without = false;
        if (Wants(stack, top, without))
        {
          Wake(object, lists, list, name, thread, stack, top, without);
          wait = firstWait();
        }
        else
        {
          wait = Engine<std::uint16_t, 0x140221D10>(base, wait);
        }
      }

      if (list) RemoveRefToObject(list);
      SetEvaluating(false);
    }

    // ---- hooks ------------------------------------------------------------------------------------------------------

    void Call(const std::uintptr_t at, const std::uintptr_t stock, void* ours)
    {
      std::int32_t distance;
      std::memcpy(&distance, reinterpret_cast<const void*>(at + 1), sizeof(distance));
      if (*reinterpret_cast<const std::uint8_t*>(at) != 0xE8 || at + 5 + distance != stock)
      {
        IW4x32ScriptPool::Refuse(std::format("the call at {:#x} is not the stock one", at));
      }
      Utils::Hook(at, ours, HOOK_CALL).install()->quick();
    }

    void Install()
    {
      g_Records = static_cast<Record*>(VirtualAlloc(nullptr, RECORDS * sizeof(Record), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
      if (!g_Records) IW4x32ScriptPool::Refuse("no memory for the endon entries");

      // The endon instruction: esi is the thread, edi the object, r15d the string. Ours does all of
      // 0x14022C08E - 0x14022C12B, where the game makes the object and puts it into its two lists.
      constexpr std::uint8_t stock[] = {0x8B, 0xCE, 0xE8};
      if (std::memcmp(reinterpret_cast<const void*>(0x14022C08E), stock, sizeof(stock)) != 0)
      {
        IW4x32ScriptPool::Refuse("the endon instruction is not the stock one");
      }
      constexpr std::uint8_t ours[] = {0x8B, 0xCE,        // mov ecx, esi
                                       0x8B, 0xD7,        // mov edx, edi
                                       0x45, 0x8B, 0xC7}; // mov r8d, r15d
      std::uint8_t patch[sizeof(ours) + 5 + 5];
      std::memcpy(patch, ours, sizeof(ours));
      std::memset(patch + sizeof(ours), 0x90, 10);
      for (std::size_t i = 0; i < sizeof(patch); ++i) Utils::Hook::Set<std::uint8_t>(0x14022C08E + i, patch[i]);
      Utils::Hook(0x14022C095, reinterpret_cast<void*>(EndonInstruction), HOOK_CALL).install()->quick();
      Utils::Hook::Set<std::uint8_t>(0x14022C09A, 0xE9);
      Utils::Hook::Set<std::int32_t>(0x14022C09B, static_cast<std::int32_t>(0x14022C12B - (0x14022C09A + 5)));

      for (const auto at : {0x140229E73, 0x140229FEA, 0x14022A07F, 0x14022BB80, 0x14022D409, 0x14022D423, 0x14022D5B9, 0x14022D5D3, 0x14022D716, 0x14022D73E})
      {
        Call(at, 0x140226DE0, reinterpret_cast<void*>(KillThread));
      }
      for (const auto at : {0x14022B157, 0x14022B2AA, 0x14022B38B, 0x14022B6AB}) Call(at, 0x140220C70, reinterpret_cast<void*>(AllocChildThread));
      Call(0x140226671, 0x140227B10, reinterpret_cast<void*>(CancelObject_Hk));
      Call(0x14022D702, 0x140221CA0, reinterpret_cast<void*>(FindPause_Hk));
      Call(0x140229328, 0x140226620, reinterpret_cast<void*>(Shutdown_Hk));
      for (const auto at : {0x140228DB6, 0x1402295F0}) Call(at, 0x140226C10, reinterpret_cast<void*>(ScrInit_Hk));
      for (const auto at : {0x140228FE1, 0x14022BFEA}) Call(at, 0x14022CF30, reinterpret_cast<void*>(Notify_Hk));
      g_Active = true;
    }
  }

  int IW4x32Endon::Count(const unsigned int thread) { return static_cast<int>(g_ThreadCount[thread & 0xFFFF]); }
  void IW4x32Endon::WaitBegins() { g_WaitOrder[RunningThread() & 0xFFFF] = ++g_Order; }
  int IW4x32Endon::Live() { return g_Live; }
  int IW4x32Endon::Most() { return g_Most; }
  bool IW4x32Endon::Active() { return g_Active; }

  IW4x32Endon::IW4x32Endon()
  {
    if (!Flags::HasFlag("stock-endon")) Install();
  }
}
