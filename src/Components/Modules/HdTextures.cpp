// IW4x-32: HD replacement textures. See HdTextures.hpp.

#include "HdTextures.hpp"

#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"

#include "IW4x32Vk.hpp"

#include <atomic>
#include <filesystem>
#include <mutex>
#include <unordered_set>

namespace Components
{
  namespace
  {
    Dvar::Var r_texturePack;

    std::once_flag                  listed;
    std::atomic<int>                loaded {-1}; // what this start read: -1 = nothing yet
    std::unordered_set<std::string> pack; // names, lower case; not written after `listed`

    std::string
    lower (std::string s)
    {
      for (char& c : s)
        if (c >= 'A' && c <= 'Z')
          c = static_cast<char> (c - 'A' + 'a');

      return s;
    }

    // List the pack once, so that a picture that isn't in it costs a set
    // lookup and not a search through every folder and archive.
    //
    void
    list_pack ()
    {
      const bool wanted (r_texturePack.get<int> () != 0);
      loaded = wanted ? 1 : 0;

      if (!wanted || !IW4x32Vk::Vulkan ())
        return;

      const std::filesystem::path d (
        std::filesystem::path ((*Game::fs_basepath)->current.string) / "IW4x-32" / "files" / "images_hd");

      std::error_code ec;
      for (std::filesystem::directory_iterator i (d, ec), e; !ec && i != e; i.increment (ec))
      {
        // u8string: string() throws on a name this system's own character set can't hold
        const auto u (i->path ().filename ().u8string ());
        const std::string f (lower (std::string (u.begin (), u.end ())));

        if (f.size () > 4 && f.ends_with (".iwi"))
          pack.insert (f.substr (0, f.size () - 4));
      }

      Logger::Print ("IW4X32_HD;on=1;pictures={}\n", pack.size ());
    }
  }

  HdTextures::HdTextures ()
  {
    // Registering a dvar copies its name with an allocator the engine has not
    // initialised at load time (same note as SceneUpscale.cpp), so it lands once the
    // engine's own dvar init has run. On by default. Not r_hdTextures: v3.0 had
    // a switch of that name that did nothing, and saved it as 0 in every config.
    //
    Events::OnDvarInit ([] ()
    {
      r_texturePack = Dvar::Register<int> ("r_texturePack", 1, 0, 1, Game::DVAR_ARCHIVE,
                                          "Sharper ground and metal textures (Vulkan renderer only); "
                                          "takes effect when the game starts");
    });
  }

  bool HdTextures::
  RestartNeeded ()
  {
    return loaded >= 0 && IW4x32Vk::Vulkan () && (r_texturePack.get<int> () != 0) != (loaded == 1);
  }

  std::string HdTextures::
  Path (const char* name)
  {
    std::call_once (listed, list_pack);

    const bool hd (!pack.empty () && pack.contains (lower (name)));

    return std::string (hd ? "images_hd/" : "images/") + name + ".iwi";
  }
}
