#include "Minimap.hpp"
#include "DensityLayout.hpp"
#include "Command.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"
#include "Scheduler.hpp"
#include "Wide.hpp"

namespace Components
{
  namespace
  {
    // The dot rules, and the counts that go with them. One field for the whole process: the blips of
    // one frame are drawn in one pass, and there is one local client playing.
    //
    DensityLayout::DotField g_field;

    // The frame's answer to "is this a level dense enough to need this at all", taken once a frame
    // from the server's own slot count: 32 on an IW4x-32 match, 18 on anything stock. It is the
    // number the feature is named after, and it costs one load per frame instead of one per draw.
    //
    int g_levelSlots;

    // The materials this frame's draws asked about and what the key said about each. Reset at the
    // frame boundary, which is what lets the key be a substring search at all: the friendly blips are
    // a handful of materials repeated sixty times a second, so a per-draw search becomes a
    // per-material one.
    //
    constexpr int KEY_CACHE = 16;

    struct KeyCacheEntry
    {
      const char* name;
      bool match;
    };

    KeyCacheEntry g_keyCache[KEY_CACHE];
    int g_keyCacheCount;

    // Materials that matched this level, for hudmapstat to name. Asset names - no player, no
    // position - and bounded: the game has a fixed handful of friendly blips.
    //
    constexpr int MATCH_NAMES = 8;

    const char* g_matched[MATCH_NAMES];
    int g_matchedCount;

    // A level's clock running backwards is a new level (the client globals are zeroed for it), which
    // is where the per-level numbers start again - the same reading Feed.cpp uses.
    //
    int g_lastTime;

    // One line per level saying the rules really met some dots, printed the first time this many have
    // gone through (about ten seconds of compass at 60 fps). It exists because a run cannot type a
    // console command: `hudmapstat` answers a player, and without this line a live test that set
    // iw4x32_hudmap_min could only guess from a screenshot whether the filter ever saw a blip. It is
    // printed only while the rules are on, so the stock client prints nothing - and it is one line,
    // not a log: the harness reads the tail of the client console, and Wide.cpp records what a log
    // that runs the whole match costs.
    //
    constexpr int SAY_AFTER_DOTS = 600;

    bool g_said;

    // Whether a material name is one of our dots is DensityLayout::Carries - the same test the
    // self-test runs the image's own blip names through, so the "teammates only" rule cannot drift
    // away from the rule the checker proves.
    //
    void RememberMatch(const char* name)
    {
      for (auto& entry : std::span(g_matched, g_matchedCount))
      {
        if (std::strcmp(entry, name) == 0)
        {
          return;
        }
      }

      if (g_matchedCount < MATCH_NAMES)
      {
        g_matched[g_matchedCount++] = name;
      }
    }

    void StartLevel()
    {
      g_matchedCount = 0;
      g_keyCacheCount = 0;
      g_said = false;
    }
  }

  Dvar::Var Minimap::DotMin;
  Dvar::Var Minimap::DotMax;
  Dvar::Var Minimap::ClusterPx;
  Dvar::Var Minimap::DotKey;
  Dvar::Var Minimap::MinPlayers;

  bool Minimap::MatchesKey(const char* name)
  {
    // A material's name is a fixed fastfile string for as long as the level holds it, so the pointer
    // is the key and one compare answers the question for the rest of the frame.
    //
    for (auto& entry : std::span(g_keyCache, g_keyCacheCount))
    {
      if (entry.name == name)
      {
        return entry.match;
      }
    }

    const std::string key = DotKey.get<std::string>();
    const auto match = DensityLayout::Carries(name, key.c_str(), key.size());

    // Past a full cache the answer is simply recomputed: a cache that filled up costs a search, not a
    // wrong answer.
    //
    if (g_keyCacheCount < KEY_CACHE)
    {
      g_keyCache[g_keyCacheCount++] = {name, match};
    }

    return match;
  }

  bool Minimap::FilterDraw(float* x, float* y, float* w, float* h, Game::Material* material,
    void* /*context*/)
  {
    // Off is off, and off is two integer loads the dvar system answers from its own cache: no string,
    // no field, no count. Both dvars read 0 before they exist, which is the stock map.
    //
    const int minSide = DotMin.get<int>();
    const int cluster = ClusterPx.get<int>();

    if (minSide == 0 && cluster == 0)
    {
      return true;
    }

    // A level with stock slots keeps the stock dots whatever the cvars say: this feature exists for
    // the density, and an 18-slot match is not dense.
    //
    if (g_levelSlots < MinPlayers.get<int>())
    {
      return true;
    }

    if (material == nullptr || material->info.name == nullptr)
    {
      return true;
    }

    if (!MatchesKey(material->info.name))
    {
      return true;
    }

    RememberMatch(material->info.name);

    const DensityLayout::DrawRect in{*x, *y, *w, *h};
    DensityLayout::DrawRect out{};

    g_field.Configure(minSide, DotMax.get<int>(), cluster);

    if (!g_field.Offer(in, material, out))
    {
      return false;
    }

    g_field.Note(in, out);

    *x = out.x;
    *y = out.y;
    *w = out.w;
    *h = out.h;
    return true;
  }

  void Minimap::FrameTick()
  {
    g_field.BeginFrame();

    // The frame boundary clears the key cache too: a fastfile string is only good for as long as the
    // level that loaded it, and a level change is exactly when that changes.
    //
    g_keyCacheCount = 0;
    g_levelSlots = Game::cgsArray[0].maxclients;

    const auto time = Game::cgArray[0].time;

    if (time < g_lastTime)
    {
      StartLevel();
    }

    g_lastTime = time;

    if (!g_said && g_field.Counted() >= SAY_AFTER_DOTS)
    {
      g_said = true;

      Logger::Print("iw4x32: hudmap grew {} of {} dots to the {} px floor and merged {} into one crowd; "
                    "the blips on the screen measured {:.1f} to {:.1f} px\n",
        g_field.Grown(), g_field.Counted(), DotMin.get<int>(), g_field.Merged(),
        g_field.Narrowest(), g_field.Widest());
    }
  }

  void Minimap::RegisterDvars()
  {
    DotMin = Dvar::Register<int>("iw4x32_hudmap_min", 0, 0, 64, Game::DVAR_NONE,
      "The smallest side, in pixels, a teammate dot is drawn at; 0 (the default) is the stock size, "
      "and a dot already big enough is left exactly as the game laid it out");

    DotMax = Dvar::Register<int>("iw4x32_hudmap_max", 24, 4, 96, Game::DVAR_NONE,
      "How big a dot may be grown to at most - the ceiling on iw4x32_hudmap_min");

    ClusterPx = Dvar::Register<int>("iw4x32_hudmap_cluster", 0, 0, 48, Game::DVAR_NONE,
      "Dots this many pixels apart are one crowd and only the first is drawn; 0 (the default) never "
      "merges, which is the stock map");

    DotKey = Dvar::Register<const char*>("iw4x32_hudmap_key", "friendly", Game::DVAR_NONE,
      "The word a blip's material name must carry to be one of these dots (the game's own friendly "
      "blips: compassping_friendly_mp and friends); empty is off");

    MinPlayers = Dvar::Register<int>("iw4x32_hudmap_minplayers", 19, 2, 64, Game::DVAR_NONE,
      "The smallest server slot count this does anything in; 19 (the default) is one above the stock "
      "18, so a normal match is untouched");
  }

  void Minimap::PrintMap()
  {
    const int minPlayers = MinPlayers.get<int>();

    Logger::Print("hudmapstat: server has {} slots, iw4x32_hudmap_minplayers {} - {}; rules {}: floor "
                  "{} px, ceiling {} px, cluster {} px, key \"{}\"\n",
      g_levelSlots, minPlayers,
      g_levelSlots >= minPlayers ? "dense enough" : "not dense, so the stock map",
      g_field.Off() ? "off" : "on", DotMin.get<int>(), DotMax.get<int>(), ClusterPx.get<int>(),
      DotKey.get<std::string>());

    Logger::Print("hudmapstat: {} dots asked for while on, {} grown to the floor, {} merged into one "
                  "crowd, {} of them drawn this frame\n",
      g_field.Counted(), g_field.Grown(), g_field.Merged(), g_field.Kept());

    if (g_field.Counted() == 0)
    {
      Logger::Print("hudmapstat: nothing was asked for while the rules were on - either the compass was "
                    "never on screen or the key matches no material this level drew\n");
      return;
    }

    // The three answers that tell a run whether the floor did anything: how many dots went out a
    // different size than they came, how big the dots really were on the way to the screen, and the
    // one picture the ceiling would have stretched too far (a long thin blip, left alone on purpose).
    //
    Logger::Print("hudmapstat: {} of them went out a different size than they came, and the dots on the "
                  "screen measured {:.1f} to {:.1f} px on their short edge\n",
      g_field.Resized(), g_field.Narrowest(), g_field.Widest());

    if (g_field.CeilingBlocks() > 0)
    {
      Logger::Print("hudmapstat: {} of them were left the game's own size because growing them to the "
                    "floor would stretch the long edge past iw4x32_hudmap_max {}\n",
        g_field.CeilingBlocks(), DotMax.get<int>());
    }

    if (g_matchedCount > 0)
    {
      std::string line = "hudmapstat: material(s) matched by the key:";

      for (auto& name : std::span(g_matched, g_matchedCount))
      {
        line += " ";
        line += name;
      }

      Logger::Print("{}\n", line);
    }
  }

  Minimap::Minimap()
  {
    // The dvars land on dvar init like every other one here (the CopyString allocator note). The seam
    // and the frame tick go in now: a filter asked before the dvars exist reads them as 0, which is
    // the stock map, and the compass only ever draws after a connect.
    //
    Events::OnDvarInit(RegisterDvars);

    Command::Add("hudmapstat", PrintMap);

    // Wide owns the detour of R_AddCmdDrawStretchPic; this is the seam it hands out (see Wide.hpp).
    //
    Wide::AddDrawFilter(&Minimap::FilterDraw, nullptr);

    // Once a frame on the main pipeline, the same place Wide reads its panel from: the level's slot
    // count for the density test, and the frame boundary for clustering.
    //
    Scheduler::Loop([]
    {
      FrameTick();
    }, Scheduler::Pipeline::MAIN);
  }
}
