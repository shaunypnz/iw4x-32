#pragma once

namespace Components
{
  // IW4x-32: the teammate dots on the minimap and the compass at 32 players. The game picks one dot
  // size for every lobby it is ever in: the blip is `compassFriendlyWidth`/`Height` (compass) and
  // `cg_hudMapFriendlyWidth`/`Height` (the corner map), read once from the rawfile, and 18 slots and
  // 32 slots get the same dot. At 32 the dots of a team standing together land on each other and the
  // compass reads as one smudge.
  //
  // This changes the picture on its way to the screen and nothing else: a dot whose smaller edge is
  // under a floor is grown about its own centre (so it stays on the player it stands for), and a dot
  // that lands on top of one already drawn this frame can be kept out as the same crowd. Both are
  // decided in DensityLayout::DotField, which is engine-free and covered by
  // iw4x32/tools/check_density_hud.py; this file only recognises a dot and forwards the rectangle.
  //
  // Strictly client-side, and strictly the player's own map: it writes no dvar, sends nothing, and
  // touches no fastfile - a stock server cannot tell it is there. It stays on the friendly blips:
  // the dvar below keys on a material-name substring and the default is the game's own word for a
  // teammate (the blip materials are compassping_friendly_mp, _friendlyfiring_, _friendlyyelling_,
  // _friendly_party_ and compassping_sentry_friendly; the enemy blips carry no such word, so nothing
  // here makes an enemy easier to see).
  //
  // Everything defaults to the stock look: iw4x32_hudmap_min 0 and iw4x32_hudmap_cluster 0 mean the
  // filter returns on its first test and the dot is drawn exactly as the game laid it out.
  class Minimap final : public Component
  {
  public:
    Minimap();

    // The dvars below, from Events::OnDvarInit - a dvar registered while the DLL loads hangs the x64
    // game on the CopyString allocator it has not initialised yet (the same note as in Wide). Until
    // they exist every one of them reads as 0 / empty, which is the stock map.
    //
    static void RegisterDvars();

    // iw4x32_hudmap_min (0 = stock): the smallest side, in device pixels, a dot may be drawn at.
    // A dot already at least this big is left exactly where and how the game put it.
    static Dvar::Var DotMin;

    // iw4x32_hudmap_max: the most a dot may be grown to, so a floor typed too high cannot paint a
    // teammate over the whole compass. Only read when the floor is on.
    static Dvar::Var DotMax;

    // iw4x32_hudmap_cluster (0 = off): dots this many pixels apart, from the same material, in the
    // same frame, are one crowd - the later one is not drawn.
    static Dvar::Var ClusterPx;

    // iw4x32_hudmap_key ("friendly"): the substring a blip's own material name must carry to be one
    // of our dots. Empty is off - no picture matches, and the filter never reaches a decision.
    static Dvar::Var DotKey;

    // iw4x32_hudmap_minplayers (19): the smallest level this does anything in. 19 is one above the
    // stock image's 18 slots, so a normal 18-player match keeps the stock map whatever else is set.
    static Dvar::Var MinPlayers;

    // "hudmapstat": the settings, the level's slot count, the materials the key matched, and the dot
    // edges that actually went to the screen this level - the numbers a run reads to tell "the floor
    // grew my dots" apart from "the floor did nothing", which look identical on a screenshot.
    static void PrintMap();

  private:
    // The seam Wide asks on the way to R_AddCmdDrawStretchPic (see Wide.hpp): recognise a dot, ask
    // the field, rewrite or refuse. Off is one test on two integers that are already in the cache.
    //
    static bool FilterDraw(float* x, float* y, float* w, float* h, Game::Material* material,
      void* context);

    // Once a frame: the level's player count for the density test, and the frame boundary for the
    // clustering (last frame's dots say nothing about this frame's crowds).
    //
    static void FrameTick();

    // Whether the substring is in a material name, case-insensitively, and the four answers the last
    // materials got - the blips repeat every frame, so this is what keeps a per-draw string search
    // off the hot path.
    //
    static bool MatchesKey(const char* name);
  };
}
