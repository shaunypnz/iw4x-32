#include <STDInclude.hpp>

#include "IW4x32BloodProbe.hpp"
#include "Dvar.hpp"
#include "Gore.hpp"
#include "Weapon.hpp"

namespace Components
{
  namespace
  {
    // In the bullet-hit handler (0x1400C1840): `call 0x1400C38E0` - the impact-effect lookup
    // (CG_GetImpactEffectForWeapon; handler's p1, p2, p4 = weapon, p7 = surface type, p9, &fx, &secondFx).
    constexpr std::uintptr_t LOOKUP_CALL = 0x1400C18C9;
    constexpr std::uintptr_t LOOKUP = 0x1400C38E0;
    // The handler's two play calls: 0x1400C1A37 sprays gore at the victim (asset in GORE_FX),
    // 0x1400C1C63 spawns the found impact effect at the hit point.
    constexpr std::uintptr_t PLAY_GORE_CALL = 0x1400C1A37;
    constexpr std::uintptr_t PLAY_PUFF_CALL = 0x1400C1C63;
    constexpr std::uintptr_t PLAY = 0x1401586D0;
    // WeaponCompleteDef / WeaponDef for a weapon index; impactType is read at the raw offset
    // CG_GetImpactEffectForWeapon itself uses (+0x38) - the x64 WeaponDef layout is not asserted here.
    constexpr std::uintptr_t WEAPON_IMPACT_TYPE = 0x38;
    // The FxImpactTable loaded for this level (null until the fx_impact asset is in).
    constexpr std::uintptr_t IMPACT_TABLE = 0x140473F30;
    // The stock fallbacks the handler swaps in (fx/impacts/flesh_hit_noblood and the gore spray).
    constexpr std::uintptr_t NOBLOOD_FX = 0x140473F38;
    constexpr std::uintptr_t GORE_FX = 0x140473F68;
    constexpr int SURF_FLESH = 7;
    // Rows of the impact table the lookup can index (impact categories 0..0xE).
    constexpr int IMPACT_ROWS = 15;
    // FxImpactEntry = 31 non-flesh + 4 flesh pointers (Game::FxImpactEntry).
    constexpr int NONFLESH_COLS = 31;
    constexpr int FLESH_COLS = 4;
    // Below this the fx pointer cannot be a def - guards the dump against uninitialised slots.
    constexpr std::uintptr_t READABLE_MIN = 0x10000;

    using Lookup_t = void (*)(void*, int, int, int, unsigned, void**, void**);
    using Play_t = void (*)(int, const Game::FxEffectDef*, unsigned, const float*, const float*, int, bool);

    volatile long g_Hits = 0, g_Flesh = 0, g_FleshFx = 0, g_FleshNoFx = 0, g_PlayedGore = 0, g_PlayedPuff = 0;
    volatile long g_Filled = 0;
    long g_LastHits = 0;
    bool g_FleshNext = false; // the hit being handled struck a body (one thread: the client's events)

    // One bucket per weapon index AND flesh variant column: how often the lookup found nothing there
    // (hits counts every flesh lookup), plus the weapon's impactType and name - which (weapon, variant,
    // impactType) combination loses blood, straight from the console.
    struct WeaponBucket
    {
      volatile long hits;   // every flesh lookup for this weapon/variant
      volatile long nofx;
      int impactType = -2;  // -2 = not read yet (0 is a real impactType: default)
      const char* name = nullptr;
    };
    WeaponBucket g_Buckets[Weapon::WEAPON_LIMIT * FLESH_COLS] = {};

    volatile bool g_TableDumped = false;

    // Checks if a target location is reachable from a site address based on a specific memory pattern.
    bool SiteLooksStock(std::uintptr_t site, std::uintptr_t target)
    {
      const auto* p = reinterpret_cast<const std::uint8_t*>(site);
      if (p[0] != 0xE8)
        return false;
      const auto rel = *reinterpret_cast<const std::int32_t*>(p + 1);
      return site + 5 + rel == target;
    }

    // Checks if a given pointer address falls within a defined readable memory range.
    bool Readable(const void* p)
    {
      return reinterpret_cast<std::uintptr_t>(p) >= READABLE_MIN &&
             reinterpret_cast<std::uintptr_t>(p) < 0x7FFFFFFFFFFF;
    }

    // Returns the name of the effect definition if the provided definition is readable.
    const char* DefName(const void* def)
    {
      return Readable(def) ? static_cast<const Game::FxEffectDef*>(def)->name : nullptr;
    }

    // Returns the effect definition's name if it is readable, otherwise it returns a hyphen string.
    const char* SafeName(const Game::FxEffectDef* def)
    {
      return Readable(def) && Readable(def->name) ? def->name : "-";
    }

    // IW4x-32: the stock x64 impact table leaves flesh columns empty (measured: bolt-action rows have
    // no non-fatal flesh effect at all, one row none) - those hits bleed nothing. With cg_blood_fill
    // on (default), a flesh hit that found nothing gets the first flesh effect the loaded table has,
    // so every flesh hit shows blood. The caller's own no-fx flags (0x18, 0x8) still win.
    bool FillEnabled()
    {
      static const Game::dvar_t* fill = Game::Dvar_FindVar("cg_blood_fill");
      return fill && fill->current.enabled;
    }

    // Retrieves a cached flesh effect definition from the impact table, returning null if none is found.
    const Game::FxEffectDef* FleshFallback()
    {
      static const void* cachedTable = nullptr;
      static const Game::FxEffectDef* cachedDef = nullptr;
      auto* table = *reinterpret_cast<Game::FxImpactTable* const*>(IMPACT_TABLE);
      if (table == cachedTable)
        return cachedDef; // also the null answer, until the next level loads a new table
      cachedTable = table;
      cachedDef = nullptr;
      if (Readable(table) && Readable(table->table))
      {
        for (int row = 0; row < IMPACT_ROWS && !cachedDef; ++row)
        {
          for (int col = 0; col < FLESH_COLS; ++col)
          {
            if (Readable(table->table[row].flesh[col]))
            {
              cachedDef = table->table[row].flesh[col];
              break;
            }
          }
        }
      }
      return cachedDef;
    }

    // Performs lookups, increments global counters, and updates bucket statistics based on combat parameters.
    void LookupStub(void* a1, int a2, int weapon, int surface, unsigned flags, void** fx, void** fx2)
    {
      reinterpret_cast<Lookup_t>(LOOKUP)(a1, a2, weapon, surface, flags, fx, fx2);
      InterlockedIncrement(&g_Hits);
      g_FleshNext = surface == SURF_FLESH && (flags & 0x18u) == 0;
      if (surface != SURF_FLESH || weapon < 0 || weapon >= Weapon::WEAPON_LIMIT)
        return;
      if ((!fx || !*fx) && (flags & 0x18u) == 0 && (flags & 8u) == 0 && FillEnabled())
      {
        const auto* fallback = FleshFallback();
        if (fallback && fx)
        {
          *fx = const_cast<Game::FxEffectDef*>(fallback);
          InterlockedIncrement(&g_Filled);
        }
      }
      InterlockedIncrement(&g_Flesh);
      auto& bucket = g_Buckets[weapon * FLESH_COLS + static_cast<int>(flags & 3u)];
      InterlockedIncrement(&bucket.hits);
      if (fx && *fx)
      {
        InterlockedIncrement(&g_FleshFx);
        return;
      }
      InterlockedIncrement(&g_FleshNoFx);
      InterlockedIncrement(&bucket.nofx);
      if (bucket.impactType == -2)
      {
        const auto* def = Game::BG_GetWeaponDef(static_cast<unsigned>(weapon));
        bucket.impactType = Readable(def)
                                ? *reinterpret_cast<const int*>(reinterpret_cast<std::uintptr_t>(def) +
                                                                 WEAPON_IMPACT_TYPE)
                                : -1;
        const auto* complete = Game::BG_GetWeaponCompleteDef(static_cast<unsigned>(weapon));
        if (Readable(complete) && Readable(complete->szInternalName))
          bucket.name = complete->szInternalName;
      }
    }

    // The lookup says it was flesh, the play of its effect says where (the other play is the splash on a riot
    // shield). One spray a hit.
    void Bleed(const float* pos, const float* dir)
    {
      if (g_FleshNext && Readable(pos) && Readable(dir))
        Gore::HitBlood(pos, dir);
      g_FleshNext = false;
    }

    // Plays a gore effect on a specified client, incrementing a counter if the effect definition is provided.
    void PlayGoreStub(int localClientNum, const Game::FxEffectDef* fx, unsigned a3, const float* pos,
                      const float* dir, int a6, bool a7)
    {
      if (fx)
        InterlockedIncrement(&g_PlayedGore);
      reinterpret_cast<Play_t>(PLAY)(localClientNum, fx, a3, pos, dir, a6, a7);
    }

    // Plays a puff effect, increments a counter if the effect is valid, and calls a bleed function.
    void PlayPuffStub(int localClientNum, const Game::FxEffectDef* fx, unsigned a3, const float* pos,
                      const float* dir, int a6, bool a7)
    {
      if (fx)
        InterlockedIncrement(&g_PlayedPuff);
      Bleed(pos, dir);
      reinterpret_cast<Play_t>(PLAY)(localClientNum, fx, a3, pos, dir, a6, a7);
    }

    // Once: print the loaded impact table - each category's 4 flesh slots by name (or "-"), and how
    // many of its 31 non-flesh slots are filled. Says whether the zone file left flesh columns empty.
    void DumpTable()
    {
      if (g_TableDumped)
        return;
      g_TableDumped = true;
      auto* table = *reinterpret_cast<Game::FxImpactTable* const*>(IMPACT_TABLE);
      if (!Readable(table) || !Readable(table->table))
      {
        Logger::Print("IW4X32_BLOOD;table=none (no fx_impact asset loaded)\n");
        return;
      }
      Logger::Print("IW4X32_BLOOD;table={};rows={}\n",
                    Readable(table->name) ? table->name : "?", IMPACT_ROWS);
      for (int row = 0; row < IMPACT_ROWS; ++row)
      {
        const auto& entry = table->table[row];
        int filled = 0;
        for (int col = 0; col < NONFLESH_COLS; ++col)
        {
          if (Readable(entry.nonflesh[col]))
            ++filled;
        }
        Logger::Print("IW4X32_BLOOD;row={};nonflesh={};flesh={}", row, filled, SafeName(entry.flesh[0]));
        for (int col = 1; col < FLESH_COLS; ++col)
          Logger::Print("|{}", SafeName(entry.flesh[col]));
        Logger::Print("\n");
      }
      Logger::Print("IW4X32_BLOOD;noblood_fx={};gore_fx={}\n", DefName(*reinterpret_cast<void* const*>(NOBLOOD_FX)),
                    DefName(*reinterpret_cast<void* const*>(GORE_FX)));
    }

    // Logs various blood effect statistics if the hit count has changed, and also logs specific no-effect weapon
    // data if any no-effect hits occurred.
    void Report()
    {
      const long hits = g_Hits;
      if (hits == g_LastHits)
        return;
      g_LastHits = hits;
      const auto* blood = Game::Dvar_FindVar("cg_blood");
      // flesh_fx first: that is the field the live CHECK's --expect-console gate reads.
      Logger::Print("IW4X32_BLOOD;flesh_fx={};impacts={};flesh={};flesh_nofx={};fill={};played={}/{};cg_blood={}\n",
                    static_cast<long>(g_FleshFx), hits, static_cast<long>(g_Flesh),
                    static_cast<long>(g_FleshNoFx), static_cast<long>(g_Filled),
                    static_cast<long>(g_PlayedGore), static_cast<long>(g_PlayedPuff),
                    blood ? blood->current.enabled : -1);
      DumpTable();
      if (g_FleshNoFx > 0)
      {
        for (int w = 0; w < Weapon::WEAPON_LIMIT; ++w)
        {
          for (int col = 0; col < FLESH_COLS; ++col)
          {
            const auto& bucket = g_Buckets[w * FLESH_COLS + col];
            if (bucket.nofx == 0)
              continue;
            // the columns that NEVER find an effect are the real losers - print those even with one
            // hit; columns that find fx sometimes need >=2 to be worth a line.
            if (bucket.nofx == bucket.hits || bucket.nofx >= 2)
              Logger::Print("IW4X32_BLOOD;nofx w={};v={};x={}/{};it={};name={}\n", w, col,
                            static_cast<long>(bucket.nofx), static_cast<long>(bucket.hits), bucket.impactType,
                            bucket.name ? bucket.name : "?");
          }
        }
      }
    }
  }

  // Initializes the blood probe by checking for necessary lookups, registering a console variable, and hooking
  // specific game functions.
  IW4x32BloodProbe::IW4x32BloodProbe()
  {
    if (Dedicated::IsEnabled())
      return;

    if (!SiteLooksStock(LOOKUP_CALL, LOOKUP) || !SiteLooksStock(PLAY_GORE_CALL, PLAY) ||
        !SiteLooksStock(PLAY_PUFF_CALL, PLAY))
    {
      Logger::Print("IW4X32_BLOOD;disabled - the impact lookup/play calls are not where this was written for\n");
      return;
    }

    // IW4x-32: off switch - with it off the DLL changes nothing about stock blood (owner: every
    // extra gets one).
    Dvar::Register<bool>("cg_blood_fill", true, Game::DVAR_NONE,
                         "Give flesh hits an effect when the impact table has none");

    Utils::Hook(LOOKUP_CALL, LookupStub, HOOK_CALL).install()->quick();
    Utils::Hook(PLAY_GORE_CALL, PlayGoreStub, HOOK_CALL).install()->quick();
    Utils::Hook(PLAY_PUFF_CALL, PlayPuffStub, HOOK_CALL).install()->quick();
    Scheduler::Loop(Report, Scheduler::Pipeline::CLIENT, 30s);
    Logger::Print("IW4X32_BLOOD;probe on\n");
  }
}
