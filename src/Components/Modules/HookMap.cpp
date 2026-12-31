// IW4x-32: what this DLL put into the game's code. See HookMap.hpp.

#include "HookMap.hpp"

#include "Command.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"

namespace Components
{
  namespace
  {
    // The bounds of the image an address belongs to, or {0, 0} for an address no
    // image owns - which is where the relay pages live, and one reason the answer
    // "which image took this site" is worth having.
    //
    struct Image
    {
      uintptr_t base;
      uintptr_t end;
    };

    constexpr Image NoImage{0, 0};

    std::size_t ImageSize(const HMODULE module)
    {
      const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
      if (dos->e_magic != IMAGE_DOS_SIGNATURE)
      {
        return 0;
      }

      const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const uint8_t*>(module) + dos->e_lfanew);
      if (nt->Signature != IMAGE_NT_SIGNATURE)
      {
        return 0;
      }

      return nt->OptionalHeader.SizeOfImage;
    }

    Image ImageOf(const void* address)
    {
      HMODULE module = nullptr;
      if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              static_cast<LPCSTR>(address),
                              &module) ||
          !module)
      {
        return NoImage;
      }

      const auto size = ImageSize(module);
      if (size == 0)
      {
        return NoImage;
      }

      const auto base = reinterpret_cast<uintptr_t>(module);
      return {base, base + size};
    }

    // This translation unit, and with it the whole DLL: a function of ours is
    // enough to ask the loader which image it sits in.
    //
    bool Owns(const Image& own, const void* address)
    {
      const auto at = reinterpret_cast<uintptr_t>(address);
      return at >= own.base && at < own.end;
    }

    bool Owns(const Image& image, uintptr_t address)
    {
      return address >= image.base && address < image.end;
    }

    // Where a stub lives, in the words the report prints. A blank has no stub,
    // and saying so is the point: the site holds nothing of ours to jump to.
    //
    const char* StubLocation(const Image& game, const Image& own, const void* stub)
    {
      if (stub == nullptr)
      {
        return "no stub";
      }

      if (Owns(own, stub))
      {
        return "our image";
      }

      if (Owns(game, stub))
      {
        return "the game image";
      }

      return "a page we allocated";
    }

    const char* KindName(const Utils::Hook::SiteKind kind)
    {
      switch (kind)
      {
      case Utils::Hook::SiteKind::Detour:
        return "detour";
      case Utils::Hook::SiteKind::Nop:
        return "blank";
      case Utils::Hook::SiteKind::Hook:
        break;
      }

      return "hook";
    }
  }

  Dvar::Var HookMap::IW4x32HookMapAll;

  void HookMap::RegisterDvars()
  {
    // One switch and it is off: the summary says whether a site is ours and how
    // many we put in, and a line per site is a screenful of addresses nobody wants
    // unless they are looking for one. It changes what is printed and nothing else.
    //
    IW4x32HookMapAll = Dvar::Register<bool>("iw4x32_hookmap_all", false, Game::DVAR_NONE,
                                            "The hookmap command also names every site, one per line");
  }

  void HookMap::Print()
  {
    const auto sites = Utils::Hook::Sites();

    if (sites.empty())
    {
      // Not a broken report: a DLL that redirected nothing would say so. It should
      // never print, though - every component we load puts in at least one site.
      //
      Logger::Print("hookmap: the hooking layer redirected no site\n");
      return;
    }

    const Image game = ImageOf(reinterpret_cast<const void*>(GetModuleHandleA(nullptr)));
    const Image own = ImageOf(reinterpret_cast<const void*>(&HookMap::Print));

    std::size_t hooks = 0;
    std::size_t detours = 0;
    std::size_t blanks = 0;
    std::size_t inGame = 0;
    std::size_t inOwn = 0;
    std::size_t inOurSites = 0;

    for (const auto& site : sites)
    {
      switch (site.kind)
      {
      case Utils::Hook::SiteKind::Detour:
        detours++;
        break;
      case Utils::Hook::SiteKind::Nop:
        blanks++;
        break;
      case Utils::Hook::SiteKind::Hook:
        hooks++;
        break;
      }

      inGame += Owns(game, reinterpret_cast<uintptr_t>(site.place)) ? 1U : 0U;
      // A site inside our own image is a patch of our own data or code, which no
      // component does today; count it so one that starts is visible.
      //
      inOurSites += Owns(own, site.stub) ? 1U : 0U;
      inOwn += Owns(own, site.place) ? 1U : 0U;
    }

    Logger::Print("hookmap: {} sites the hooking layer rewrote ({} hooks, {} detours, {} blanks)\n",
                  sites.size(), hooks, detours, blanks);

    // Say what the list is not. The x64 tables write their own bytes into the image -
    // thousands of relocated operands and the slot-count patches, through a helper of
    // their own - and a number that cannot see them must not claim to count them.
    //
    Logger::Print("hookmap:   (code only: not the x64 engine tables' patches, not our data writes)\n");

    if (game.end != 0)
    {
      Logger::Print("hookmap:   the game image is {:#x}+{:#x}, ours is {:#x}+{:#x}\n", game.base,
                    static_cast<uintptr_t>(game.end - game.base), own.base, static_cast<uintptr_t>(own.end - own.base));
    }

    Logger::Print("hookmap:   {} sites in the game image, {} in ours, {} elsewhere\n", inGame, inOwn,
                  sites.size() - inGame - inOwn);
    Logger::Print("hookmap:   {} of the {} redirects land in this dll, {} outside it\n", inOurSites,
                  hooks + detours, hooks + detours - inOurSites);

    // The one thing here that is a bug on sight: two sites sharing bytes. The
    // second write lands on the first one's jump and one of the two stubs stops
    // ever running, quietly, with a crash somewhere else later. Sites are recorded
    // in install order, not address order, so the install index travels with the
    // site: the later one of a pair wrote last, so it is the live one. That is the
    // whole answer when a component takes a site over from another on purpose -
    // QuickPatch does it to Console's escape stub (Console.cpp:912, QuickPatch.cpp:470)
    // and says in a comment that the install order is what decides.
    //
    struct Placed
    {
      const Utils::Hook::Site* site;
      std::size_t install;
    };

    std::vector<Placed> byAddress;
    byAddress.reserve(sites.size());

    for (std::size_t i = 0; i < sites.size(); i++)
    {
      byAddress.push_back({&sites[i], i});
    }

    std::ranges::sort(byAddress, [](const Placed& a, const Placed& b)
                      {
                        return a.site->place < b.site->place;
                      });

    std::size_t overlaps = 0;
    std::size_t takeovers = 0;
    std::size_t blanksOnSite = 0;
    std::size_t furthest = 0;

    for (std::size_t i = 1; i < byAddress.size(); i++)
    {
      const auto& holder = byAddress[furthest];
      const auto& current = byAddress[i];

      // Measured against the site reaching furthest below this one, not against
      // its neighbour: a 16-byte detour covers the short hooks behind it as well,
      // and a neighbour-only sweep names the first of them and stays quiet about
      // the rest.
      //
      const auto holderEnd = reinterpret_cast<uintptr_t>(holder.site->place) + holder.site->length;

      if (reinterpret_cast<uintptr_t>(current.site->place) < holderEnd)
      {
        // A blank that starts on a redirect of ours is how a six-byte call gets
        // taken apart - blank all six, then put the five-byte jump in at the front
        // (Console.cpp:613, Console.cpp:623). It says nothing about the other one.
        //
        const auto samePlace = current.site->place == holder.site->place;

        if (samePlace &&
            (current.site->kind == Utils::Hook::SiteKind::Nop ||
             holder.site->kind == Utils::Hook::SiteKind::Nop))
        {
          blanksOnSite++;
        }
        else
        {
          if (samePlace)
          {
            takeovers++;
          }

          overlaps++;
          const auto& live = current.install > holder.install ? current : holder;

          Logger::Warning(Game::CON_CHANNEL_SYSTEM,
                          "hookmap:   sites share bytes: #{:<4} {:#x} {:#x} {} stub {:#x} and #{:<4} {:#x} {:#x} {} "
                          "stub {:#x} - #{} is what the game runs\n",
                          current.install, reinterpret_cast<uintptr_t>(current.site->place), current.site->length,
                          KindName(current.site->kind), reinterpret_cast<uintptr_t>(current.site->stub),
                          holder.install, reinterpret_cast<uintptr_t>(holder.site->place), holder.site->length,
                          KindName(holder.site->kind), reinterpret_cast<uintptr_t>(holder.site->stub),
                          live.install);
        }
      }

      if (reinterpret_cast<uintptr_t>(current.site->place) + current.site->length > holderEnd)
      {
        furthest = i;
      }
    }

    if (overlaps == 0 && blanksOnSite == 0)
    {
      Logger::Print("hookmap:   no two sites share a byte\n");
    }
    else
    {
      Logger::Print("hookmap:   {} pairs share bytes, {} of them one site claimed twice, {} blank+redirect pairs "
                    "of ours\n",
                    overlaps, takeovers, blanksOnSite);
    }

    if (!IW4x32HookMapAll.get<bool>())
    {
      Logger::Print("hookmap:   iw4x32_hookmap_all 1 for one line per site\n");
      return;
    }

    // now= is what sits at the site at this moment: E9 for the jump we wrote, 0xE8
    // for a call site, 0x90 for a blank of ours, anything else means someone put
    // their own patch over ours (or restored the stock bytes) after we installed.
    //
    for (std::size_t i = 0; i < sites.size(); i++)
    {
      const auto& site = sites[i];

      Logger::Print("hookmap:   #{:<4} {:#014x} {:#04x} {:<7} stub {:#014x} ({}), now {:#04x}\n", i,
                    reinterpret_cast<uintptr_t>(site.place), site.length, KindName(site.kind),
                    reinterpret_cast<uintptr_t>(site.stub), StubLocation(game, own, site.stub),
                    *static_cast<const uint8_t*>(site.place));
    }
  }

  HookMap::HookMap()
  {
    // Same shape as buildstat: the command is always there and costs nothing until
    // typed, and the dvar only widens the answer.
    //
    Command::Add("hookmap", Print);

    Events::OnDvarInit(RegisterDvars);
  }
}
