#pragma once

namespace Components
{
  // IW4x-32: HD replacement textures - the module's starting point.
  //
  // Part 1 of the x64 HD plan: the module exists, registers in Loader.cpp and
  // owns its one setting, r_hdTextures (default 0, archived). Nothing else
  // happens - no cache folder is read, no dvar-init work beyond the dvar, and
  // no texture is touched at upload time - so a client on this dll is the
  // stock game. The lookup, the pack format and the upload-time swap are
  // separate tasks on top of this.
  class HdTextures : public Component
  {
  public:
    HdTextures();
  };
}
