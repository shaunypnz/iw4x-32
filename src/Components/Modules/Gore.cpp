#include "Gore.hpp"
#include "Command.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"
#include "Scheduler.hpp"
#include "Weapon.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

extern "C"
{
#include "../../../iw4x32/vkrender/src/post/wound.h"
int vkrender_answered(void); // 1: our Vulkan renderer draws the game
void vk_target_set_wounds(const struct iw4x32_wound* list, unsigned int count, const float* eye); // backend/vk_target.h
int vk_target_wounds(unsigned int* drawn, unsigned int* frames);
void vk_target_wounds_why(unsigned int* asked, unsigned int* unseen, unsigned int* looked, float* nearest);
}

namespace Components
{
  // IW4x-32: the rows check_gore.py reads out of the built DLL. One string per row, one
  // contiguous run of bytes each - the SceneUpscale::CVAR_SPECS route. A change here is seen by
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
      static const Game::dvar_t* cached = nullptr;
      if (cached == nullptr) cached = Game::Dvar_FindVar("cg_blood"); // asked before the game made it: ask again
      return cached;
    }

    // ---------------------------------------------------------------- the little maths

    // the server's body queue sits right behind the players and their spare slots
    //
    constexpr int CORPSES_END = static_cast<int>(Game::MAX_CLIENTS) + 32;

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
      for (int e = Game::STOCK_CLIENTS; e < CORPSES_END; ++e) // IW4x-32: where they start depends on the slots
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

    // Where a bullet can have gone in: the bones a hit is hung on, and how thick the body is around each, in the
    // game's inches.
    //
    struct BodyPart
    {
      const char* bone;
      float thick;
    };
    constexpr BodyPart PARTS[] = {
        {"j_head", 4.0f},        {"j_neck", 3.0f},        {"j_spineupper", 6.5f}, {"j_spinelower", 6.0f},
        {"j_mainroot", 6.0f},    {"j_shoulder_le", 3.0f}, {"j_shoulder_ri", 3.0f}, {"j_elbow_le", 2.2f},
        {"j_elbow_ri", 2.2f},    {"j_wrist_le", 1.8f},    {"j_wrist_ri", 1.8f},    {"j_hip_le", 4.0f},
        {"j_hip_ri", 4.0f},      {"j_knee_le", 3.0f},     {"j_knee_ri", 3.0f},     {"j_ankle_le", 2.2f},
        {"j_ankle_ri", 2.2f},    {"j_spine4", 6.5f},
    };
    constexpr int PARTS_COUNT = static_cast<int>(sizeof(PARTS) / sizeof(PARTS[0]));
    constexpr int PART_HEAD = 0;
    constexpr int PART_CHEST = 2;

    // A bone's place and its three directions in the map. CG_DObjGetWorldTagPos (0x1400D4090) does this and hands
    // out the place alone; these are the two calls it makes.
    //
    bool BoneFrame(const Game::centity_s& cent, const int part, float org[3], float axis[3][3])
    {
      using BoneIndex_t = int (*)(const Game::DObj* obj, unsigned int name, std::uint8_t* index);
      using BoneMat_t = const Game::DObjAnimMat* (*)(const Game::centity_s* cent, const Game::DObj* obj, int index);
      constexpr std::uintptr_t BONE_INDEX = 0x1402AA690, BONE_MAT = 0x1400D3C60;

      const auto name = Game::SL_FindString(PARTS[part].bone);
      const auto* obj = Game::Com_GetClientDObj(cent.nextState.number, 0);
      std::uint8_t index = 0xFE;
      if (name == 0 || obj == nullptr || reinterpret_cast<BoneIndex_t>(BONE_INDEX)(obj, name, &index) == 0)
      {
        return false;
      }
      const auto* mat = reinterpret_cast<BoneMat_t>(BONE_MAT)(&cent, obj, index);
      if (mat == nullptr)
      {
        return false;
      }
      // The bones are kept less the eye's place. Read through the client's own cg: IW4x32X64 moves the stock one, whose
      // address reads 0 then - every wound was as far from its body as the eye is from the map's middle.
      const auto* offset = Game::CL_GetLocalClientGlobals(0)->refdef.viewOffset;
      for (int i = 0; i < 3; ++i)
      {
        org[i] = mat->trans[i] + offset[i];
      }
      const float x = mat->quat[0], y = mat->quat[1], z = mat->quat[2], w = mat->quat[3];
      const float len = x * x + y * y + z * z + w * w;
      if (!Finite3(org) || !(len > 1e-6f) || !isfinite(len))
      {
        return false;
      }
      const float s = 2.0f / len;
      axis[0][0] = 1.0f - s * (y * y + z * z);
      axis[0][1] = s * (x * y + z * w);
      axis[0][2] = s * (x * z - y * w);
      axis[1][0] = s * (x * y - z * w);
      axis[1][1] = 1.0f - s * (x * x + z * z);
      axis[1][2] = s * (y * z + x * w);
      axis[2][0] = s * (x * z + y * w);
      axis[2][1] = s * (y * z - x * w);
      axis[2][2] = 1.0f - s * (x * x + y * y);
      return true;
    }

    bool OnVulkan()
    {
      return vkrender_answered() == 1;
    }

    // ---------------------------------------------------------------- the level's counters

    int g_limbsCut;   // dismemberments this level, for goreStats
    int g_obituaries; // obituaries through the door this level
    int g_deaths;     // evidence lines printed this level (DEATH_LOG, below)
    unsigned int g_drawnBefore; // the renderer's own count when the level began
    int g_woundsDrawn; // wounds the last frame handed to the renderer
    // IW4x-32: wounds the renderer put into a picture since the level loaded. The status line's drawn= is
    // this, not the last frame's: a snapshot answers "is a corpse in view at the very
    // moment of the line" - a 5-min run with 18 wounds printed drawn=0 eleven times
    // because each 30 s line landed while the spectator looked away. The cumulative
    // answers what the line is asked: has the draw path ever actually handed one over.
    //
    int g_woundsDrawnRun;
    unsigned int g_woundsHanded = 0, g_woundsAway = 0, g_woundsNoBone = 0, g_woundsBehind = 0;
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

  // The game's own blood: lit, soft, behind the smoke it is behind. The sprites this drew instead were red
  // cut-outs over the whole picture, smoke included (owner, 2026-12-25: "the blood animations look goofy").
  // The level's impact table names the effects: flesh columns 0/1 are the body's non-fatal and fatal hit, 2/3
  // the head's.
  //
  namespace
  {
    bool ReadablePtr(const void* p)
    {
      const auto at = reinterpret_cast<std::uintptr_t>(p);
      return at >= 0x10000 && at < 0x7FFFFFFFFFFF;
    }

    const Game::FxEffectDef* BloodEffect(const bool big)
    {
      static const void* cachedTable = nullptr;
      static const Game::FxEffectDef* cached[2]{};
      const auto* table = *reinterpret_cast<Game::FxImpactTable* const*>(0x140473F30); // IW4x32BloodProbe.cpp
      if (table != cachedTable)
      {
        cachedTable = table;
        cached[0] = cached[1] = nullptr;
        if (ReadablePtr(table) && ReadablePtr(table->table))
        {
          constexpr int ORDER[2][4] = {{0, 2, 1, 3}, {1, 3, 0, 2}};
          for (int want = 0; want < 2; ++want)
          {
            for (int i = 0; i < 4 * 15 && cached[want] == nullptr; ++i)
            {
              const auto* def = table->table[i % 15].flesh[ORDER[want][i / 15]];
              if (ReadablePtr(def) && ReadablePtr(def->name) && std::strstr(def->name, "noblood") == nullptr)
              {
                cached[want] = def;
              }
            }
          }
          Logger::Print("gore: blood effects {} / {}\n", cached[0] != nullptr ? cached[0]->name : "none",
                        cached[1] != nullptr ? cached[1]->name : "none");
        }
      }
      return cached[big ? 1 : 0];
    }

    // One of them at a point, blowing along dir.
    //
    void PlayBlood(const float* pos, const float* dir, const bool big, const int time)
    {
      const auto* def = BloodEffect(big);
      const float len = sqrtf(Dot(dir, dir));
      if (def == nullptr || !Finite3(pos) || !Finite3(dir) || len < 0.001f)
      {
        return;
      }
      float axis[3][3];
      for (int i = 0; i < 3; ++i)
      {
        axis[0][i] = dir[i] / len;
      }
      const float up[3] = {fabsf(axis[0][2]) > 0.9f ? 1.0f : 0.0f, 0.0f, fabsf(axis[0][2]) > 0.9f ? 0.0f : 1.0f};
      const auto cross = [](const float* a, const float* b, float* out)
      {
        out[0] = a[1] * b[2] - a[2] * b[1];
        out[1] = a[2] * b[0] - a[0] * b[2];
        out[2] = a[0] * b[1] - a[1] * b[0];
      };
      cross(up, axis[0], axis[1]);
      const float side = sqrtf(Dot(axis[1], axis[1]));
      for (float& v : axis[1])
      {
        v /= side;
      }
      cross(axis[0], axis[1], axis[2]);
      Game::FX_PlayOrientedEffect(0, def, time, pos, axis);
    }

    // A wound that goes on bleeding: a torn limb's stump, or a head that was hit. It pumps with a heart that is
    // giving out - quick, heavy beats first, then slower and thinner ones - out of the bone, wherever the falling
    // body has it by then.
    //
    struct Bleed
    {
      bool used;
      int clientNum;
      int bone;
      int start;
      int next;      // cg time of the next beat
      int lasts;     // ms
      float died[3]; // tells his corpses apart
      unsigned seed;
    };

    constexpr int BLEEDS_TOTAL = 32;
    constexpr int BEATS_PER_FRAME = 4; // an airstrike's worth of stumps is spread over a few frames
    Bleed g_bleeds[BLEEDS_TOTAL]{};
    int g_beats; // since the level loaded, for goreStats

    void StartBleed(const int clientNum, const int bone, const float* died, const int time, const int lasts)
    {
      Bleed* slot = &g_bleeds[0];
      for (auto& b : g_bleeds)
      {
        if (!b.used)
        {
          slot = &b;
          break;
        }
        if (b.start < slot->start)
        {
          slot = &b; // full: the oldest has bled longest
        }
      }
      *slot = {true, clientNum, bone, time, time + 120, lasts, {died[0], died[1], died[2]},
               static_cast<unsigned>(time) * 2654435761u + static_cast<unsigned>(clientNum * 8 + bone)};
    }

    void PumpBleeds(const int now)
    {
      int beats = 0;
      for (auto& b : g_bleeds)
      {
        if (!b.used || now < b.next)
        {
          continue;
        }
        const int age = now - b.start;
        if (age < 0 || age >= b.lasts)
        {
          b.used = false;
          continue;
        }
        if (++beats > BEATS_PER_FRAME)
        {
          break;
        }
        const float t = static_cast<float>(age) / static_cast<float>(b.lasts);
        b.next = now + 260 + static_cast<int>(700.0f * t + 90.0f * Seed01(b.seed));

        const auto* corpse = FindCorpse(b.clientNum, b.died);
        const auto& cent = corpse != nullptr ? *corpse : Game::cg_entitiesArray[b.clientNum].entity;
        float at[3];
        float chest[3];
        if ((corpse == nullptr && age > 1500) || !cent.nextValid || !BodyPoint(cent, b.bone, at) ||
            !BodyPoint(cent, 5, chest))
        {
          b.used = corpse == nullptr && age <= 1500; // he is back on his feet, or his body is gone
          continue;
        }
        // away from the chest, a little up while there is pressure behind it, never twice the same way
        float dir[3] = {at[0] - chest[0], at[1] - chest[1], at[2] - chest[2]};
        const float len = sqrtf(Dot(dir, dir));
        for (float& v : dir)
        {
          v = v / (len > 1.0f ? len : 1.0f) + (Seed01(b.seed) - 0.5f) * 0.5f;
        }
        dir[2] += 0.7f * (1.0f - t);
        PlayBlood(at, dir, t < 0.35f, now);
        ++g_beats;
      }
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

        // What hit him shows: a head goes on bleeding, a sniper rifle or a shotgun drives a second, heavier
        // burst out of his far side.
        //
        const auto& body = Game::cg_entitiesArray[victim].entity;
        if (head)
        {
          StartBleed(victim, Gore::LIMB_HEAD, body.pose.origin, cg->time, 2200);
        }
        const auto* const hitter = weaponKey < DEATH_MOD_BASE ? Game::BG_GetWeaponDef(weaponKey) : nullptr;
        const int killer = death[OBIT_KILLER];
        Components::Gore::RecordDeath(victim, killer, head, blast);
        if (!blast && hitter != nullptr && killer >= 0 && killer < Game::MAX_CLIENTS && killer != victim &&
            (hitter->weapClass == Game::WEAPCLASS_SNIPER || hitter->weapClass == Game::WEAPCLASS_SPREAD))
        {
          const auto& from = Game::cg_entitiesArray[killer].entity;
          float at[3];
          if (from.nextValid && body.nextValid && BodyPoint(body, Gore::BONE_CHEST, at))
          {
            const float through[3] = {at[0] - from.pose.origin[0], at[1] - from.pose.origin[1],
                                      (at[2] - from.pose.origin[2]) * 0.5f};
            PlayBlood(at, through, true, cg->time);
          }
        }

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

  // A free slot, the oldest wound of this body making room when the body is full, the oldest anywhere when the scene
  // is (owner: oldest dropped first). Bounded means bounded: nullptr when even that makes no room.
  //
  Gore::Wound* Gore::NewWound(const int clientNum)
  {
    while (BodyCount(clientNum) >= WOUNDS_PER_BODY)
    {
      if (!EvictOldest([clientNum](const Wound& wound) { return wound.clientNum == clientNum; }))
      {
        return nullptr;
      }
    }
    while (TotalUsed() >= WOUNDS_TOTAL)
    {
      if (!EvictOldest([](const Wound&) { return true; }))
      {
        return nullptr;
      }
    }
    for (auto& wound : Pool)
    {
      if (!wound.used)
      {
        wound = Wound{};
        wound.used = true;
        wound.clientNum = clientNum;
        wound.entNum = -1;
        wound.diedAt = -1;
        wound.stamp = ++Stamp;
        unsigned seed = Stamp * 7919u + static_cast<unsigned>(clientNum);
        wound.seed = Seed01(seed) * 1000.0f;
        return &wound;
      }
    }
    return nullptr;
  }

  // Hangs a wound on a bone: from here on it goes where the bone goes.
  //
  void Gore::RecordHit(const Game::centity_s& cent, const int part, const float* pos, const float* out, const int size,
                       const int time)
  {
    float org[3], axis[3][3];
    if (!Finite3(pos) || !Finite3(out) || !BoneFrame(cent, part, org, axis))
    {
      return;
    }
    const float rel[3] = {pos[0] - org[0], pos[1] - org[1], pos[2] - org[2]};
    const float at[3] = {Dot(rel, axis[0]), Dot(rel, axis[1]), Dot(rel, axis[2])};
    const bool corpse = cent.nextState.eType == Game::ET_PLAYER_CORPSE;
    const int clientNum = corpse ? cent.nextState.clientNum : cent.nextState.number;
    if (clientNum < 0 || clientNum >= Game::MAX_CLIENTS)
    {
      return;
    }

    // The same hole twice - one shot seen by the shooter's own game and then told by the server, or two bullets side
    // by side - is one wound, the larger of the two.
    //
    for (auto& wound : Pool)
    {
      if (wound.used && wound.clientNum == clientNum && wound.part == part &&
          wound.entNum == (corpse ? cent.nextState.number : -1))
      {
        const float d[3] = {wound.at[0] - at[0], wound.at[1] - at[1], wound.at[2] - at[2]};
        if (Dot(d, d) < 2.0f * 2.0f)
        {
          wound.size = std::max(wound.size, size);
          wound.stamp = ++Stamp;
          return;
        }
      }
    }

    auto* wound = NewWound(clientNum);
    if (wound == nullptr)
    {
      return;
    }
    wound->part = part;
    wound->size = size;
    wound->time = time;
    for (int i = 0; i < 3; ++i)
    {
      wound->at[i] = at[i];
      wound->out[i] = Dot(out, axis[i]);
      wound->died[i] = cent.pose.origin[i];
    }
    if (corpse)
    {
      wound->entNum = cent.nextState.number;
      wound->diedAt = time;
    }
  }

  // The obituary: every wound he has goes with his body, and the shot that killed him is the big one. The hits
  // themselves were already seen (HitBlood); a death without one - a blast, a hit nobody's effect showed - gets
  // wounds on the side the killer stands on.
  //
  void Gore::RecordDeath(const int clientNum, const int killer, const bool head, const bool blast)
  {
    const auto* cg = Game::CL_GetLocalClientGlobals(0);
    if (cg == nullptr || !WoundsActive() || clientNum < 0 || clientNum >= Game::MAX_CLIENTS)
    {
      return;
    }
    const auto& cent = Game::cg_entitiesArray[clientNum].entity;
    Wound* last = nullptr;
    for (auto& wound : Pool)
    {
      if (!wound.used || wound.clientNum != clientNum || wound.diedAt >= 0)
      {
        continue;
      }
      wound.diedAt = cg->time;
      for (int i = 0; i < 3; ++i)
      {
        wound.died[i] = cent.pose.origin[i];
      }
      if (cg->time - wound.time < 700 && (last == nullptr || wound.stamp > last->stamp))
      {
        last = &wound;
      }
    }
    if (last != nullptr && last->size == WOUND_SIZE_SMALL)
    {
      last->size = WOUND_SIZE_LARGE;
    }
    if (!cent.nextValid || (last != nullptr && !blast))
    {
      return;
    }

    unsigned seed = Stamp * 40503u + static_cast<unsigned>(cg->time);
    float toward[3] = {Seed01(seed) - 0.5f, Seed01(seed) - 0.5f, 0.1f};
    if (killer >= 0 && killer < Game::MAX_CLIENTS && killer != clientNum &&
        Game::cg_entitiesArray[killer].entity.nextValid)
    {
      const auto* from = Game::cg_entitiesArray[killer].entity.pose.origin;
      toward[0] = from[0] - cent.pose.origin[0];
      toward[1] = from[1] - cent.pose.origin[1];
    }
    const float len = sqrtf(toward[0] * toward[0] + toward[1] * toward[1]);
    if (!(len > 0.01f))
    {
      return;
    }
    toward[0] /= len;
    toward[1] /= len;
    for (int n = 0; n < (blast ? 4 : 1); ++n)
    {
      const int part = head ? PART_HEAD
                            : blast ? static_cast<int>(Seed01(seed) * static_cast<float>(PARTS_COUNT)) % PARTS_COUNT
                                    : PART_CHEST;
      float org[3], axis[3][3];
      if (!BoneFrame(cent, part, org, axis))
      {
        continue;
      }
      const float out[3] = {toward[0] + (Seed01(seed) - 0.5f) * 0.8f, toward[1] + (Seed01(seed) - 0.5f) * 0.8f, 0.1f};
      const float k = PARTS[part].thick / sqrtf(Dot(out, out));
      const float pos[3] = {org[0] + out[0] * k, org[1] + out[1] * k, org[2] + out[2] * k + Seed01(seed) * 3.0f};
      RecordHit(cent, part, pos, out, head ? WOUND_SIZE_HEAD : WOUND_SIZE_LARGE, cg->time);
    }
    for (auto& wound : Pool)
    {
      if (wound.used && wound.clientNum == clientNum && wound.diedAt < 0)
      {
        wound.diedAt = cg->time;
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
    PlayBlood(pos, dir, true, cg->time); // the entry's own puff is the engine's; this is the heavier one behind it
    if (!OnVulkan())
    {
      return;
    }

    // Whose body, and where on it: the bone nearest to the hit, of everybody close enough to have been hit.
    //
    const Game::centity_s* hit = nullptr;
    int hitPart = 0;
    float hitAway = 18.0f, hitOrg[3]{};
    for (int e = 0; e < CORPSES_END; ++e)
    {
      const auto& cent = Game::cg_entitiesArray[e].entity;
      if (!cent.nextValid || (cent.nextState.eType != Game::ET_PLAYER && cent.nextState.eType != Game::ET_PLAYER_CORPSE))
      {
        continue;
      }
      const float d[3] = {cent.pose.origin[0] - pos[0], cent.pose.origin[1] - pos[1], cent.pose.origin[2] - pos[2]};
      if (!(Dot(d, d) < 110.0f * 110.0f))
      {
        continue;
      }
      for (int part = 0; part < PARTS_COUNT; ++part)
      {
        float org[3], axis[3][3];
        if (!BoneFrame(cent, part, org, axis))
        {
          continue;
        }
        const float b[3] = {pos[0] - org[0], pos[1] - org[1], pos[2] - org[2]};
        const float away = sqrtf(Dot(b, b)) - PARTS[part].thick * 0.5f;
        if (away < hitAway)
        {
          hit = &cent;
          hitPart = part;
          hitAway = away;
          std::memcpy(hitOrg, org, sizeof(hitOrg));
        }
      }
    }
    if (hit == nullptr)
    {
      return;
    }

    // The way out of the body there: between where the blood flies and straight away from the bone.
    //
    float away[3] = {pos[0] - hitOrg[0], pos[1] - hitOrg[1], pos[2] - hitOrg[2]};
    const float awayLen = std::max(sqrtf(Dot(away, away)), 0.01f);
    const float dirLen = std::max(sqrtf(Dot(dir, dir)), 0.01f);
    const float side = Dot(away, dir) < 0.0f ? -1.0f : 1.0f;
    float out[3];
    for (int i = 0; i < 3; ++i)
    {
      out[i] = side * dir[i] / dirLen + 0.8f * away[i] / awayLen;
    }
    RecordHit(*hit, hitPart, pos, out, hitPart == PART_HEAD ? WOUND_SIZE_HEAD : WOUND_SIZE_SMALL, cg->time);
  }

  void Gore::TearLimbs(const int clientNum, float* origin, const float* facing,
                       const char* const weapon, const int mod, const int time)
  {
    if (CgGoreLevel.get<int>() < 2 || !WoundsActive())
    {
      return; // dismemberment is the level-2 half
    }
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

      // the cut's blood: one burst out of the body, one upward
      const float dir[3] = {fwd[0] * away, fwd[1] * away, 0.35f};
      const float rise[3] = {(Seed01(seed) - 0.5f) * 0.8f, (Seed01(seed) - 0.5f) * 0.8f, 1.0f};
      PlayBlood(at, dir, true, time);
      PlayBlood(at, rise, true, time);
      StartBleed(clientNum, limb, origin, time, 5000);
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
        if (into < -1.6f * INCHES)
        {
          PlayBlood(gib.pos, trace.normal, into < -4.0f * INCHES, now); // it lands wet
        }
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

      // what flies off is seen by the blood it trails: a puff every 90 ms of its first second
      const int age = now - gib.birthTime;
      if (gib.restTime < 0 && age < 1000 && age / 90 != (last - gib.birthTime) / 90)
      {
        PlayBlood(gib.pos, gib.vel, false, now);
      }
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
    for (auto& bleed : g_bleeds)
    {
      bleed.used = false;
    }
    g_beats = 0;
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
    g_woundsDrawnRun = 0;
    unsigned int frames;
    (void)vk_target_wounds(&g_drawnBefore, &frames);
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
    if (WoundsActive())
    {
      PumpBleeds(cg->time);
    }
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
    Logger::Print("IW4X32_GORE;level={};wounds={};drawn={};limbs={};beats={}\n", CgGoreLevel.get<int>(),
                  ActiveWounds(), g_woundsDrawnRun, ActiveLimbs(), g_beats);
    unsigned int asked, unseen, looked;
    float nearest;
    vk_target_wounds_why(&asked, &unseen, &looked, &nearest);
    Logger::Print("IW4X32_WOUNDS;handed={};away={};nobone={};behind={};asked={};unseen={};looked={};nearest={}\n",
                  g_woundsHanded, g_woundsAway, g_woundsNoBone, g_woundsBehind, asked, unseen, looked, nearest);
  }

  // The wounds of this frame go to our Vulkan renderer, which paints them onto the bodies in the finished 3D picture
  // (iw4x32/vkrender/src/post/wounds_vk.h). Direct3D 9 keeps the original game's look: no wounds on the bodies there.
  //
  void Gore::DrawFrame()
  {
    constexpr int LIVE_MS = 14000; // a man who lives is patched up after this long, as his health is
    constexpr float RADIUS[WOUND_SIZE_COUNT] = {4.4f, 6.4f, 3.8f};
    static iw4x32_wound list[WOUNDS_TOTAL];
    static float eye[3];

    if (!OnVulkan())
    {
      return;
    }
    const auto* cg = Game::CL_IsCgameInitialized() && WoundsActive() ? Game::CL_GetLocalClientGlobals(0) : nullptr;
    if (cg == nullptr || cg->time <= 0)
    {
      if (g_woundsDrawn != 0)
      {
        vk_target_set_wounds(list, 0, eye);
        g_woundsDrawn = 0;
      }
      return;
    }

    const auto now = cg->time;
    const auto& view = cg->refdef.view;
    unsigned int count = 0;
    for (auto& wound : Pool)
    {
      if (!wound.used)
      {
        continue;
      }
      float strength = 1.0f;
      if (wound.entNum >= 0)
      {
        if (!IsCorpseOf(wound.entNum, wound.clientNum))
        {
          wound.used = false; // the corpse is gone, its wounds go with it
          continue;
        }
      }
      else if (wound.diedAt >= 0)
      {
        if (const auto* corpse = FindCorpse(wound.clientNum, wound.died))
        {
          wound.entNum = corpse->nextState.number;
        }
        else if (now - wound.diedAt > 1500 || now < wound.diedAt)
        {
          wound.used = false; // no corpse came: he left, or died where bodies vanish
          continue;
        }
      }
      else
      {
        const int age = now - wound.time;
        if (age < 0 || age >= LIVE_MS)
        {
          wound.used = false;
          continue;
        }
        strength = std::min(1.0f, static_cast<float>(LIVE_MS - age) / 3000.0f);
      }
      const auto& cent = Game::cg_entitiesArray[wound.entNum < 0 ? wound.clientNum : wound.entNum].entity;
      float org[3], axis[3][3];
      if (!cent.nextValid || (wound.entNum < 0 && wound.clientNum == cg->predictedPlayerState.clientNum) ||
          !BoneFrame(cent, wound.part, org, axis))
      {
        ++(cent.nextValid ? g_woundsNoBone : g_woundsAway);
        continue; // out of what the server tells us, or the viewer's own eyes
      }
      auto& to = list[count];
      for (int i = 0; i < 3; ++i)
      {
        to.pos[i] = org[i] + wound.at[0] * axis[0][i] + wound.at[1] * axis[1][i] + wound.at[2] * axis[2][i];
        to.out[i] = wound.out[0] * axis[0][i] + wound.out[1] * axis[1][i] + wound.out[2] * axis[2][i];
      }
      const float rel[3] = {to.pos[0] - view.org[0], to.pos[1] - view.org[1], to.pos[2] - view.org[2]};
      if (!Finite3(rel) || Dot(rel, view.axis[0]) < -8.0f)
      {
        ++g_woundsBehind;
        continue;
      }
      to.radius = RADIUS[wound.size];
      to.age = static_cast<float>(std::max(now - wound.time, 0)) * 0.001f;
      to.seed = wound.seed;
      to.strength = strength;
      to.kind = wound.size;
      ++count;
    }

    std::memcpy(eye, view.org, sizeof(eye));
    constexpr unsigned int NEAREST = 64; // VK_TARGET_WOUNDS
    if (count > NEAREST)
    {
      const auto away = [](const iw4x32_wound& w)
      {
        const float d[3] = {w.pos[0] - eye[0], w.pos[1] - eye[1], w.pos[2] - eye[2]};
        return Dot(d, d);
      };
      std::nth_element(list, list + NEAREST, list + count,
                       [&](const iw4x32_wound& a, const iw4x32_wound& b) { return away(a) < away(b); });
      count = NEAREST;
    }
    g_woundsHanded += count;
    if (count != 0 || g_woundsDrawn != 0)
    {
      vk_target_set_wounds(list, count, eye);
    }
    g_woundsDrawn = static_cast<int>(count);
    unsigned int drawn, frames;
    if (vk_target_wounds(&drawn, &frames) == 0)
    {
      static bool said = false;
      if (!said)
      {
        said = true;
        Logger::Print("gore: this device cannot draw the wounds - bodies stay clean\n");
      }
    }
    g_woundsDrawnRun = static_cast<int>(drawn - g_drawnBefore);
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
    Logger::Print("gore: level {} blood {} - wounds {}/{} (body cap {}) dropped {}, cuts {}, "
                  "limbs {}/{}\n",
                  CgGoreLevel.get<int>(),
                  (StockBlood() && StockBlood()->current.integer == 0) ? "off" : "on",
                  ActiveWounds(), WOUNDS_TOTAL, WOUNDS_PER_BODY, Dropped, g_limbsCut,
                  ActiveLimbs(), GIBS_TOTAL);
    Logger::Print("gore: drawn last frame {} ({} since the level load), frames {}, "
                  "obituaries seen {}, beats {}\n",
                  g_woundsDrawn, g_woundsDrawnRun, Frames,
                  g_obituaries, g_beats);
  }

  Gore::Gore()
  {
    // Dvar_RegisterNew copies its name with CopyString, whose allocator lock the engine has
    // not initialised yet at load time (same note as SceneUpscale.cpp / NetStats.cpp).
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
