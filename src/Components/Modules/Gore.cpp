#include "Gore.hpp"
#include "GoreArt.hpp"
#include "Command.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"
#include "Materials.hpp"
#include "Scheduler.hpp"
#include "Weapon.hpp"

#include <cmath>

namespace Components
{
  // IW4x-32: the rows check_gore.py reads out of the built DLL. One string per row, one
  // contiguous run of bytes each - the Upscale::CVAR_SPECS route. A change here is seen by
  // the check; a range that drifted out of the task's spec fails the build instead of a
  // player's afternoon. RegisterDvars parses row 1 back and refuses to register a dvar that
  // disagrees with it, so the DLL's bytes and the live dvar can never drift apart.
  const char* const Gore::GORE_SPECS[5] = {
      "IW4X32-GORE2",
      "cg_goreLevel 0 2 2 archived",
      "wound_pool body=8 total=256 oldest=drop",
      "cg_blood_override 0 all_off",
      "gib_pool total=48 life=20000ms oldest=drop",
  };

  std::array<Gore::Wound, Gore::WOUNDS_TOTAL> Gore::Pool{};
  std::array<Gore::Gib, Gore::GIBS_TOTAL> Gore::Gibs{};
  std::array<Gore::BloodSprite, Gore::FX_TOTAL> Gore::BloodFx{};
  unsigned Gore::Stamp = 0;
  int Gore::Dropped = 0;
  unsigned Gore::Frames = 0;

  namespace
  {
    // ---------------------------------------------------------------- the settings door

    Dvar::Var CgGoreLevel;

    // The stock dvar, looked up by name and never registered by us: when the player turned
    // blood off, that wins over anything this module would draw (owner: cg_blood 0 turns
    // all of it off).
    //
    const Game::dvar_t* StockBlood()
    {
      static const Game::dvar_t* cached = Game::Dvar_FindVar("cg_blood");
      return cached;
    }

    // ---------------------------------------------------------------- the art
    //
    // The sprites reach the renderer the one way x64 offers without a zone of its own:
    // pixels compiled into the DLL (GoreArt.hpp, a deterministic downscale of the manifest
    // art) into a GfxImage through the engine's own Image_Setup, into a Material through
    // Components::Materials - the route upstream's Friends module uses for Steam avatars.
    // Built once, on the first frame a level actually wants gore; when the device says no
    // to the pixel lock, the console says so once and every sprite that needs it stays off.
    //
    struct Slot
    {
      const unsigned char* pixels; // 64*64 BGRA, GoreArt.hpp
      Game::Material* material;    // created once, kept for the life of the process
      int made;                    // 0 never tried, 1 got a material, 2 the device said no
    };

    constexpr int TEX = 64;

    Slot g_art[] = {
        {GoreArtWoundSmall, nullptr, 0},
        {GoreArtWoundLarge, nullptr, 0},
        {GoreArtWoundHead, nullptr, 0},
        {GoreArtGibArm, nullptr, 0},
        {GoreArtGibLeg, nullptr, 0},
        {GoreArtGibHead, nullptr, 0},
        {GoreArtStump, nullptr, 0},
        {GoreArtBloodSpray, nullptr, 0},
        {GoreArtBloodMist, nullptr, 0},
    };
    constexpr int ART_COUNT = static_cast<int>(sizeof(g_art) / sizeof(g_art[0]));
    static_assert(ART_COUNT == 9, "GoreArt.hpp must carry one array per slot");

    void ArtMake(Slot& slot, const char* name)
    {
      slot.made = 1;
      try
      {
        auto* image = Materials::CreateImage(name, TEX, TEX, 1, 0x1000003, D3DFMT_A8R8G8B8);
        if (image != nullptr && image->texture.map != nullptr)
        {
          D3DLOCKED_RECT locked{};
          if (image->texture.map->LockRect(0, &locked, nullptr, 0) >= 0)
          {
            const auto* src = slot.pixels;
            auto* dst = static_cast<unsigned char*>(locked.pBits);
            for (int row = 0; row < TEX; ++row)
            {
              std::memcpy(dst + static_cast<size_t>(row) * locked.Pitch,
                          src + static_cast<size_t>(row) * TEX * 4, TEX * 4);
            }
            image->texture.map->UnlockRect(0);
            slot.material = Materials::Create(name, image);
          }
        }
      }
      catch (...)
      {
        slot.material = nullptr;
      }
      if (slot.material == nullptr)
      {
        slot.made = 2;
        Logger::Print("gore: the art {} could not be made this session - the sprites that "
                      "need it stay off\n", name);
      }
    }

    Game::Material* ArtGet(const int index, const char* name)
    {
      auto& slot = g_art[index];
      if (slot.made == 0)
      {
        ArtMake(slot, name);
      }
      return slot.material;
    }

    int ArtReady()
    {
      int n = 0;
      for (const auto& slot : g_art)
      {
        n += slot.material != nullptr ? 1 : 0;
      }
      return n;
    }

    // ---------------------------------------------------------------- the little maths

    // the server's body queue sits right behind the players and their spare slots
    //
    constexpr int CORPSES_END = 64;

    float Dot(const float* a, const float* b)
    {
      return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    }

    // The one piece of string work this module does, and it is done on one short name at a
    // death, never in a frame. Case-insensitive substring, no allocations, no locale.
    //
    bool IsUpperChar(const char c)
    {
      return c >= 'A' && c <= 'Z';
    }

    bool ContainsAny(const char* const text, const char* const* words, const int count)
    {
      if (text == nullptr)
      {
        return false;
      }
      for (int w = 0; w < count; ++w)
      {
        const char* needle = words[w];
        for (const char* at = text; *at != '\0'; ++at)
        {
          int i = 0;
          while (needle[i] != '\0')
          {
            const char c = at[i];
            if (c == '\0')
            {
              break;
            }
            const char want = IsUpperChar(needle[i]) ? static_cast<char>(needle[i] + 32) : needle[i];
            const char got = IsUpperChar(c) ? static_cast<char>(c + 32) : c;
            if (got != want)
            {
              break;
            }
            ++i;
          }
          if (needle[i] == '\0')
          {
            return true;
          }
        }
      }
      return false;
    }

    // Every read of a pose goes through this first. A pose origin the client never built,
    // or one that is not a number, must never reach the pool or the projector: a NaN past
    // the sprite's range test is an infinity in the draw stream, and that is the one mistake
    // a bounded pool cannot bound. (Comparisons answer false for NaN, so the range tests
    // below would let it through - this is what stops it.)
    //
    bool Finite3(const float* v)
    {
      return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]);
    }

    // A deterministic wobble for spawn jitter / spin: no rand() anywhere a frame reads, so
    // one seed always gives the same limb the same throw.
    //
    float Seed01(unsigned& seed)
    {
      seed = seed * 1664525u + 1013904223u;
      return static_cast<float>((seed >> 8) & 0xFFFFFF) * (1.0f / 16777216.0f);
    }

    // The game measures in inches; the sizes and speeds in this file are written in metres.
    //
    constexpr float INCHES = 39.37f;

    // Where a limb or a wound sits: the body's own bone, so it follows a falling corpse. The
    // bone names are the ones every MW2 multiplayer body has.
    //
    bool BodyPoint(const Game::centity_s& cent, const int bone, float out[3])
    {
      static const char* const BONES[6] = {"j_shoulder_le", "j_shoulder_ri", "j_hip_le",
                                           "j_hip_ri",      "j_head",        "j_spineupper"};
      const auto name = Game::SL_FindString(BONES[bone >= 0 && bone < 6 ? bone : 5]);
      const auto* obj = Game::Com_GetClientDObj(cent.nextState.number, 0);
      return name != 0 && obj != nullptr && Game::CG_DObjGetWorldTagPos(&cent, obj, name, out) != 0 &&
             Finite3(out);
    }

    // The entity that shows this dead client: his corpse, which the server puts down a moment
    // after the obituary, and until then the player himself. The nearest corpse to where he
    // died is the one, an older one of his may still lie elsewhere.
    //
    const Game::centity_s* FindCorpse(const int clientNum, const float* spot)
    {
      const Game::centity_s* best = nullptr;
      float bestAway = 0.0f;
      for (int e = Game::MAX_CLIENTS; e < CORPSES_END; ++e)
      {
        const auto& cent = Game::cg_entitiesArray[e].entity;
        if (!cent.nextValid || cent.nextState.eType != Game::ET_PLAYER_CORPSE ||
            cent.nextState.clientNum != clientNum)
        {
          continue;
        }
        const float d[3] = {cent.pose.origin[0] - spot[0], cent.pose.origin[1] - spot[1],
                            cent.pose.origin[2] - spot[2]};
        const float away = Dot(d, d);
        if (best == nullptr || away < bestAway)
        {
          best = &cent;
          bestAway = away;
        }
      }
      return best;
    }

    bool IsCorpseOf(const int entNum, const int clientNum)
    {
      const auto& cent = Game::cg_entitiesArray[entNum].entity;
      return cent.nextValid && cent.nextState.eType == Game::ET_PLAYER_CORPSE &&
             cent.nextState.clientNum == clientNum;
    }

    // Nothing of this is drawn through a wall, or through somebody who stands in front of it. The
    // viewer's own body does not count, and neither does what is hit right at the point: that is
    // the body the wound is on.
    //
    bool InSight(const float* eye, const float* point)
    {
      Game::trace_t trace{};
      Game::CG_LocationalTrace(&trace, eye, point, -1, 1 /* CONTENTS_SOLID */);
      if (trace.fraction <= 0.97f)
      {
        return false;
      }
      const auto* cg = Game::CL_GetLocalClientGlobals(0);
      const float d[3] = {point[0] - eye[0], point[1] - eye[1], point[2] - eye[2]};
      Game::trace_t body{};
      Game::CG_LocationalTrace(&body, eye, point, cg != nullptr ? cg->predictedPlayerState.clientNum : -1,
                               0x2000000 /* CONTENTS_BODY */);
      return body.fraction >= 1.0f || (1.0f - body.fraction) * sqrtf(Dot(d, d)) < 0.75f * INCHES;
    }

    // ---------------------------------------------------------------- the level's counters

    int g_limbsCut;   // dismemberments this level, for goreStats
    int g_obituaries; // obituaries through the door this level
    int g_deaths;     // evidence lines printed this level (DEATH_LOG, below)
    int g_woundsDrawn; // wound sprites the last renderer frame issued
    int g_woundsCut;  // limb sprites the last renderer frame issued (level 2)
    // IW4x-32: wound sprites issued since the level loaded. The status line's drawn= is
    // this, not the last frame's: a snapshot answers "is a corpse in view at the very
    // moment of the line" - a 5-min run with 18 wounds printed drawn=0 eleven times
    // because each 30 s line landed while the spectator looked away. The cumulative
    // answers what the line is asked: has the draw path ever actually handed one over.
    //
    int g_woundsDrawnRun;
    int g_statusAt;   // the last IW4X32_GORE line's cg time
    int g_lastTime;   // client clock at the last integration step
  }

  // ---------------------------------------------------------------- p2: the blast's rule
  //
  // Why this is a hand-rolled ballistic pool and not the engine's flesh system: the stock
  // CG_CreateFleshBSP needs a PhysPreset asset and a source model the pinned x64 fastfiles
  // do not hand out, and shipping a .ff zone to hold one is the larger route the task's
  // own "smallest route that works" argues against. The pieces are bounded, deterministic
  // per seed, and they bounce off the world the client already has (CG_LocationalTrace).

  namespace
  {
    constexpr float LIMB_SIZE[Gore::LIMB_COUNT] = {0.24f * INCHES, 0.24f * INCHES, 0.30f * INCHES, 0.30f * INCHES,
                                                   0.16f * INCHES};

    int GibArt(const int limb)
    {
      switch (limb)
      {
      case Gore::LIMB_ARM_LEFT:
      case Gore::LIMB_ARM_RIGHT:
        return 3; // gib_arm
      case Gore::LIMB_LEG_LEFT:
      case Gore::LIMB_LEG_RIGHT:
        return 4; // gib_leg
      default:
        return 5; // gib_head
      }
    }

    // The weapons whose death throws a body apart. The one word the client is given about
    // what killed a player is the weapon (see the door below), so this list is ours: plain
    // lower-case fragments of MW2's own weapon names, and a weapon it does not know is a
    // death it does not decorate. A miss leaves the corpse exactly as the game draws it; a
    // false hit would have to be a weapon that does not explode, and none of these is.
    //
    constexpr int BLAST_COUNT = 20;
    const char* const BLAST_WEAPONS[BLAST_COUNT] = {
        "grenade", // thrown and launched, in every caliber and map variant
        "rpg",
        "smaw",
        "javelin",
        "strela",
        "bgm",     // the helicopter's own missiles
        "bomb",    // airburst, cluster, dropped, and the suicide vest
        "c4",
        "claymore",
        "satchel",
        "mine",    // the directional anti-tank charge
        "detonator",
        "mortar",
        "howitzer",
        "orbit",   // the orbital strikes
        "b52",
        "warplane",
        "hellfire",
        "exploder", // the map's own charges and barrels
        "explosive",
    };

    // The blast takes legs and arms, and the head too at close range (task text: "arm,
    // leg, head only at very close range"). The client is never told how far the charge
    // was: an obituary names a killer and how, not a distance, and a hand-thrown grenade
    // off the chest and a mortar marker eight fields away are the same death on the wire.
    // So the split is made on the weapon and written down as such: the ones a person
    // throws, fires or drops at someone's feet take the head as well as the legs; the rest
    // stops at the legs.
    //
    constexpr int CLOSE_BLAST_COUNT = 7;
    const char* const CLOSE_BLASTS[CLOSE_BLAST_COUNT] = {
        "grenade", // thrown and launched: it lands where they stand
        "rpg", // the launcher's own warhead, and everything that flies like it
        "smaw",
        "javelin",
        "strela",
        "bomb", // the dropped ones and the vest land on the body
        "c4", // set against a wall they lean on
    };

    // The blast answers from both things the death names: the means of death, when it is
    // one of the five the game reserves for going off, and the weapon's own name, for the
    // ordinary weapon index the splash of a launcher or a killstreak arrives under.
    //
    // The five are a closed set on purpose - MOD_EXPLOSIVE_BULLET (3) is a bullet that
    // hurts like an explosion and is not one, and a bullet is not a body being taken apart.
    //
    bool BlastMod(const Game::meansOfDeath_t mod)
    {
      return mod == Game::MOD_GRENADE || mod == Game::MOD_GRENADE_SPLASH ||
             mod == Game::MOD_PROJECTILE || mod == Game::MOD_PROJECTILE_SPLASH ||
             mod == Game::MOD_EXPLOSIVE;
    }

    bool BlastDeath(const char* const weapon, const Game::meansOfDeath_t mod)
    {
      return BlastMod(mod) || ContainsAny(weapon, BLAST_WEAPONS, BLAST_COUNT);
    }

    // IW4x-32: the wire says WHAT killed a man, never HOW - the 1400+ mod keys are the
    // icon ladder of weaponless deaths, and a rocket kill arrives as the launcher's own
    // index (the obit handler reads the def the same way for its icon; 0x1400AEF70 reads
    // its kill token out of the def too). The asset answers the how: a weapon that leaves
    // the hand as a grenade or flies as a rocket/missile is the one that takes a body
    // apart. The throwing knife is the only grenade-classed weapon that does not explode,
    // and it goes back.
    //
    bool BlastDefWeapon(const int weaponIndex)
    {
      // Components::Weapon's own constant - this namespace sits above the obituary door's
      // DEATH_MOD_BASE, and it is the same limit either way.
      //
      if (weaponIndex < 0 || weaponIndex >= Components::Weapon::WEAPON_LIMIT)
      {
        return false; // a mod key, not a weapon - BlastMod already had its chance
      }
      const auto* def = Game::BG_GetWeaponDef(static_cast<unsigned int>(weaponIndex));
      if (def == nullptr)
      {
        return false;
      }
      if (def->weapClass == Game::WEAPCLASS_THROWINGKNIFE)
      {
        return false;
      }
      return def->weapType == Game::WEAPTYPE_GRENADE || def->weapType == Game::WEAPTYPE_PROJECTILE;
    }

    int BlastLimbs(const char* const weapon, const Game::meansOfDeath_t mod, int* limbs)
    {
      limbs[0] = Gore::LIMB_LEG_LEFT;
      limbs[1] = Gore::LIMB_LEG_RIGHT;
      // A direct detonation - MOD_GRENADE / MOD_PROJECTILE rather than the splash of one -
      // is the charge going off at the man, and that is the very close range the task names.
      //
      const bool close = mod == Game::MOD_GRENADE || mod == Game::MOD_PROJECTILE ||
                         ContainsAny(weapon, CLOSE_BLASTS, CLOSE_BLAST_COUNT);
      if (!close)
      {
        return 2;
      }
      // IW4x-32 (2026-12-21): the head was counted but never written - limbs[2] was whatever the
      // stack held, and TearLimbs indexed LIMB_SIZE with it (client crash on the 3rd airstrike kill).
      limbs[2] = Gore::LIMB_HEAD;
      return 3;
    }

  }

  // The pool's own eviction. The oldest thing in the pool is what a new one pushes out -
  // the newest wound is the one a player is looking at, and the bound is the bound.
  //
  void Gore::FreeOldestGib()
  {
    int oldest = -1;
    int oldestBirth = 0x7FFFFFFF;
    for (size_t i = 0; i < Gibs.size(); ++i)
    {
      if (Gibs[i].used && Gibs[i].birthTime < oldestBirth)
      {
        oldestBirth = Gibs[i].birthTime;
        oldest = static_cast<int>(i);
      }
    }
    if (oldest >= 0)
    {
      Gibs[static_cast<size_t>(oldest)].used = false;
    }
  }

  void Gore::FreeOldestFx()
  {
    int oldest = -1;
    int oldestBirth = 0x7FFFFFFF;
    for (size_t i = 0; i < BloodFx.size(); ++i)
    {
      if (BloodFx[i].used && BloodFx[i].birthTime < oldestBirth)
      {
        oldestBirth = BloodFx[i].birthTime;
        oldest = static_cast<int>(i);
      }
    }
    if (oldest >= 0)
    {
      BloodFx[static_cast<size_t>(oldest)].used = false;
    }
  }

  // A burst of blood at a point: the spray falls in under a second, the mist hangs for
  // two.
  //
  void Gore::SpawnBlood(const float* origin, const float* dir, const int count, const int time,
                        const int kind, unsigned& seed)
  {
    for (int i = 0; i < count; ++i)
    {
      auto* slot = &BloodFx[0];
      for (auto& fx : BloodFx)
      {
        if (!fx.used)
        {
          slot = &fx;
          break;
        }
      }
      // if every slot was used, slot stayed [0] and the oldest is what it gives up
      if (slot->used)
      {
        FreeOldestFx();
        for (auto& fx : BloodFx)
        {
          if (!fx.used)
          {
            slot = &fx;
            break;
          }
        }
      }
      slot->used = true;
      slot->pos[0] = origin[0];
      slot->pos[1] = origin[1];
      slot->pos[2] = origin[2];
      slot->vel[0] = (dir[0] * 2.2f + (Seed01(seed) - 0.5f) * 1.6f) * INCHES;
      slot->vel[1] = (dir[1] * 2.2f + (Seed01(seed) - 0.5f) * 1.6f) * INCHES;
      slot->vel[2] = (dir[2] * 1.2f + 1.0f + Seed01(seed) * 1.8f) * INCHES;
      slot->size = (kind == 0 ? 0.18f + Seed01(seed) * 0.14f : 0.55f + Seed01(seed) * 0.4f) * INCHES;
      slot->birthTime = time;
      slot->lifeMs = kind == 0 ? 700 : 1800;
      slot->kind = kind;
    }
  }

  // ---------------------------------------------------------------- the obituary door
  //
  // CG's obituary handler, 0x1400AEF70: the one place the client is told "this client
  // died, by that hand, by this means". A stock server already sends it and all this does
  // is read it.
  //
  // The three arguments, read off the handler and off its one call site in the pinned
  // image (0x1400AE896: MOV RDX,R14 / SHL R8D,8 / MOVZX EAX,R15B / OR R8D,EAX):
  //
  //   ecx  the local client          rdx  the death itself, an int*
  //   r8d  the weapon that did it, a 16-bit index the caller builds out of two message
  //        bytes (high byte body+0x1C0, low byte body+0xA4)
  //
  // Inside, the handler reads the victim at +0x7C and the killer at +0x80 - it checks both
  // against the eighteen client infos and prints nothing for one that is not there. The
  // hook reads the same two words, which the handler only gets to after this point.
  //
  // The hook takes the handler's first SEVEN bytes: MOV RAX,RSP (48 8B C4) and MOV
  // [RAX+8],RBX (48 89 58 08). Both are whole instructions and neither cares where it is
  // executed, which is what a trampoline may replay; eight bytes would cut the third one
  // half way through, and eleven or fifteen would take a register the handler has not
  // saved yet.
  //
  namespace
  {
    using Obituary = void (*)(int localClientNum, const int* death, unsigned int weaponKey);
    constexpr std::uintptr_t OBITUARY = 0x1400AEF70;
    constexpr std::uint8_t OBITUARY_STOCK[7] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08};
    constexpr int OBIT_VICTIM = 0x7C / 4; // the client that died
    constexpr int OBIT_KILLER = 0x80 / 4; // whose hand, -1 for the world

    // What the third argument is: the weapon that did the killing, or, for a death with no
    // weapon of its own, the game's base-game weapon limit (1400, Components::Weapon's own
    // constant) plus the means of death. The handler proves it: its ladder runs from 0x580
    // (1408) through 0x587 and paints 0x580 melee, 0x581 headshot, 0x582 crush, 0x583
    // falling, 0x584 suicide, 0x585 plain dying, 0x587 impact - which is MOD_MELEE 8,
    // MOD_HEAD_SHOT 9, MOD_CRUSH 10, MOD_FALLING 11, MOD_SUICIDE 12, MOD_TRIGGER_HURT 13
    // and MOD_IMPACT 15, all seven, off by exactly 1400. Everything below 0x578 is a weapon
    // index, and the gaps at 1414 and 1400..1407 are the deaths it gives no icon of its own.
    //
    // 1400 in the stock image, and this build's own limit here: Weapon.cpp moves the handler's ladder with the
    // tables (a headshot arrives as 0x969 = 2400 + 9).
    //
    constexpr unsigned int DEATH_MOD_BASE = Components::Weapon::WEAPON_LIMIT;

    // The means of death of a death that named one, MOD_UNKNOWN for one that named a
    // weapon instead.
    //
    Game::meansOfDeath_t DeathMod(const unsigned int deathKey)
    {
      if (deathKey < DEATH_MOD_BASE || deathKey - DEATH_MOD_BASE >= Game::MOD_NUM)
      {
        return Game::MOD_UNKNOWN;
      }
      return static_cast<Game::meansOfDeath_t>(deathKey - DEATH_MOD_BASE);
    }

    Obituary g_obituary = nullptr;

    // One short console line per kill shape, to the first few, and then once that the rest
    // stopped: a run has to be able to tell "that weapon is not on the blast list" from
    // "the door was never put on", and the same line is what says a weapon name arrived
    // empty. Shape = the name, whether it was read as a blast, and whether the head.
    //
    constexpr int DEATH_LOG = 24;
    std::uint64_t g_deathShapes[DEATH_LOG]{};
    int g_observed; // kill-shape evidence lines printed this level (see the hook)
  }

  // The trampoline's target. A free function so its signature is the stock one by
  // spelling: one death per call, nothing a frame would notice.
  //
  static void GoreObituary_Hk(const int localClientNum, const int* const death,
                              const unsigned int weaponKey)
  {
    ++g_obituaries;

    if (death == nullptr)
    {
      if (g_obituary != nullptr)
      {
        g_obituary(localClientNum, death, weaponKey);
      }
      return;
    }

    const int victim = death[OBIT_VICTIM];

    if (victim >= 0 && victim < Game::MAX_CLIENTS && Components::Gore::WoundsActive())
    {
      const auto* cg = Game::CL_GetLocalClientGlobals(localClientNum);
      if (cg != nullptr && cg->time > 0)
      {
        // What the game says killed him. An index over the base game's weapon table is a
        // slot this build's array does not cover, and NameAt answers "" for that and for a
        // weapon nobody loaded.
        //
        const char* const weapon = Components::Weapon::NameAt(static_cast<int>(weaponKey));
        const auto mod = DeathMod(weaponKey);
        // IW4x-32: the asset check joins the name list - the last run's server log showed
        // kill after kill by at4_mp / remotemissile_projectile_mp (MOD_PROJECTILE[_SPLASH])
        // while no shape line printed: the obit gave the weapon index, the ladder gave
        // MOD_UNKNOWN, and neither name fragment is in BLAST_WEAPONS.
        //
        const bool blast = BlastDeath(weapon, mod) || BlastDefWeapon(static_cast<int>(weaponKey));
        const bool head = mod == Game::MOD_HEAD_SHOT;

        // IW4x-32: first what the death actually was - the key, the name, the asset's own
        // type and class, and the verdicts. Until a run can read this, the shape log below
        // only says "not blast" without letting anyone check why - and a whole 5-min run
        // of at4 kills read "not blast" with nothing to argue back (2026-12-24).
        //
        if (g_observed < DEATH_LOG)
        {
          ++g_observed;
          const auto* const ddef =
              weaponKey < DEATH_MOD_BASE ? Game::BG_GetWeaponDef(weaponKey) : nullptr;
          Logger::Print("gore: obit key {:#x} name {} def {} class {} -> {}{}\n", weaponKey,
                        weapon, ddef != nullptr ? static_cast<int>(ddef->weapType) : -1,
                        ddef != nullptr ? static_cast<int>(ddef->weapClass) : -1,
                        blast ? "blast" : "quiet", head ? ", headshot" : "");
        }

        if (head || blast)
        {
          const auto shape = static_cast<std::uint64_t>(weaponKey) ^
                             (blast ? 0x10000ull : 0ull) ^ (head ? 0x20000ull : 0ull);
          // (the shape is the death key with the two verdicts on it: one line per way a
          // death was read, not one per death)
          bool seen = false;
          for (int i = 0; i < DEATH_LOG; ++i)
          {
            seen = seen || g_deathShapes[i] == shape;
          }
          if (!seen)
          {
            if (g_deaths < DEATH_LOG)
            {
              g_deathShapes[g_deaths++] = shape;
              Logger::Print("gore: {} died by {} ({:#x}) - {}{}\n", victim, weapon, weaponKey,
                            blast ? "blast" : "not blast", head ? ", headshot" : "");
            }
            else if (g_deaths == DEATH_LOG)
            {
              ++g_deaths;
              Logger::Print("gore: {} deaths later - the rest of the kill shapes stay quiet\n",
                            DEATH_LOG);
            }
          }
        }

        // The fatal hit leaves its wound. Beyond the one headshot answer above the protocol
        // names no bone for another player's death, so the wound sits on the torso.
        //
        Components::Gore::RecordHit(victim, head ? Gore::LIMB_HEAD : Gore::BONE_CHEST,
                                    head ? Gore::WOUND_SIZE_HEAD : Gore::WOUND_SIZE_LARGE);

        if (blast)
        {
          // p2: the blast tore this one apart. Its position is the body's own - the corpse
          // the client is about to draw is exactly where the round ended the man - but only
          // when the client actually placed that body (Finite3: a pose it never built must
          // not seed a limb).
          //
          const auto& cent = Game::cg_entitiesArray[victim].entity;
          if (Finite3(cent.pose.origin) && Finite3(cent.pose.angles))
          {
            Gore::TearLimbs(victim, const_cast<float*>(cent.pose.origin), cent.pose.angles,
                            weapon, mod, cg->time);
          }
        }
      }
    }

    g_obituary(localClientNum, death, weaponKey);
  }

  // ---------------------------------------------------------------- the wound pool

  template<typename Predicate>
  bool Gore::EvictOldest(Predicate pred)
  {
    int oldest = -1;
    unsigned oldestStamp = 0xFFFFFFFFu;
    for (size_t i = 0; i < Pool.size(); ++i)
    {
      const auto& wound = Pool[i];
      if (wound.used && wound.stamp < oldestStamp && pred(wound))
      {
        oldest = static_cast<int>(i);
        oldestStamp = wound.stamp;
      }
    }
    if (oldest < 0)
    {
      return false;
    }
    Pool[static_cast<size_t>(oldest)].used = false;
    ++Dropped;
    return true;
  }

  int Gore::BodyCount(const int clientNum)
  {
    int n = 0;
    for (const auto& wound : Pool)
    {
      if (wound.used && wound.clientNum == clientNum)
      {
        ++n;
      }
    }
    return n;
  }

  int Gore::TotalUsed()
  {
    int n = 0;
    for (const auto& wound : Pool)
    {
      n += wound.used ? 1 : 0;
    }
    return n;
  }

  bool Gore::WoundsActive()
  {
    if (CgGoreLevel.get<int>() < 1)
    {
      return false;
    }
    const auto* blood = StockBlood();
    return blood == nullptr || blood->current.integer != 0;
  }

  void Gore::RecordHit(const int clientNum, const int bone, const int magnitude)
  {
    if (!WoundsActive() || clientNum < 0 || clientNum >= Game::MAX_CLIENTS)
    {
      return;
    }
    int size = magnitude;
    if (size < WOUND_SIZE_SMALL)
    {
      size = WOUND_SIZE_SMALL;
    }
    if (size >= WOUND_SIZE_COUNT)
    {
      size = WOUND_SIZE_COUNT - 1;
    }

    // One bone, one wound: a repeat hit on the same spot enlarges rather than tiles, the
    // way a real entry and its friends do not punch identical holes side by side.
    //
    for (auto& wound : Pool)
    {
      if (wound.used && wound.clientNum == clientNum && wound.bone == bone)
      {
        if (size > wound.size)
        {
          wound.size = size;
        }
        wound.stamp = ++Stamp;
        return;
      }
    }

    // Room first: the oldest wound of this body goes when the body is full, the oldest
    // wound anywhere goes when the scene is full (owner: oldest dropped first). When even
    // eviction cannot make room, the new hit simply does not get a slot - bounded means
    // bounded.
    //
    bool room = true;
    while (BodyCount(clientNum) >= WOUNDS_PER_BODY)
    {
      if (!EvictOldest([clientNum](const Wound& wound) { return wound.clientNum == clientNum; }))
      {
        room = false;
        break;
      }
    }
    while (room && TotalUsed() >= WOUNDS_TOTAL)
    {
      if (!EvictOldest([](const Wound&) { return true; }))
      {
        room = false;
        break;
      }
    }
    if (!room)
    {
      return;
    }

    for (auto& wound : Pool)
    {
      if (!wound.used)
      {
        wound.used = true;
        wound.clientNum = clientNum;
        wound.bone = bone;
        wound.size = size;
        wound.stamp = ++Stamp;
        wound.entNum = -1;
        wound.time = Game::CL_GetLocalClientGlobals(0)->time;
        for (int i = 0; i < 3; ++i)
        {
          wound.died[i] = Game::cg_entitiesArray[clientNum].entity.pose.origin[i];
        }
        return;
      }
    }
  }

  void Gore::HitBlood(const float* pos, const float* dir)
  {
    const auto* cg = Game::CL_IsCgameInitialized() ? Game::CL_GetLocalClientGlobals(0) : nullptr;
    if (cg == nullptr || !WoundsActive() || !Finite3(pos) || !Finite3(dir))
    {
      return;
    }
    static unsigned seed = 1;
    SpawnBlood(pos, dir, 2, cg->time, 0, seed);
    SpawnBlood(pos, dir, 1, cg->time, 1, seed);
    for (auto& fx : BloodFx) // a bullet's, not a blast's
    {
      if (fx.used && fx.birthTime == cg->time && fx.pos[0] == pos[0] && fx.pos[1] == pos[1] && fx.pos[2] == pos[2])
      {
        fx.size *= 0.5f;
      }
    }
  }

  // ---------------------------------------------------------------- p2: tearing and flying

  void Gore::TearLimbs(const int clientNum, float* origin, const float* facing,
                       const char* const weapon, const int mod, const int time)
  {
    int limbs[LIMB_COUNT];
    const int n = BlastLimbs(weapon, static_cast<Game::meansOfDeath_t>(mod), limbs);

    // The body's facing (the pose angles it died with): the blast threw what it took away
    // from the charge; the client's best reading of "away" is along the body's front-back
    // axis, seeded per death so one death always throws its limbs the same way.
    //
    const float yawRad = facing[1] * (3.14159265358979f / 180.0f);
    const float fwd[3] = {cosf(yawRad), sinf(yawRad), 0.0f};
    unsigned seed = static_cast<unsigned>(clientNum) * 2246822519u + static_cast<unsigned>(time);

    for (int i = 0; i < n; ++i)
    {
      const int limb = limbs[i];
      float at[3];
      if (!BodyPoint(Game::cg_entitiesArray[clientNum].entity, limb, at))
      {
        continue; // no body on this client to take it off
      }

      Gib flying{};
      flying.used = true;
      flying.clientNum = clientNum;
      flying.limb = limb;
      flying.pos[0] = at[0];
      flying.pos[1] = at[1];
      flying.pos[2] = at[2];
      flying.from[0] = origin[0];
      flying.from[1] = origin[1];
      flying.from[2] = origin[2];
      // arms and legs leave to the side the body presents to the charge (left limbs along
      // +fwd, right limbs against it - what reads as a body spinning open), upward always
      const float away = (limb == LIMB_ARM_LEFT || limb == LIMB_LEG_LEFT || limb == LIMB_HEAD)
                             ? 1.0f
                             : -1.0f;
      const float kick = (3.4f + Seed01(seed) * 3.2f) * INCHES;
      flying.vel[0] = fwd[0] * away * kick + (Seed01(seed) - 0.5f) * 1.4f * INCHES;
      flying.vel[1] = fwd[1] * away * kick + (Seed01(seed) - 0.5f) * 1.4f * INCHES;
      flying.vel[2] = (3.0f + Seed01(seed) * 2.6f) * INCHES;
      flying.spinAxis[0] = Seed01(seed) * 2.0f - 1.0f;
      flying.spinAxis[1] = Seed01(seed) * 2.0f - 1.0f;
      flying.spinAxis[2] = Seed01(seed) * 2.0f - 1.0f;
      flying.spinRate = 6.0f + Seed01(seed) * 8.0f;
      flying.size = LIMB_SIZE[limb];
      flying.birthTime = time;
      flying.restTime = -1;
      flying.seed = seed;

      bool placed = false;
      while (!placed)
      {
        for (auto& gib : Gibs)
        {
          if (!gib.used)
          {
            gib = flying;
            placed = true;
            break;
          }
        }
        if (!placed)
        {
          FreeOldestGib(); // bounded: the oldest limb in flight makes room, fade or no fade
        }
      }

      // the stump's blood: a short spray out of the body and a mist that hangs beside it
      const float dir[3] = {fwd[0] * away, fwd[1] * away, 0.25f};
      SpawnBlood(at, dir, 3, time, 0, seed);
      SpawnBlood(at, dir, 1, time, 1, seed);
    }

    ++g_limbsCut;
    Logger::Print("gore: {} (mod {}) took {} limb(s) from client {}\n",
                  weapon[0] != '\0' ? weapon : "the world", mod, n, clientNum);
  }

  void Gore::AdvanceGibs(const int now, const int last)
  {
    if (now <= last)
    {
      return;
    }
    const float dt = static_cast<float>(now - last) * 0.001f;
    if (dt <= 0.0f || dt > 0.25f)
    {
      return; // a stall or a level skip: pieces freeze where they are, they do not teleport
    }

    for (auto& gib : Gibs)
    {
      if (!gib.used)
      {
        continue;
      }
      if (now - gib.birthTime >= GIB_LIFE_MS)
      {
        gib.used = false; // the hard bound, settled or not (gib_pool life= in GORE_SPECS)
        continue;
      }
      if (gib.restTime >= 0)
      {
        continue; // at rest until the bound takes it
      }

      // gravity + one world trace per piece: the cheap half of a physics engine, and all
      // the half a bounded billboard needs.
      //
      gib.vel[2] -= 19.6f * INCHES * dt;
      const float moved[3] = {gib.pos[0] + gib.vel[0] * dt, gib.pos[1] + gib.vel[1] * dt,
                              gib.pos[2] + gib.vel[2] * dt};
      Game::trace_t trace{};
      Game::CG_LocationalTrace(&trace, gib.pos, moved, -1, 1 /* CONTENTS_SOLID */);
      if (trace.fraction < 1.0f && !trace.startsolid)
      {
        for (int i = 0; i < 3; ++i)
        {
          gib.pos[i] += (moved[i] - gib.pos[i]) * trace.fraction;
        }
        const float into = Dot(gib.vel, trace.normal);
        for (int i = 0; i < 3; ++i)
        {
          gib.vel[i] = (gib.vel[i] - trace.normal[i] * into) * 0.45f - trace.normal[i] * into * 0.3f;
        }
        gib.spinRate *= 0.6f;
        if (sqrtf(Dot(gib.vel, gib.vel)) < 0.4f * INCHES)
        {
          gib.restTime = now; // resting; the life bound still owns it
          gib.vel[0] = gib.vel[1] = gib.vel[2] = 0.0f;
        }
      }
      else
      {
        gib.pos[0] = moved[0];
        gib.pos[1] = moved[1];
        gib.pos[2] = moved[2];
      }
    }

    for (auto& fx : BloodFx)
    {
      if (!fx.used)
      {
        continue;
      }
      if (now - fx.birthTime >= fx.lifeMs)
      {
        fx.used = false;
        continue;
      }
      fx.vel[2] -= (fx.kind == 0 ? 9.8f : 0.4f) * INCHES * dt; // spray falls, mist drifts
      fx.pos[0] += fx.vel[0] * dt;
      fx.pos[1] += fx.vel[1] * dt;
      fx.pos[2] += fx.vel[2] * dt;
    }
  }

  // ---------------------------------------------------------------- the counters the console reads

  int Gore::ActiveWounds()
  {
    return TotalUsed();
  }

  int Gore::ActiveLimbs()
  {
    int n = 0;
    for (const auto& gib : Gibs)
    {
      n += gib.used ? 1 : 0;
    }
    return n;
  }

  int Gore::DrawnWounds()
  {
    return g_woundsDrawn;
  }

  int Gore::DroppedWounds()
  {
    return Dropped;
  }

  // ---------------------------------------------------------------- the frames

  void Gore::ClearWounds()
  {
    for (auto& wound : Pool)
    {
      wound.used = false;
    }
    for (auto& gib : Gibs)
    {
      gib.used = false;
    }
    for (auto& fx : BloodFx)
    {
      fx.used = false;
    }
    Stamp = 0;
    Dropped = 0;
    g_limbsCut = 0;
    g_obituaries = 0;
    g_deaths = 0;
    g_observed = 0;
    for (auto& shape : g_deathShapes)
    {
      shape = 0;
    }
    g_woundsDrawn = 0;
    g_woundsCut = 0;
    g_woundsDrawnRun = 0;
    g_statusAt = 0;
    g_lastTime = 0;
  }

  void Gore::Frame()
  {
    ++Frames;

    if (!Game::CL_IsCgameInitialized())
    {
      return;
    }
    const auto* cg = Game::CL_GetLocalClientGlobals(0);
    if (cg == nullptr || cg->time <= 0)
    {
      return;
    }

    AdvanceGibs(cg->time, g_lastTime);
    g_lastTime = cg->time;

    // The one status line every 30 s while a level is live (review 2026-12-20: IW4X32_GORE,
    // the IW4X32_GFX route). The CLIENT pipeline only runs while playing, which is the
    // "connected" that was asked for.
    //
    // While limbs are in flight the same line comes every 2 s instead: the flight is the
    // short-lived half of the feature (GIB_LIFE_MS), and a line only every 30 s can miss
    // it entirely - the same argument that made the run print one line per kill shape. The
    // line itself is unchanged, so a reader sees the same row, more often, exactly when it
    // says something new.
    //
    // IW4x-32: the same short-cadence argument while a store holds work nothing has seen
    // drawn yet: with wounds but no evidence line yet, the run must not wait 30 s to find
    // out the draw path is dead.
    //
    const int cadence = ActiveLimbs() > 0 || (ActiveWounds() > 0 && g_woundsDrawnRun == 0)
                            ? 2000
                            : 30000;
    if (g_statusAt != 0 && cg->time - g_statusAt < cadence)
    {
      return;
    }
    g_statusAt = cg->time;
    Logger::Print("IW4X32_GORE;level={};wounds={};drawn={};limbs={}\n", CgGoreLevel.get<int>(),
                  ActiveWounds(), g_woundsDrawnRun, ActiveLimbs());
  }

  namespace
  {
    // One projected billboard: a world point through the frame's own refdef, a sprite into
    // the 2D stream the engine submits with it. False = behind the camera or off screen
    // (the sprite is then not issued at all - the honest meaning of "drawn").
    //
    bool ProjectSprite(const Game::refdef_t& refdef, const float* world, const float size,
                       float out[4])
    {
      const auto& view = refdef.view;
      if (!Finite3(world) || !Finite3(view.org))
      {
        return false; // see Finite3: a NaN through here is an infinity on the GPU
      }
      const float rel[3] = {world[0] - view.org[0], world[1] - view.org[1], world[2] - view.org[2]};
      // IW4x-32: the refdef camera is CoD's, not OpenGL's: axis[0] is forward, axis[1]
      // left, axis[2] up - read exactly as the game's own debug projection reads it
      // (R_ProjectDebugPoint, src/Game/Functions.cpp). Forward in axis[2] - what this had
      // - measures the body's HEIGHT over the eye, not its distance: near everything fell
      // under the 0.1 plane test and no sprite was ever issued (drawn=0 in every status
      // line of the 2026-12-24 live run, 18 wounds in the pool the whole time).
      //
      const float fwd = Dot(rel, view.axis[0]);
      if (fwd < 4.0f)
      {
        return false;
      }
      const float ndcX = Dot(rel, view.axis[1]) / (fwd * view.tanHalfFovX);
      const float ndcY = Dot(rel, view.axis[2]) / (fwd * view.tanHalfFovY);
      if (ndcX < -1.25f || ndcX > 1.25f || ndcY < -1.25f || ndcY > 1.25f)
      {
        return false;
      }
      // axis[1] is LEFT: the screen x runs against it, the way R_ProjectDebugPoint's
      // halfWidth * (1 - left/(forward*tan)) does.
      //
      const float px = static_cast<float>(refdef.x) + (0.5f - ndcX * 0.5f) * static_cast<float>(refdef.width);
      const float py = static_cast<float>(refdef.y) + (0.5f - ndcY * 0.5f) * static_cast<float>(refdef.height);
      const float halfPx = (size / (fwd * view.tanHalfFovY)) * static_cast<float>(refdef.height) * 0.5f;
      out[0] = px - halfPx;
      out[1] = py - halfPx;
      out[2] = halfPx * 2.0f;
      out[3] = halfPx * 2.0f;
      return true;
    }

    constexpr float WOUND_SIZE[Gore::WOUND_SIZE_COUNT] = {0.07f * INCHES, 0.11f * INCHES, 0.14f * INCHES};
    const char* const WOUND_NAME[Gore::WOUND_SIZE_COUNT] = {
        "iw4x32/gore/wound_small", "iw4x32/gore/wound_large", "iw4x32/gore/wound_head"};
  }

  void Gore::DrawFrame()
  {
    g_woundsDrawn = 0;
    g_woundsCut = 0;

    if (!Game::CL_IsCgameInitialized() || !WoundsActive())
    {
      return;
    }
    const auto* cg = Game::CL_GetLocalClientGlobals(0);
    if (cg == nullptr || cg->time <= 0)
    {
      return;
    }

    const int level = CgGoreLevel.get<int>();
    const auto now = cg->time;

    const auto& refdef = cg->refdef;
    float color[4] = {1.0f, 1.0f, 1.0f, 0.9f};

    // The wounds: each on its bone of the body it was made on - the player until the server puts
    // his corpse down, that corpse for as long as it lies there.
    //
    bool retired[Pool.size()]{};
    for (size_t w = 0; w < Pool.size(); ++w)
    {
      auto& wound = Pool[w];
      if (!wound.used || wound.clientNum < 0 || wound.clientNum >= Game::MAX_CLIENTS)
      {
        continue;
      }
      if (wound.entNum < 0)
      {
        if (const auto* corpse = FindCorpse(wound.clientNum, wound.died))
        {
          wound.entNum = corpse->nextState.number;
        }
        else if (now - wound.time > 1500 || now < wound.time)
        {
          retired[w] = true; // no corpse came: he left, or died where bodies vanish
          continue;
        }
      }
      else if (!IsCorpseOf(wound.entNum, wound.clientNum))
      {
        retired[w] = true; // the corpse is gone, its wounds go with it
        continue;
      }
      const auto& cent = Game::cg_entitiesArray[wound.entNum < 0 ? wound.clientNum : wound.entNum].entity;
      if (!cent.nextValid)
      {
        continue;
      }
      auto* material = ArtGet(wound.size, WOUND_NAME[wound.size]);
      if (material == nullptr)
      {
        continue;
      }
      float world[3];
      float quad[4];
      if (!BodyPoint(cent, wound.bone, world) ||
          !ProjectSprite(refdef, world, WOUND_SIZE[wound.size], quad) || !InSight(refdef.view.org, world))
      {
        continue;
      }
      color[3] = 0.9f;
      Game::R_AddCmdDrawStretchPic(quad[0], quad[1], quad[2], quad[3], 0.0f, 0.0f, 1.0f, 1.0f,
                                   color, material);
      ++g_woundsDrawn;
      ++g_woundsDrawnRun;
    }
    for (size_t w = 0; w < Pool.size(); ++w)
    {
      if (retired[w])
      {
        Pool[w].used = false;
      }
    }

    if (level < 2)
    {
      return; // dismemberment is the level-2 half
    }

    // The limbs: in flight or settled, the sprite is the limb. A flying one breathes (the
    // spin has no 2D rotation here, the wobble reads instead of a dead sticker); the last
    // second and a half of the bound fades it out, bounded-time settles with no pop.
    //
    for (const auto& gib : Gibs)
    {
      if (!gib.used)
      {
        continue;
      }
      auto* material = ArtGet(GibArt(gib.limb), "iw4x32/gore/gib");
      if (material == nullptr)
      {
        continue;
      }
      float quad[4];
      if (!ProjectSprite(refdef, gib.pos, gib.size, quad) || !InSight(refdef.view.org, gib.pos))
      {
        continue;
      }
      const auto age = static_cast<float>(now - gib.birthTime);
      const float fade = age > static_cast<float>(GIB_LIFE_MS) - 1500.0f
                             ? (static_cast<float>(GIB_LIFE_MS) - age) / 1500.0f
                             : 1.0f;
      color[3] = fade < 0.0f ? 0.0f : fade;
      const float wobble =
          gib.restTime < 0 ? 1.0f + 0.18f * sinf(static_cast<float>(now) * 0.001f * gib.spinRate)
                           : 1.0f;
      Game::R_AddCmdDrawStretchPic(quad[0], quad[1], quad[2] * wobble, quad[3] / wobble, 0.0f,
                                   0.0f, 1.0f, 1.0f, color, material);
      ++g_woundsCut;

      // the stump the limb left, on the corpse it came off
      const auto* corpse = gib.clientNum >= 0 ? FindCorpse(gib.clientNum, gib.from) : nullptr;
      auto* stump = corpse != nullptr ? ArtGet(6, "iw4x32/gore/stump") : nullptr;
      float at[3];
      float sq[4];
      if (stump != nullptr && BodyPoint(*corpse, gib.limb, at) &&
          ProjectSprite(refdef, at, LIMB_SIZE[gib.limb] * 0.5f, sq) && InSight(refdef.view.org, at))
      {
        color[3] = 0.95f;
        Game::R_AddCmdDrawStretchPic(sq[0], sq[1], sq[2], sq[3], 0.0f, 0.0f, 1.0f, 1.0f, color, stump);
      }
    }

    // The blood thrown with the cut.
    //
    for (const auto& fx : BloodFx)
    {
      if (!fx.used)
      {
        continue;
      }
      auto* material = ArtGet(fx.kind == 0 ? 7 : 8,
                              fx.kind == 0 ? "iw4x32/gore/blood_spray" : "iw4x32/gore/blood_mist");
      if (material == nullptr)
      {
        continue;
      }
      float quad[4];
      if (!ProjectSprite(refdef, fx.pos, fx.size, quad) || !InSight(refdef.view.org, fx.pos))
      {
        continue;
      }
      const float life = static_cast<float>(now - fx.birthTime) / static_cast<float>(fx.lifeMs);
      color[3] = (1.0f - life) * (fx.kind == 0 ? 0.85f : 0.35f);
      Game::R_AddCmdDrawStretchPic(quad[0], quad[1], quad[2], quad[3], 0.0f, 0.0f, 1.0f, 1.0f,
                                   color, material);
    }
  }

  // ---------------------------------------------------------------- dvars, command, component

  void Gore::RegisterDvars()
  {
    // Parse the DLL row back: the dvar the game gets must be the dvar the bytes promise.
    // The row is "<name> <min> <max> <default> archived"; anything else is a broken row,
    // and a broken row must not quietly become some other setting. (Plain std::string
    // splitting - sscanf is the deprecated kind MSVC's /we turns into an error here.)
    //
    std::istringstream line(GORE_SPECS[1]);
    std::string name, tail;
    int min = 0, max = 0, def = 0;
    line >> name >> min >> max >> def >> tail;
    const bool rowOk = name == "cg_goreLevel" && min == 0 && max == 2 && def == 2 && tail == "archived";
    if (!rowOk)
    {
      Logger::Print("gore: GORE_SPECS row 1 is malformed - wounds stay off this session\n");
      return;
    }

    CgGoreLevel = Dvar::Register<int>("cg_goreLevel", def, min, max, Game::DVAR_ARCHIVE,
        "Wounds on hit: 0 off, 1 wounds, 2 wounds + dismemberment");
  }

  void Gore::PrintStats()
  {
    int fx = 0;
    for (const auto& sprite : BloodFx)
    {
      fx += sprite.used ? 1 : 0;
    }
    Logger::Print("gore: level {} blood {} - wounds {}/{} (body cap {}) dropped {}, cuts {}, "
                  "limbs {}/{}, blood {}/{}\n",
                  CgGoreLevel.get<int>(),
                  (StockBlood() && StockBlood()->current.integer == 0) ? "off" : "on",
                  ActiveWounds(), WOUNDS_TOTAL, WOUNDS_PER_BODY, Dropped, g_limbsCut,
                  ActiveLimbs(), GIBS_TOTAL, fx, FX_TOTAL);
    Logger::Print("gore: drawn last frame {} ({} since the level load), limb sprites {}, art "
                  "ready {}/{}, frames {}, obituaries seen {}\n",
                  g_woundsDrawn, g_woundsDrawnRun, g_woundsCut, ArtReady(), ART_COUNT, Frames,
                  g_obituaries);
  }

  Gore::Gore()
  {
    // Dvar_RegisterNew copies its name with CopyString, whose allocator lock the engine has
    // not initialised yet at load time (same note as Upscale.cpp / NetStats.cpp).
    //
    Events::OnDvarInit(RegisterDvars);

    // Nothing survives a level: corpses, players, limbs and stamps all belong to the level
    // that ended.
    //
    Events::OnCGameInit(ClearWounds);
    Events::OnCLDisconnected([/*unused*/](bool) { ClearWounds(); });

    // The client frame of the existing client pipeline (same loop NetStats uses), so this
    // adds no patch site of its own: the stamp, the limb integration, the 30 s status line.
    //
    Scheduler::Loop(Frame, Scheduler::Pipeline::CLIENT);

    // The renderer seam the debug draws use (Renderer.cpp's ListSamplers is the precedent):
    // inside R_BeginFrame the frame's refdef is live and everything added here is submitted
    // with it.
    //
    Scheduler::Loop([]
    {
      DrawFrame();
    }, Scheduler::Pipeline::RENDERER);

    // The obituary door, the way Feed puts its door on: pinned bytes first, stock feed on
    // any mismatch, said out loud once so a run can tell "the player set nothing" from
    // "the door was never put on".
    //
    std::uint8_t site[sizeof(OBITUARY_STOCK)]{};
    std::memcpy(site, reinterpret_cast<const void*>(OBITUARY), sizeof(site));
    if (std::memcmp(site, OBITUARY_STOCK, sizeof(site)) == 0)
    {
      g_obituary = Utils::Hook::Detour(OBITUARY, sizeof(site), &GoreObituary_Hk);
    }
    else
    {
      Logger::Print("gore: the obituary handler at {:#x} holds other bytes - wounds and "
                    "limbs stay off this session\n",
                    OBITUARY);
    }

    Command::Add("goreStats", PrintStats);
  }
}
