// IW4x-32: the model index pool, read back. See ModelStat.hpp.

#include "ModelStat.hpp"

#include "Command.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"
#include "ModelCache.hpp"

namespace Components
{
  namespace
  {
    // The first path segment of a model asset name: "models" for "models/soldier/foo", the
    // whole name when it carries no slash at all.
    //
    // What a loader is allowed to write as a name is not written down anywhere we can read
    // without a running game (the zone files carry no plain name pool, and the pinned x64
    // image is not in any folder this worktree reaches), so this does not hard-code a
    // prefix. It learns the naming from the part of the pool the game filled itself and
    // calls anything else out by name - which is exactly what a runtime clone is: upstream's
    // PR-390 parks its clones under "resizeModel_<entNum>_<name>", a name no asset loader
    // ever writes, and that is the only trace one leaves in the pool.
    //
    // The scan stops at MaxNameLength: a name from a mod's fastfile is a string this module
    // cannot prove is terminated, and a segment is only ever compared with other segments,
    // never printed as a C string.
    //
    constexpr size_t MaxNameLength = 64;
    constexpr size_t NAMING_SEGMENTS = 16;

    std::string_view FirstSegment(const char* name)
    {
      if (!name)
      {
        return std::string_view();
      }

      auto length = 0u;

      while (length < MaxNameLength && name[length] != '\0' && name[length] != '/')
      {
        ++length;
      }

      return std::string_view(name, length);
    }

    void AddSegment(std::vector<std::string>& segments, const std::string_view& segment)
    {
      if (segment.empty() || segments.size() >= NAMING_SEGMENTS)
      {
        return;
      }

      for (const auto& known: segments)
      {
        if (known == segment)
        {
          return;
        }
      }

      segments.emplace_back(segment);
    }

    bool NamedLike(const std::vector<std::string>& segments, const std::string_view& segment)
    {
      for (const auto& known: segments)
      {
        if (known == segment)
        {
          return true;
        }
      }

      return false;
    }
  }

  Dvar::Var ModelStat::IW4x32ModelStatLog;

  void ModelStat::RegisterDvars()
  {
    // One switch for the long form, and it is off: nobody gets a model list they did not
    // ask for. It changes what is printed and nothing else - the walk is the same either
    // way, and none of this reaches the server, the connect string or the userinfo.
    //
    IW4x32ModelStatLog = Dvar::Register<bool>("iw4x32_modelstat_log", false, Game::DVAR_NONE,
                                              "The modelstat command also names every model in the private part of the pool");
  }

  void ModelStat::PrintPool(const char* label, Game::XModel** const models, const bool listAll)
  {
    // The private models worth a line of their own: index and asset name.
    //
    std::vector<std::pair<int, std::string>> named;

    // The private models whose name is not like the game's own, and the naming the game
    // itself used - collected on the way to the private part, which is why one pass is
    // enough and why an empty game region means no naming check is possible.
    //
    std::vector<std::pair<int, std::string>> unlike;
    std::vector<std::string> segments;

    auto used = 0;
    auto privateUsed = 0;

    // The run of empty private indices we are standing in, the longest run of them and the
    // index that run starts at, and the lowest empty private index of all.
    //
    auto freeRun = 0;
    auto freeRunStart = FIRST_PRIVATE_MODEL;
    auto longestFreeRun = 0;
    auto longestRunStart = -1;
    auto firstFree = -1;

    // Index 0 is not a slot anyone hands out: an entity with no model carries 0 there, and
    // the game's own walk of both arrays runs from 1 to its count - the pair of references
    // ModelCache re-bases for the server cache points at cached_models + 1 * sizeof(XModel*)
    // and at cached_models + BASE_GMODEL_COUNT * sizeof(XModel*), a loop's first element and
    // its end. Counting slot 0 would report the game's own array as one emptier than it is.
    //
    for (auto index = 1; index < ModelCache::G_MODELINDEX_LIMIT; ++index)
    {
      const auto* model = models[index];

      if (model)
      {
        ++used;
      }

      // Below the private ground the game's own models carry no news; only the count
      // matters there, and the run bookkeeping starts at the boundary.
      //
      if (index < FIRST_PRIVATE_MODEL)
      {
        if (model)
        {
          AddSegment(segments, FirstSegment(model->name));
        }

        continue;
      }

      if (!model)
      {
        if (freeRun == 0)
        {
          freeRunStart = index;
        }

        ++freeRun;

        if (freeRun > longestFreeRun)
        {
          longestFreeRun = freeRun;
          longestRunStart = freeRunStart;
        }

        if (firstFree < 0)
        {
          firstFree = index;
        }

        continue;
      }

      ++privateUsed;
      freeRun = 0;

      const auto name(model->name ? model->name : "(no name)");

      if (listAll || static_cast<int>(named.size()) < NAMED_MODELS)
      {
        named.emplace_back(index, name);
      }

      // An empty `segments` means the game had no model at all when this ran (a dedicated
      // server before the map load), so there is no naming to compare against and nothing
      // is unlike it.
      //
      if (!segments.empty() && !NamedLike(segments, FirstSegment(model->name)))
      {
        unlike.emplace_back(index, name);
      }
    }

    // What an allocator scanning DOWN from the top would get before it hits a used slot.
    // The longest run is the useful number for someone who could scan anywhere; this one
    // is the answer a top-down allocator (PR-390's, for one) actually gets.
    //
    auto freeFromTop = 0;
    for (auto index = ModelCache::G_MODELINDEX_LIMIT - 1; index >= FIRST_PRIVATE_MODEL && !models[index]; --index)
    {
      ++freeFromTop;
    }

    Logger::Print("modelstat {}: {} of {} in use; private {}-{}: {} in use, {} free\n",
                  label,
                  used,
                  ModelCache::G_MODELINDEX_LIMIT,
                  FIRST_PRIVATE_MODEL,
                  ModelCache::G_MODELINDEX_LIMIT - 1,
                  privateUsed,
                  ModelCache::G_MODELINDEX_LIMIT - FIRST_PRIVATE_MODEL - privateUsed);

    Logger::Print("modelstat {}: longest free run {} from {}; {} free from the top; first free {}\n",
                  label,
                  longestFreeRun,
                  longestRunStart,
                  freeFromTop,
                  firstFree < 0 ? std::string("none") : std::to_string(firstFree));

    // The naming line. A private model named unlike the rest is not something the asset
    // loader registered - it is one a running game made for itself, and the only sign of
    // it, since a clone takes no slot in the configstrings and the source keeps its index.
    //
    if (segments.empty())
    {
      Logger::Print("modelstat {}: no game model in the pool yet, so nothing to compare names against\n", label);
    }
    else if (!unlike.empty())
    {
      // Name the naming, so the line can be judged without another command: on a normal
      // level that is one segment, the folder every model of the game lives under.
      //
      std::string known;

      for (const auto& segment: segments)
      {
        if (!known.empty())
        {
          known += ", ";
        }

        known += segment;
      }

      Logger::Warning(Game::CON_CHANNEL_ERROR,
                      "modelstat {}: {} of the {} private models are not named like the game's own ({})\n",
                      label,
                      unlike.size(),
                      privateUsed,
                      known);
    }
    else
    {
      Logger::Print("modelstat {}: every private model is named like the game's own\n", label);
    }

    for (const auto& [index, name]: unlike)
    {
      Logger::Print("modelstat {}: {} - {} (named unlike the rest)\n", label, index, name);
    }

    for (const auto& [index, name]: named)
    {
      Logger::Print("modelstat {}: {} - {}\n", label, index, name);
    }

    if (!listAll && privateUsed > static_cast<int>(named.size()))
    {
      Logger::Print("modelstat {}: {} more in the private region (iw4x32_modelstat_log 1 names them)\n",
                    label, privateUsed - static_cast<int>(named.size()));
    }
  }

  void ModelStat::Print()
  {
    if (!ModelCache::modelsHaveBeenReallocated)
    {
      // The demo flags leave ModelCache alone, so there is no grown pool and no private
      // ground to read. Say that rather than print two lines of stock-count numbers that
      // would look like a pool that is merely empty.
      //
      Logger::Print("modelstat: the model arrays are the stock ones here, so there is no grown pool to read\n");
      return;
    }

    const auto listAll(IW4x32ModelStatLog.get<bool>());

    PrintPool("server cache", ModelCache::cached_models_reallocated, listAll);
    PrintPool("cgame", ModelCache::gameModels_reallocated, listAll);
  }

  ModelStat::ModelStat()
  {
    // A dvar made at load time hangs the x64 game on the CopyString allocator the engine
    // has not initialised yet, so it lands on OnDvarInit (the same note as in NetStats).
    //
    Events::OnDvarInit(RegisterDvars);

    // The command is the feature: nothing here runs unless someone types it, so there is
    // no per-frame cost and nothing to switch off.
    //
    Command::Add("modelstat", Print);
  }
}
