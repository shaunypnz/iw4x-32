#pragma once

#include <string>

namespace Components
{
  // IW4x-32: sharper replacement textures.
  //
  // The pack is part of the player kit, IW4x-32/files/images_hd/, with one
  // .iwi file per replaced picture, named after the game's picture.
  // The game's own files are never touched: with r_texturePack 1 a picture
  // that is in the pack is opened there, and everything else (streaming,
  // mipmaps, video memory budget) goes on as for the game's own.
  //
  // r_texturePack 2 (Ultra) adds the 4096-pixel pack, IW4x-32/files/
  // images_hd_ultra/: it is looked in first and wins a name, and the HD pack
  // covers what it does not have. The Ultra pack is optional - it is offered
  // as a download, not shipped in the kit (owner, 2026-12-31).
  //
  // Only with our Vulkan renderer (owner, 2026-12-26): Direct3D 9 keeps the
  // game's own. With r_texturePack 0, or with no pack, every path is the stock one. The
  // setting is read once, before the first picture loads: a picture changing
  // its file while the streamer holds its sizes would be a broken picture.
  //
  class HdTextures : public Component
  {
  public:
    HdTextures();

    // The path the game opens for the picture `name`.
    //
    static std::string Path (const char* name);

    // The setting was changed since this start read it.
    //
    static bool RestartNeeded ();
  };
}
