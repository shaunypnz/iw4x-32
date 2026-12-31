#pragma once

#include "Dvar.hpp"
#include "ModelCache.hpp"

namespace Components
{
  // IW4x-32: the model index pool, read back. ModelCache grows the game's two model arrays
  // to G_MODELINDEX_LIMIT, and everything above the game's own count is private ground that
  // nothing hands out today - upstream's resize-models proposal (PR-390) would be the first,
  // and its only message when that ground runs out is a bare script error naming neither the
  // index it wanted nor how many were free. This answers the question such an error leaves
  // open: how full is the pool, what is in it, and how big a gap is still there for a clone.
  //
  // Read-only. It walks the two pointer arrays and the asset names they point at and nothing
  // else: no hook, no write, nothing on the wire, so it reads the same whether the server
  // underneath it is ours or a native one.
  //
  class ModelStat : public Component
  {
  public:
    ModelStat();

  private:
    // The private ground: the game's own count of models plus the room ModelCache kept for
    // the mod weapons, and the one slot past that where a runtime allocation would begin.
    // This is the index a clone allocator scanning down from G_MODELINDEX_LIMIT stops at.
    //
    static constexpr int FIRST_PRIVATE_MODEL = ModelCache::BASE_GMODEL_COUNT + ModelCache::ADDITIONAL_GMODELS + 1;

    // The name of every private model the short form prints. The private region is empty on
    // a stock map, so anything in it is worth naming - the cap is only for a map or a mod
    // that legitimately uses hundreds of slots, which iw4x32_modelstat_log prints in full.
    //
    static constexpr int NAMED_MODELS = 8;

    static void RegisterDvars();

    // The command, and one pass over one of the two arrays for it. Reads only.
    //
    static void Print();
    static void PrintPool(const char* label, Game::XModel** models, bool listAll);

    static Dvar::Var IW4x32ModelStatLog;
  };
}
