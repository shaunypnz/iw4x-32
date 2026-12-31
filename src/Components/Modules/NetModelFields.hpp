#pragma once

namespace Components
{
  // IW4x-32: the model-index fields of the network tables that ModelCache's own patch
  // does not reach, and the command that prints what every one of them sends.
  //
  // ModelCache re-bits the seven model fields of the clientState table, which is the
  // table its list came from. The game sends a model index in three more places: the
  // view model in hand (playerState), a script mover's model, and the entity union
  // index (entityState, which has one table per entity type). Those still go out in
  // 9 or 10 bits while our model cache holds G_MODELINDEX_LIMIT models, so a model
  // registered at index 512 or above comes back as index & 511 - the wrong soldier,
  // with no error anywhere to say so.
  //
  // Upstream's PR-246 patches them by walking one std::span over the whole netfield
  // region. That works on the 32-bit build, whose tables sit back to back. On x64 the
  // region holds the tables, the counts that bound them and unrelated data between
  // them - the clientState table ends 30 records in, and the bytes after it are not
  // records at all - so a span hands the string compare the small integers it reads
  // there. This walks the same region one validated record at a time instead.
  //
  // A wider field is a wire-format change in both directions, so it only ever applies
  // when both ends run our dll: a server and a client started with
  // iw4x32_net_model_bits 1. It is off by default, which keeps the widths the game
  // ships with, the snapshot sizes stock players expect, and every server that is not
  // ours reachable. The report half (iw4x32_net_model_fields) reads and never writes,
  // so it is always available.
  //
  class NetModelFields : public Component
  {
  public:
    // The one switch: widen the model-index fields the game sends too narrow. Read
    // once, at dvar init, because a field width changed between two snapshots of a
    // running game only garbles that game.
    static Dvar::Var IW4x32NetModelBits;

    static void RegisterDvars();

    // What every model-index field in the game's tables sends, and what the fork's
    // model limit would need.
    static void PrintFields();

    NetModelFields();
  };
}
