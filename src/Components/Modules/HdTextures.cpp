// IW4x-32: HD replacement textures - the module's starting point. See HdTextures.hpp.

#include "HdTextures.hpp"

#include "Dvar.hpp"
#include "Events.hpp"

namespace Components
{
  HdTextures::HdTextures ()
  {
    // Registering a dvar copies its name with an allocator the engine has not
    // initialised at load time (same note as Upscale.cpp), so it lands once the
    // engine's own dvar init has run. Off by default and archived: the stock
    // look, and nothing reads a cache folder. Until the swap lands this dvar
    // changes nothing at all - the settings of the full feature (a budget, a
    // detail switch, a mip bias) arrive with the code that uses them.
    //
    Events::OnDvarInit ([] ()
    {
      Dvar::Register<bool> ("r_hdTextures", false, Game::DVAR_ARCHIVE,
                            "Load HD replacement textures from the HD pack; 0 keeps the stock look");
    });
  }
}
