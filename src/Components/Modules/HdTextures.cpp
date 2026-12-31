// IW4x-32: HD replacement textures. See HdTextures.hpp.

#include "HdTextures.hpp"

#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"

#include "IW4x32Vk.hpp"

#include <atomic>
#include <filesystem>
#include <mutex>
#include <unordered_map>

namespace Components
{
  namespace
  {
    Dvar::Var r_texturePack;

    std::once_flag                  listed;
    std::atomic<int>                loaded {-1}; // what this start read: -1 = nothing yet
    std::unordered_map<std::string, std::string> pack; // name -> folder; not written after `listed`

    std::string
    lower (std::string s)
    {
      for (char& c : s)
        if (c >= 'A' && c <= 'Z')
          c = static_cast<char> (c - 'A' + 'a');

      return s;
    }

    // List the packs once, so that a picture that isn't in them costs a set
    // lookup and not a search through every folder and archive.
    //
    // images_hd is the kit's own pack; images_hd_full is the optional full
    // pack the owner's art tasks add to. The kit folder wins where a name is
    // in both, so a kit picture is never shadowed by one from the full pack.
    //
    void
    list_pack ()
    {
      const bool wanted (r_texturePack.get<int> () != 0);
      loaded = wanted ? 1 : 0;

      if (!wanted || !IW4x32Vk::Vulkan ())
        return;

      const std::filesystem::path base (
        (*Game::fs_basepath)->current.string);

      const std::filesystem::path dirs[] = {
        base / "IW4x-32" / "files" / "images_hd",
        base / "IW4x-32" / "files" / "images_hd_full", // IW4x-32: the optional full pack; kit folder wins
      };

      for (const std::filesystem::path& d : dirs)
      {
        const std::string folder (d.filename ().string ());
        std::error_code ec; // fresh per folder: a missing images_hd_full must not stop the scan

        for (std::filesystem::directory_iterator i (d, ec), e; !ec && i != e; i.increment (ec))
        {
          // u8string: string() throws on a name this system's own character set can't hold
          const auto u (i->path ().filename ().u8string ());
          const std::string f (lower (std::string (u.begin (), u.end ())));

          if (f.size () > 4 && f.ends_with (".iwi"))
            pack.emplace (f.substr (0, f.size () - 4), folder); // emplace keeps the first: images_hd is listed first
        }
      }

      // The `iw4x32: ` prefix is not decoration: a live test reads a console
      // as its last 400 KB plus the `iw4x32: ` lines of everything before
      // that, and a client logs megabytes of renderer lines after this one.
      // Without the prefix this line is before the window and out of the
      // fetch, and the run's gate reads a console that never said it.
      Logger::Print ("iw4x32: IW4X32_HD;on=1;pictures={}\n", pack.size ()); // IW4x-32: the prefix is the harness's keep-filter on early console lines
    }
  }

  HdTextures::HdTextures ()
  {
    // Registering a dvar copies its name with an allocator the engine has not
    // initialised at load time (same note as Upscale.cpp), so it lands once the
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

    const auto it (pack.find (lower (name)));

    return std::string (it != pack.end () ? (it->second + "/") : "images/") + name + ".iwi";
  }
}
