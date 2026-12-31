// IW4x-32: the clip brush census. See ClipBrushStat.hpp.

#include "ClipBrushStat.hpp"

#include <string_view>
#include <vector>

#include "Command.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"

namespace Components
{
  Dvar::Var ClipBrushStat::IW4x32ClipBrushStatDetail;

  namespace
  {
    // The content and surface bits the PR-468 classification reads off a brush.
    //
    constexpr auto CONTENTS_SOLID = 0x1;
    constexpr auto CONTENTS_GLASS = 0x10;
    constexpr auto CONTENTS_NOSIGHT = 0x1000;
    constexpr auto CONTENTS_PLAYERCLIP = 0x10000;
    constexpr auto SURF_NODRAW = 0x80;

    // How many brushes the detail listing shows before it says how many it did
    // not. The console stays scrollable.
    //
    constexpr std::size_t DetailListCap = 32;

    // The classes of the census. The first four are the ones PR-468 draws; the
    // last three are the brushes it leaves out, counted so the numbers add up.
    //
    enum class Class
    {
      PlayerClip,  // stops players only, and nothing can be seen of it
      BulletClip,  // player clip that also stops bullets (player clip + nosight)
      HiddenSolid, // solid, but every side of it is nodraw
      Visible,     // drawn by the level itself
      Portal,      // a visibility portal: solid, but nothing collides with it
      NoCollision, // not solid, not glass, no player clip
      Entity,      // under an entity's cmodel, not the world
    };

    constexpr std::size_t ClassCount = 7;

    const char* const ClassNames[ClassCount] =
    {
      "player-clip (stops players only)",
      "also stops bullets",
      "hidden solid",
      "visible",
      "portals",
      "no collision",
      "entity brushes",
    };

    // Mark the brushes below the node, the way the game walks them.
    //
    void MarkEntityBrushes(const Game::clipMap_t& map, const unsigned int index, std::vector<bool>& marks)
    {
      const auto& node = map.leafbrushNodes[index];
      if (node.leafBrushCount > 0)
      {
        for (auto i = 0; i < node.leafBrushCount; ++i)
        {
          marks[node.data.leaf.brushes[i]] = true;
        }

        return;
      }

      // A negative count means that the next node has the brushes that are on
      // both sides of the split.
      //
      if (node.leafBrushCount < 0)
      {
        MarkEntityBrushes(map, index + 1, marks);
      }

      for (const auto offset : node.data.children.childOffset)
      {
        if (offset)
        {
          MarkEntityBrushes(map, index + offset, marks);
        }
      }
    }

    // The class of one brush, the way PR-468's LoadBrushes reads it.
    //
    Class ClassifyBrush(const Game::clipMap_t& map, const std::size_t index, const std::vector<bool>& entityBrushes)
    {
      const auto contents = map.brushContents[index];
      if (entityBrushes[index])
      {
        return Class::Entity;
      }

      if (!(contents & (CONTENTS_SOLID | CONTENTS_GLASS | CONTENTS_PLAYERCLIP)))
      {
        return Class::NoCollision;
      }

      auto portal = false;
      auto hidden = true;
      const auto checkSide = [&map, &portal, &hidden](const std::size_t sideIndex)
      {
        const auto& material = map.materials[sideIndex];
        portal |= std::string_view(material.name).starts_with("portal");
        hidden &= (material.surfaceFlags & SURF_NODRAW) != 0;
      };

      const auto& brush = map.brushes[index];
      for (const auto& sides : brush.axialMaterialNum)
      {
        std::ranges::for_each(sides, checkSide);
      }

      for (std::size_t j = 0; j < brush.numsides; ++j)
      {
        checkSide(brush.sides[j].materialNum);
      }

      // Visibility portals are solid too, but nothing collides with them.
      //
      if (portal)
      {
        return Class::Portal;
      }

      if (contents & CONTENTS_PLAYERCLIP)
      {
        return contents & CONTENTS_NOSIGHT ? Class::BulletClip : Class::PlayerClip;
      }

      if (!(contents & CONTENTS_GLASS) && hidden)
      {
        return Class::HiddenSolid;
      }

      return Class::Visible;
    }

    void PrintDetail(const Game::clipMap_t& map, const std::size_t index, const Class clazz)
    {
      const auto& bounds = map.brushBounds[index];
      Logger::Print("clipbrushstat: brush {} ({}): {:.0f} .. {:.0f} / {:.0f} .. {:.0f} / {:.0f} .. {:.0f}\n",
        index, ClassNames[static_cast<std::size_t>(clazz)],
        bounds.midPoint[0] - bounds.halfSize[0], bounds.midPoint[0] + bounds.halfSize[0],
        bounds.midPoint[1] - bounds.halfSize[1], bounds.midPoint[1] + bounds.halfSize[1],
        bounds.midPoint[2] - bounds.halfSize[2], bounds.midPoint[2] + bounds.halfSize[2]);
    }
  }

  void ClipBrushStat::RegisterDvars()
  {
    // One switch, and it is off: the census answers on its own, and the
    // per-brush listing is what a mapper debugging one clip volume asks for.
    // It changes what is printed and nothing else.
    //
    IW4x32ClipBrushStatDetail = Dvar::Register<bool>("iw4x32_clipbrushstat_detail", false, Game::DVAR_NONE,
      "The clipbrushstat command lists the individual brushes it counts, bounds included");
  }

  ClipBrushStat::ClipBrushStat()
  {
    // A dvar made at load time hangs the x64 game on the CopyString allocator
    // the engine has not initialised yet, so it lands on OnDvarInit (the same
    // note as in DvarFlags).
    //
    Events::OnDvarInit(RegisterDvars);

    // The command is the feature: nothing here runs until someone types it, so
    // there is no per-frame cost and nothing to switch off by default - the
    // switch is on what the census prints, like dvarflags' verbose list.
    //
    Command::Add("clipbrushstat", Print);
  }

  void ClipBrushStat::Print([[maybe_unused]] const Command::Params* params)
  {
    const auto* map = Game::cm;
    if (map == nullptr || map->name == nullptr || map->numBrushes == 0)
    {
      Logger::Print("clipbrushstat: no clip map loaded\n");
      return;
    }

    // The first model is the world and the others belong to entities.
    //
    std::vector<bool> entityBrushes(map->numBrushes);
    for (std::size_t i = 1; i < map->numSubModels; ++i)
    {
      if (const auto node = map->cmodels[i].leaf.leafBrushNode; node > 0)
      {
        MarkEntityBrushes(*map, static_cast<unsigned int>(node), entityBrushes);
      }
    }

    std::size_t counts[ClassCount] = {};
    std::size_t listed = 0;

    for (std::size_t i = 0; i < map->numBrushes; ++i)
    {
      const auto clazz = ClassifyBrush(*map, i, entityBrushes);
      ++counts[static_cast<std::size_t>(clazz)];

      // The detail lists the brushes the draw would show (PR-468 mode 1: the
      // hidden ones) and the entity brushes, which the draw leaves out and no
      // other view of the clip map shows.
      //
      if (IW4x32ClipBrushStatDetail.get<bool>() && listed < DetailListCap &&
        (clazz == Class::PlayerClip || clazz == Class::BulletClip || clazz == Class::HiddenSolid ||
         clazz == Class::Entity))
      {
        PrintDetail(*map, i, clazz);
        ++listed;
      }
    }

    Logger::Print("clipbrushstat: {} ({} brushes)\n", map->name, map->numBrushes);
    for (std::size_t i = 0; i < ClassCount; ++i)
    {
      Logger::Print("clipbrushstat: {} - {}\n", ClassNames[i], counts[i]);
    }

    if (IW4x32ClipBrushStatDetail.get<bool>() && listed > 0)
    {
      const auto drawn = counts[static_cast<std::size_t>(Class::PlayerClip)] +
        counts[static_cast<std::size_t>(Class::BulletClip)] +
        counts[static_cast<std::size_t>(Class::HiddenSolid)];
      if (listed < drawn + counts[static_cast<std::size_t>(Class::Entity)])
      {
        Logger::Print("clipbrushstat: {} more not shown (the list caps at {})\n",
          drawn + counts[static_cast<std::size_t>(Class::Entity)] - listed, DetailListCap);
      }
    }
  }
}