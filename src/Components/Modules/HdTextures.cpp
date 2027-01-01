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

    std::once_flag                           listed;
    std::atomic<int>                         loaded {-1}; // what this start read: -1 = nothing yet
    std::unordered_map<std::string, std::string> pack; // lower-case name -> the folder it came from; not written after `listed`

    std::string
    lower (std::string s)
    {
      for (char& c : s)
        if (c >= 'A' && c <= 'Z')
          c = static_cast<char> (c - 'A' + 'a');

      return s;
    }

    // List the packs once, so that a picture that isn't in them costs a map
    // lookup and not a search through every folder and archive.
    //
    // Ultra (2) looks in images_hd_ultra first, then in the HD folders; HD (1)
    // reads only those. images_hd is the kit's own pack; images_hd_full is the
    // optional full pack the owner's art tasks add to - the kit folder wins a
    // name over the full pack, and Ultra wins over both, so a kit or Ultra
    // picture is never shadowed. The game's own pictures stay for everything
    // else, and Direct3D 9 keeps them whatever the setting says.
    //
    void
    list_pack ()
    {
      const int wanted (r_texturePack.get<int> ());
      loaded = wanted;

      if (wanted <= 0 || !IW4x32Vk::Vulkan ())
        return;

      const std::filesystem::path files (
        std::filesystem::path ((*Game::fs_basepath)->current.string) / "IW4x-32" / "files");

      // Ultra first, then the kit's HD pack, then the optional full pack: a
      // name keeps the first folder it is seen in (emplace never overwrites),
      // so the map ends up Ultra > kit > full. HD (1) skips the Ultra folder.
      const std::filesystem::path dirs[] = {
        files / "images_hd_ultra", // IW4x-32: the optional Ultra pack, a download, not in the kit
        files / "images_hd",
        files / "images_hd_full", // IW4x-32: the optional full pack; kit folder wins
      };

      for (int k (wanted >= 2 ? 0 : 1); k < 3; ++k)
      {
        const std::filesystem::path& d (dirs[k]);
        const std::string folder (d.filename ().string ());
        std::error_code ec; // fresh per folder: a missing folder must not stop the scan

        for (std::filesystem::directory_iterator i (d, ec), e; !ec && i != e; i.increment (ec))
        {
          // u8string: string() throws on a name this system's own character set can't hold
          const auto u (i->path ().filename ().u8string ());
          const std::string f (lower (std::string (u.begin (), u.end ())));

          if (f.size () > 4 && f.ends_with (".iwi"))
            pack.emplace (f.substr (0, f.size () - 4), folder);
        }
      }

      // IW4x-32: the `iw4x32: ` prefix is the live harness's one-shot marker
      // (it re-reads the head of the console file for exactly that prefix): the
      // Vulkan renderer logs megabytes, the tail of the file never reaches the
      // gates, and a marker printed here once per start would otherwise be cut
      // off before any gate reads it.
      Logger::Print ("iw4x32: IW4X32_HD;on={};pictures={}\n", wanted, pack.size ());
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
      r_texturePack = Dvar::Register<int> ("r_texturePack", 1, 0, 2, Game::DVAR_ARCHIVE,
                                          "Sharper ground and metal textures (Vulkan renderer only); "
                                          "2 also takes the 4096-pixel Ultra pictures; "
                                          "takes effect when the game starts");
    });
  }

  bool HdTextures::
  RestartNeeded ()
  {
    return loaded >= 0 && IW4x32Vk::Vulkan () && r_texturePack.get<int> () != loaded;
  }

  std::string HdTextures::
  Path (const char* name)
  {
    std::call_once (listed, list_pack);

    const auto it (pack.find (lower (name)));

    return std::string (it != pack.end () ? (it->second + "/") : "images/") + name + ".iwi";
  }
}
