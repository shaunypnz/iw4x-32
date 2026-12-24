#pragma once

#include <array>

namespace Components
{
  // IW4x-32: wounds that stay on a body (x64 client, client-only, part 1 of 3) and the
  // limbs an explosion tears off (part 2).
  //
  // A death leaves a wound on the body it killed, and that body keeps it: the round holds
  // him, the store holds his wounds - eight to a body, 256 in all, the oldest giving its
  // slot to the newest, and every one of them gone when the client leaves the round or the
  // level changes. A death by blast at cg_goreLevel 2 also takes limbs off: the stump shows
  // where the limb was, and the limb itself flies, bounces, settles and fades. Everything
  // the module knows comes from events the client already receives - the obituary with its
  // victim, its killer and what killed him - it sends nothing, changes nothing a server, the
  // master or another player can see, and a stock client joining ours sees exactly what it
  // always saw.
  //
  // What the client is NOT told, and so what this module does not do: which bone a hit took
  // (an obituary names none), where a hit landed, and whether a man is back from the death
  // that made a wound. A wound therefore sits on the torso, or on the head where the client
  // is told it was a headshot, and it stays on the man it marked.
  //
  // Settings: cg_goreLevel 0 off / 1 wounds / 2 wounds + dismemberment. The stock
  // cg_blood 0 wins over all of it.
  //
  // Bounded by construction: fixed pools for wounds, limbs and spray, oldest dropped first,
  // the whole store cleared when the client leaves a level. The limits live in this header;
  // check_gore.py reads them back out of the built DLL through GORE_SPECS.
  //
  class Gore : public Component
  {
  public:
    // The pool bounds, compiled in. WOUNDS_PER_BODY caps one body (a player who eats a
    // whole mag still looks hit, not tiled); WOUNDS_TOTAL caps the scene, oldest first.
    //
    static constexpr int WOUNDS_PER_BODY = 8;
    static constexpr int WOUNDS_TOTAL = 256;

    // p2: the limbs in flight and the blood thrown with them. A blast takes one to three
    // limbs (GIBS_PER_CUT); GIBS_TOTAL caps how many may exist at once, GIB_LIFE_MS is the
    // hard bound on a limb's life (settle, fade, gone), FX_TOTAL the spray/mist sprites.
    //
    static constexpr int GIBS_PER_CUT_MAX = 3;
    static constexpr int GIBS_TOTAL = 48;
    static constexpr int GIB_LIFE_MS = 20000;
    static constexpr int FX_TOTAL = 96;

    // The three kinds a hit is classed into by weapon class and bone; the checker's asset
    // manifest names the same strings.
    //
    static constexpr int WOUND_SIZE_SMALL = 0;  // rifle/pistol on the trunk
    static constexpr int WOUND_SIZE_LARGE = 1;  // sniper, shotgun, or any hit off the torso
    static constexpr int WOUND_SIZE_HEAD = 2;   // headshot
    static constexpr int WOUND_SIZE_COUNT = 3;

    // The limbs a blast can take (the obit's means of death picks them; the bone name is
    // what the stump sits at and what the hidden part would be called).
    //
    static constexpr int LIMB_ARM_LEFT = 0;
    static constexpr int LIMB_ARM_RIGHT = 1;
    static constexpr int LIMB_LEG_LEFT = 2;
    static constexpr int LIMB_LEG_RIGHT = 3;
    static constexpr int LIMB_HEAD = 4;
    static constexpr int LIMB_COUNT = 5;
    static constexpr int BONE_CHEST = 5; // the wound store's sixth row: the torso, no limb

    // One row per fact the checker must read off the binary. Each row is a single string
    // literal, so it is one contiguous run of bytes in the DLL (the Upscale::CVAR_SPECS
    // route - a table of mixed numbers is padded apart and cannot be matched).
    //
    static const char* const GORE_SPECS[5];

    Gore();

    // The one entry point of the wound store: a hit landed on clientNum's bone. magnitude
    // is 0..2 (WOUND_SIZE_*). The oldest wound of that body is evicted when its cap is
    // full, and the oldest wound anywhere when the total cap is full. No-op while gore is
    // off.
    //
    static void RecordHit(int clientNum, int bone, int magnitude);

    // True when wounds should exist at all right now: cg_goreLevel >= 1 and the stock
    // cg_blood is not 0. Read fresh each call so a mid-match cg_blood 0 takes effect.
    //
    static bool WoundsActive();

    // The blood a bullet throws out of a body: pos is where it struck, dir where it flies.
    //
    static void HitBlood(const float* pos, const float* dir);

    // What the store holds, for the goreStats command, the IW4X32_GORE status line and the
    // frame-time before/after evidence: active wounds, the limbs still bound for the pool,
    // the wound sprites the last frame handed to the renderer, and the total evicted by the
    // caps since the level loaded. (The status line's drawn= is the run-total instead - a
    // per-frame snapshot answers only "is a corpse in view at the moment of the line"; see
    // g_woundsDrawnRun in Gore.cpp.)
    //
    static int ActiveWounds();
    static int ActiveLimbs();
    static int DrawnWounds();
    static int DroppedWounds();

  private:
    struct Wound
    {
      bool used;
      int clientNum;
      int bone;
      int size;    // WOUND_SIZE_*
      unsigned stamp; // client frames, for oldest-first eviction
      int entNum;     // the corpse it sits on, -1 until the server has put one down
      int time;       // cg time ms of the hit
      float died[3];  // where he stood then: tells his corpses apart
    };

    // One limb in flight. Its own gravity and bounce stand in for the engine's phys system
    // (see the note in Gore.cpp about CG_CreateFleshBSP); dt comes from the client clock.
    //
    struct Gib
    {
      bool used;
      int clientNum;   // whose limb, -1 once the body it came from is gone
      int limb;        // LIMB_*
      float pos[3];
      float from[3];   // where the body stood: which corpse carries the stump
      float vel[3];
      float spinAxis[3];
      float spinRate;  // rad/s
      float size;      // world radius of the sprite
      int birthTime;   // cg time ms
      int restTime;    // ms it last touched the ground, -1 while flying
      unsigned seed;
    };

    // A blood spray / mist sprite: same ballistic shape, shorter life, drawn additively
    // through its own material.
    //
    struct BloodSprite
    {
      bool used;
      float pos[3];
      float vel[3];
      float size;
      int birthTime;
      int lifeMs;      // sprite life, not the gib bound
      int kind;        // 0 = spray, 1 = mist
    };

    static void RegisterDvars();
    static void ClearWounds();          // level change / disconnect: nothing survives it
    static void Frame();                // client frame tick: the stamp + status line
    static void DrawFrame();            // renderer frame: wounds, stumps, gibs, blood
    static void PrintStats();           // the goreStats console command

  public:
    // p2's entry point. Public, and still this class's own business: the obituary door is a
    // free function whose signature must match the stock handler by spelling, and a free
    // function is not a friend. Everything else about a limb - the pool, the integration,
    // the blood - stays below, in here.
    //
    static void TearLimbs(int clientNum, float* origin, const float* facing, const char* weapon,
                          int mod, int time);

  private:
    // The limb and blood integration for one client frame, and the pool's own bookkeeping
    // (private on purpose - nothing outside this class touches the storage; RecordHit is the
    // only writer of wounds, TearLimbs the only writer of limbs).
    //
    static void AdvanceGibs(int now, int last);
    static void FreeOldestGib();
    static void FreeOldestFx();
    static void SpawnBlood(const float* origin, const float* dir, int count, int time, int kind,
                           unsigned& seed);

    static int BodyCount(int clientNum);
    static int TotalUsed();
    template<typename Predicate>
    static bool EvictOldest(Predicate pred); // oldest anywhere (pred always true) or oldest of one body

    static std::array<Wound, WOUNDS_TOTAL> Pool;
    static std::array<Gib, GIBS_TOTAL> Gibs;
    static std::array<BloodSprite, FX_TOTAL> BloodFx;
    static unsigned Stamp;
    static int Dropped;
    static unsigned Frames;
  };
}
