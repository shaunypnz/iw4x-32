#pragma once

#include "Command.hpp"
#include "Dvar.hpp"

namespace Components
{
  // IW4x-32: clipbrushstat - the clip brush census. Upstream PR-468 adds
  // r_drawClipBrushes, which draws the level's brushes that stop players in
  // their real shape. This answers the same question in text, without drawing
  // anything and without a hook of its own: how many brushes the level's clip
  // map holds, how many of them belong to entities (PR-468 leaves those out,
  // "scripts decide where those are"), how many are visibility portals, and
  // how the rest split into the classes PR-468 draws - the ones that stop
  // players only, the ones that also stop bullets, the hidden solids and the
  // visible ones. With iw4x32_clipbrushstat_detail on it lists the individual
  // brushes of the classes the draw would show, bounds included.
  //
  // Read-only. It prints and changes nothing - no state is set, nothing goes
  // on the wire - so it reads the same whether the server underneath it is
  // ours or a native one, and a stock client sees none of it (the command is
  // ours, the clip map is the game's).
  //
  class ClipBrushStat : public Component
  {
  public:
    ClipBrushStat();

  private:
    static void RegisterDvars();

    // The command. The census is the long form and only that one part costs
    // anything, so the detail listing is what the dvar switches on, like
    // dvarflags' verbose list.
    //
    static void Print(const Command::Params* params);

    static Dvar::Var IW4x32ClipBrushStatDetail;
  };
}