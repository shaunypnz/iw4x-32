#include <STDInclude.hpp>

#include "IW4x32GraphicsMenu.hpp"
#include "Dedicated.hpp"
#include "Events.hpp"
#include "HdTextures.hpp"
#include "Logger.hpp"
#include "Menus.hpp"
#include "Command.hpp"
#include "Scheduler.hpp"
#include "UIScript.hpp"
#include "IW4x32Vk.hpp"

namespace Components
{
  const char* const IW4x32GraphicsMenu::MENU_FILE = "ui_mp/iw4x32_graphics.menu";
  const char* const IW4x32GraphicsMenu::MENU_NAME = "iw4x32_graphics";
  const char* const IW4x32GraphicsMenu::SETTINGS_ROW =
      // in page order - check_graphics_menu.py's row gate wants the row equal to the order the
      // controls appear on the page
      "IW4X32-GFX r_backend r_aa r_texturePack r_detailQuality r_shadowQuality r_movingShadows r_rtEffects r_upscaler r_renderScale r_sharpness r_framegen r_hdr r_hdrPaperWhite r_hdrPeak cg_goreLevel cg_blood iw4x32_photoMode cg_matchSummary";

  namespace
  {
    // The settings the page controls, the key each has in the IW4X32_GFX line, and whether this module
    // must add the archive flag: r_backend and r_shadowQuality are registered by the private renderer
    // module with DVAR_NONE, so a choice made on the page would not be saved. The upscaler's four
    // register with DVAR_ARCHIVE themselves, but a `+set` on the launch command line mints them as
    // externals whose re-registration the engine answers by dropping our flags (2026-12-21 RX 9070:
    // the kit's own line did that, and the settings never reached the config) - so the page re-asserts
    // the bit on every one of its settings. Nothing here removes a flag.
    struct Setting
    {
      const char* dvar;
      const char* key;
      bool addArchive;
    };

    constexpr Setting SETTINGS[] = {
        {"r_backend", "backend", true},
        {"r_texturePack", "textures", true},
        {"r_detailQuality", "detail", true},
        {"r_shadowQuality", "shadow", true},
        {"r_movingShadows", "moving", true},
        {"r_rtEffects", "rays", true},
        {"r_upscaler", "upscaler", true},
        {"r_renderScale", "scale", true},
        {"r_sharpness", "sharpness", true},
        {"r_framegen", "framegen", true},
        {"cg_goreLevel", "gore", true},
        {"cg_blood", "blood", true},
        {"iw4x32_photoMode", "photo", true},
        {"cg_matchSummary", "matchSummary", true},
        {"r_aa", "aa", true},
        {"r_hdr", "hdr", true},
        {"r_hdrPaperWhite", "hdrwhite", true},
        {"r_hdrPeak", "hdrpeak", true},
    };

    // The page. Built from IW4x's own option macros (ui_mp/pc_options.inc), so it looks and behaves like
    // the stock option pages. Settings the renderer reads when it starts set ui_showApply: leaving the
    // options then opens the game's own "apply changes" popup (main_options does that), and "Apply now"
    // restarts the renderer at once.
    constexpr const char* PAGE = R"IW4X32MENU(#include "ui/menudef.h"
#include "ui_mp/main.inc"
#include "ui_mp/pc_options.inc"

#define PC_OPTIONS_ROW_MEM							ui_row_iw4x32_graphics

// the stock hint text starts at row 12 and this page has 19 rows: it was drawn over them. The stock one is moved
// off the screen; our own (hint_area_iw4x32) sits under the values, clear of the back button and the renderer line.
#undef PC_OPTIONS_HINT_RECT
#define PC_OPTIONS_HINT_RECT						-4000 -120 206 200

#define MENU_NAME									"iw4x32_graphics"
#define MENU_TITLE									"IW4X-32 GRAPHICS"

#undef CHOICE_GROUP
#define CHOICE_GROUP								MENU_NAME

#define CLOSE_MENUS \
	close "controls_multi"; \
	close "main_controls"; \
	close "main_options"; \
	close "options_control_defaults"; \
	close "options_graphics"; \
	close "options_graphics_defaults"; \
	close "options_graphics_texture"; \
	close "options_multi"; \
	close "options_voice"; \
	close "pc_options_actions"; \
	close "pc_options_advanced_video"; \
	close "pc_options_audio"; \
	close "pc_options_controls"; \
	close "pc_options_game"; \
	close "pc_options_look"; \
	close "pc_options_movement"; \
	close "pc_options_multi"; \
	close "pc_options_video"; \
	close "pc_options_voice";

#define ON_MENU_OPEN \
	CLOSE_MENUS \
	PC_OPTIONS_ROW_RESTORE \
	setLocalVarString								ui_hint_text "@NULL_EMPTY"; \
	setLocalVarBool									ui_hint_display 1;

#define ON_MENU_ESC \
	close self; \
	open "main_options"; \
	setLocalVarString								ui_hint_text "@NULL_EMPTY";

#define NEEDS_VULKAN								when(dvarString("r_backend") != "vulkan")
#define NEEDS_APPLY									setLocalVarBool "ui_showApply" (1);
#define NEEDS_RESTART								setLocalVarBool "ui_iw4x32Restart" (1);

{
	menuDef
	{
		name										MENU_NAME
		rect										0 0 640 480
		foreColor									CHOICE_TEXTCOLOR
		focusColor									CHOICE_TEXTCOLOR
		blurWorld									7

		MENU_ON_OPEN(ON_MENU_OPEN)
		MENU_ON_ESC(ON_MENU_ESC)

		#define BACKGROUND_PC_OPTIONS
		#define BACKGROUND_IW4
		#define SIDEBAR_RIGHT
		#include "ui_mp/bg.inc"

		#include "ui_mp/leftside_options.inc"

		itemDef
		{
			name									"hint_area_iw4x32"
			rect									224 374 300 80 HORIZONTAL_ALIGN_LEFT VERTICAL_ALIGN_TOP
			foreColor								CHOICE_TEXTCOLOR
			textScale								CHOICE_TEXTSIZE
			decoration
			autoWrapped
			visible									when(localVarBool(ui_hint_display))
			exp										text(localVarString(ui_hint_text))
		}

		PC_OPTIONS_SECTION_TITLE(MENU_TITLE)

		PC_OPTIONS_STRLIST_RAW(0, "Renderer", "r_backend", {"Direct3D 9 (original)" "d3d9" "Vulkan (IW4x-32)" "vulkan"}, NEEDS_RESTART, "The graphics upgrades below need Vulkan; Direct3D 9 is the original look. Apply now restarts the game.", when(0), 1)
		PC_OPTIONS_FLOATLIST_RAW(1, "Anti-aliasing", "r_aa", {"Off" 0 "SMAA" 1}, ;, "Smooths jagged edges, the HUD stays sharp.", NEEDS_VULKAN, 1)
		PC_OPTIONS_FLOATLIST_RAW(2, "Textures", "r_texturePack", {"Original" 0 "HD" 1 "Ultra" 2}, NEEDS_RESTART, "Sharper ground, grass, walls, wood, concrete and metal on every stock map. Ultra adds the 4096-pixel Rust pictures: it wants about 6 GB of video memory, and a card with less than 6 GB runs out of memory or crawls.", NEEDS_VULKAN, 1)
		PC_OPTIONS_FLOATLIST_RAW(3, "Detail", "r_detailQuality", {"Original" 0 "High" 1 "Ultra" 2}, ;, "Sharper floors and walls at an angle, and grass, props and players keep their full shape further away.", NEEDS_VULKAN, 1)
		PC_OPTIONS_FLOATLIST_RAW(4, "Sun shadows", "r_shadowQuality", {"Stock" 0 "High (2048)" 1 "Ultra (4096)" 2 "Ultra + soft (4096)" 3}, NEEDS_APPLY, "Sharper sun shadows from a bigger shadow map. Applies when the renderer restarts.", NEEDS_VULKAN, 1)

		PC_OPTIONS_FLOATLIST_RAW(5, "Moving shadows", "r_movingShadows", {"Off" 0 "On" 1}, ;, "The sun drifts slowly back and forth, and every shadow near you moves with it.", NEEDS_VULKAN, 1)
		PC_OPTIONS_FLOATLIST_RAW(6, "Ray tracing", "r_rtEffects", {"Off" 0 "Shadows" 1 "Shadows + ambient" 3 "Full" 7}, ;, "Full adds reflections. Needs a graphics card with ray tracing; does nothing otherwise. Costs frame rate.", NEEDS_VULKAN, 1)

		PC_OPTIONS_SEPERATOR(6)

		PC_OPTIONS_STRLIST_RAW(7, "Upscaler", "r_upscaler", {"Off" "off" "Bilinear" "bilinear" "FSR 1" "fsr1"}, NEEDS_APPLY, "How the screen is filled when render scale is below 100% - at 100% this does nothing. FSR 2/3, DLSS and XeSS are not built yet.", NEEDS_VULKAN, 1)
		PC_OPTIONS_FLOATLIST_RAW(8, "Render scale", "r_renderScale", {"50%" 0.5 "67%" 0.67 "75%" 0.75 "85%" 0.85 "100%" 1 "125%" 1.25 "150%" 1.5 "200%" 2}, NEEDS_APPLY, "Below 100% renders fewer pixels and upscales; above 100% supersamples.", NEEDS_VULKAN, 1)
		PC_OPTIONS_FLOATLIST_RAW(9, "Sharpening", "r_sharpness", {"Lowest" 2 "Low" 1 "Medium" 0.5 "High" 0.2 "Max" 0}, ;, "How much FSR 1 sharpens the picture it enlarges. Does nothing without FSR 1.", NEEDS_VULKAN, 1)
		PC_OPTIONS_STRLIST_RAW(10, "Frame generation", "r_framegen", {"Off" "off" "MVFG" "mvfg"}, NEEDS_APPLY, "Generated frames between rendered ones.", NEEDS_VULKAN, 1)

		PC_OPTIONS_SEPERATOR(10)

		PC_OPTIONS_FLOATLIST_RAW(11, "HDR", "r_hdr", {"Off" 0 "On" 1}, ;, "Needs an HDR screen and HDR turned on in the system's display settings. Off with frame generation.", NEEDS_VULKAN, 1)
		PC_OPTIONS_FLOATLIST_RAW(12, "HDR white", "r_hdrPaperWhite", {"100 nits" 100 "150 nits" 150 "200 nits" 200 "250 nits" 250 "300 nits" 300 "400 nits" 400}, ;, "How bright the HUD and plain white are.", NEEDS_VULKAN, 1)
		PC_OPTIONS_FLOATLIST_RAW(13, "HDR peak", "r_hdrPeak", {"400 nits" 400 "600 nits" 600 "800 nits" 800 "1000 nits" 1000 "1500 nits" 1500 "2000 nits" 2000 "4000 nits" 4000}, ;, "The brightest your screen goes. Its box or manual says.", NEEDS_VULKAN, 1)

		PC_OPTIONS_SEPERATOR(13)

		PC_OPTIONS_FLOATLIST_RAW(14, "Gore", "cg_goreLevel", {"Off" 0 "Wounds" 1 "Wounds + dismemberment" 2}, ;, "Wounds on dead players; at full, explosions also take limbs off.", when(0), 1)
		PC_OPTIONS_DVARYESNO_RAW(15, "@MENU_SHOW_BLOOD", "cg_blood", ;, "Blood off also turns gore off.", when(0), 1)
		PC_OPTIONS_FLOATLIST_RAW(16, "Photo mode", "iw4x32_photoMode", {"Off" 0 "On" 1}, ;, "Theater photo mode: pause a demo playback, fly the camera, change FOV, time and HUD, and save pictures. Keyboard or gamepad.", when(0), 1)
		PC_OPTIONS_DVARYESNO_RAW(17, "Match summary", "cg_matchSummary", ;, "Keeps a summary of your own numbers after each match on this computer only. Nothing is sent anywhere. Delete it with the command iw4x32_deleteMatchSummary.", when(0), 1)

		PC_OPTIONS_BUTTON_RIGHT_RAW(18, "buttonIw4x32Apply", "Apply now", setLocalVarBool "ui_showApply" (0); setLocalVarBool "ui_iw4x32Restart" (0); uiScript iw4x32ApplyGraphics;, "Makes the changes above take effect. A new renderer restarts the whole game.", when(0), when(localVarBool("ui_showApply") || localVarBool("ui_iw4x32Restart")))

		PC_OPTIONS_BUTTON_BACK(ON_MENU_ESC)
	}
}
)IW4X32MENU";

    // Converts a file path to a normalized string by converting it to lowercase and replacing backslashes with
    // forward slashes.
    std::string Normalized(const std::string& file)
    {
      std::string n = Utils::String::ToLower(file);
      std::replace(n.begin(), n.end(), '\\', '/');
      return n;
    }

    // Replace the one `from` in `text` with `to`; false (and text untouched) when `from` is not there
    // exactly once - IW4x changed the file, and a guess would break every options page.
    bool ReplaceOnce(std::string& text, const std::string& from, const std::string& to)
    {
      const auto at = text.find(from);
      if (at == std::string::npos || text.find(from, at + from.size()) != std::string::npos)
      {
        return false;
      }
      text.replace(at, from.size(), to);
      return true;
    }

    // IW4x's options list with our button added after Gamepad (row 6), the reset button moved down one,
    // and our page closed with the others when a left button is clicked.
    std::optional<std::string> PatchOptionsList(std::string text)
    {
      const std::string nl = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
      std::string out = text;
      const bool ok =
          ReplaceOnce(out, "close \"pc_options_voice\";",
                      "close \"iw4x32_graphics\"; \\" + nl + "\tclose \"pc_options_voice\";") &&
          ReplaceOnce(out, "MENU_CHOICE_HORIZONTAL_LINE(6)",
                      "PC_OPTIONS_BUTTON(6, \"buttonIw4x32Graphics\", \"IW4X-32 GRAPHICS\", "
                      "PC_OPTIONS_BUTTON_LEFT_ACTION(open \"iw4x32_graphics\";))" + nl + nl +
                      "\t\tMENU_CHOICE_HORIZONTAL_LINE(7)") &&
          ReplaceOnce(out, "PC_OPTIONS_BUTTON_RAW(6, \"buttonDefaults\"", "PC_OPTIONS_BUTTON_RAW(7, \"buttonDefaults\"");

      if (!ok)
      {
        Logger::Print("IW4X32_GFX_MENU;options_list=unpatched (IW4x's leftside_options.inc changed) - "
                      "open the page with: openmenu iw4x32_graphics\n");
        return text;
      }

      return out;
    }

    // Retrieves a pointer to a game variable given its name.
    const Game::dvar_t* Find(const char* name)
    {
      return Game::Dvar_FindVar(name);
    }
  }

  // Returns the static string constant used as the page text for the graphics menu.
  const char* IW4x32GraphicsMenu::PageText()
  {
    return PAGE;
  }

  // Filters a menu file name, returning a specific value if the file matches certain known names.
  std::optional<std::string> IW4x32GraphicsMenu::FilterMenuFile(const std::string& file, std::optional<std::string> text)
  {
    if (Dedicated::IsEnabled())
    {
      return text;
    }

    const auto name = Normalized(file);

    if (name == MENU_FILE)
    {
      // A file on disk wins (a player or a mod can replace the page); otherwise the DLL's own.
      return text ? text : std::optional<std::string>(PAGE);
    }

    if (name == "ui_mp/leftside_options.inc" && text)
    {
      return PatchOptionsList(std::move(*text));
    }

    return text;
  }

  // Constructs a string summarizing the module's settings by appending key-value pairs for each defined setting.
  std::string IW4x32GraphicsMenu::Summary()
  {
    std::string line = "IW4X32_GFX";
    for (const auto& s : SETTINGS)
    {
      if (const auto* dvar = Find(s.dvar))
      {
        line += std::format(";{}={}", s.key, Game::Dvar_DisplayableValue(dvar));
      }
    }
    return line;
  }

  namespace
  {
    // r_detailQuality: one choice for the game's own settings that a 2009 default keeps low. Textures are at
    // full size already (r_picmip 0); what is low is how they are filtered at an angle (4x) and how early models
    // swap to a simpler shape. The bias is a distance in inches and only goes down: lower = later swap.
    struct DetailLevel
    {
      int anisotropy; // r_texFilterAnisoMin, so that every texture gets it; the game's default is 1
      int mipMode;    // r_texFilterMipMode: 0 = as each texture asks, 1 = always blend between sizes
      float lodBias;  // r_lodBiasRigid (grass, props) and r_lodBiasSkinned (players)
    };

    constexpr DetailLevel DETAIL[] = {{1, 0, 0.0f}, {16, 1, -300.0f}, {16, 1, -1000.0f}};

    // Hands the chosen level to the game when it changes. "Original" at start-up touches nothing, so a player's
    // own config stays as it is.
    void ApplyDetail()
    {
      static int applied = -1;
      const auto* choice = Game::Dvar_FindVar("r_detailQuality");
      if (!choice) return;

      // The game writes these settings to its config, so a start on Direct3D 9 after one on Vulkan finds the
      // upgraded values there and has to put the original ones back.
      const int chosen = std::clamp(choice->current.integer, 0, static_cast<int>(std::size(DETAIL)) - 1);
      const int level = IW4x32Vk::Vulkan() ? chosen : 0;
      if (applied < 0 && chosen == 0) applied = 0;
      if (level == applied) return;

      for (const char* name : {"r_texFilterAnisoMin", "r_texFilterAnisoMax", "r_texFilterMipMode", "r_lodBiasRigid", "r_lodBiasSkinned"})
        if (!Game::Dvar_FindVar(name)) return; // the renderer has not registered them yet, next pass

      applied = level;
      const auto& d = DETAIL[level];
      Dvar::Var("r_texFilterAnisoMin").set(d.anisotropy);
      const int most = Game::Dvar_FindVar("r_texFilterAnisoMax")->reset.integer; // the game's own
      Dvar::Var("r_texFilterAnisoMax").set(level ? 16 : most);
      Dvar::Var("r_texFilterMipMode").setRaw(d.mipMode);
      Dvar::Var("r_lodBiasRigid").set(d.lodBias);
      Dvar::Var("r_lodBiasSkinned").set(d.lodBias);
    }
  }

  // Archives settings variables and prints status messages periodically for testing and logging purposes.
  void IW4x32GraphicsMenu::Frame()
  {
    // "Original" filters the ground at an angle as in 2009, which smears it, HD textures or not. The first start with
    // Vulkan turns that up to High - once, and only from the untouched 0: what the player picks later stays.
    if (static bool asked = false; !asked && IW4x32Vk::Vulkan())
    {
      asked = true;
      Dvar::Var lifted("r_vkDetailLifted");
      if (Dvar::Var detail("r_detailQuality"); !lifted.get<bool>() && !std::strstr(GetCommandLineA(), "r_detailQuality"))
      {
        lifted.set(true);
        if (detail.get<int>() == 0)
        {
          detail.set(1);
          Logger::Print("IW4X32_GFX;detail Original -> High (Options > IW4X-32 GRAPHICS changes it)\n");
        }
      }
    }

    ApplyDetail();

    // Archive what the page sets, once each dvar exists (the renderer's are registered at dvar init,
    // the upscaler's again when the client game comes up - asking every pass covers both).
    for (const auto& s : SETTINGS)
    {
      if (!s.addArchive)
      {
        continue;
      }
      if (auto* dvar = Game::Dvar_FindVar(s.dvar); dvar && !(dvar->flags & Game::DVAR_ARCHIVE))
      {
        dvar->flags |= Game::DVAR_ARCHIVE;
      }
    }

    // The summary on start and after every change, wherever the change came from (the page, the
    // console, a config) - a test reads the page's effect off this line. Plus the page line naming
    // what this build's page controls (the row check_graphics_menu.py reads).
    // Both repeat on a 30 s beat - the same cure vkwin_frame.c's heartbeat applies for the same
    // reason (its words): the live test harness judges the client console from its last 400 KB, and
    // the Vulkan renderer's own start-up log can run to ~750 KB while a map loads - measured
    // 2026-12-20 (t1797728594), that pushed the first-second prints 11 KB out of the window and a
    // good run read as "no line matches" for lines that printed. A line nobody can read is a line
    // that did not print. Two lines every 30 s, beside the renderer's own heartbeat of one a
    // second, stay quiet for the player.
    static int beat = -1;
    ++beat;
    const bool beatLine = beat % 60 == 0; // this runs on the scheduler's 500 ms loop

    if (beatLine)
    {
      Logger::Print("IW4X32_GFX_MENU;page={};{}\n", MENU_NAME, SETTINGS_ROW);
    }

    static std::string last;
    auto now = Summary();
    if (now != "IW4X32_GFX" && (now != last || beatLine))
    {
      last = std::move(now);
      Logger::Print("{}\n", last);
    }
  }

  // Adds a menu filter and registers functions to apply graphics settings, restarting the game if necessary.
  IW4x32GraphicsMenu::IW4x32GraphicsMenu()
  {
    if (Dedicated::IsEnabled())
    {
      return; // no UI on a dedicated server
    }

    Menus::AddMenuFileFilter([](const std::string& file, std::optional<std::string> text)
    {
      return IW4x32GraphicsMenu::FilterMenuFile(file, std::move(text));
    });
    Menus::Add(MENU_FILE);
    Events::OnDvarInit([]
    {
      Dvar::Register<int>("r_detailQuality", 0, 0, 2, Game::DVAR_ARCHIVE,
                          "Texture filtering and model detail distance (0: the game's own, 1: high, 2: ultra)");
      Dvar::Register<bool>("r_vkDetailLifted", false, Game::DVAR_ARCHIVE, "The first Vulkan start raised r_detailQuality to High");
    });

    // "Apply now": a different renderer needs a new start of the game, the rest a renderer restart.
    const auto apply = []
    {
      if (IW4x32Vk::RestartNeeded() || HdTextures::RestartNeeded())
      {
        std::vector<std::pair<std::string, std::string>> settings;
        for (const auto& s : SETTINGS)
        {
          const auto* dvar = Find(s.dvar);
          const std::string value = dvar ? Game::Dvar_DisplayableValue(dvar) : "";
          if (!value.empty() && value.find_first_of(" \"+") == std::string::npos)
            settings.emplace_back(s.dvar, value);
        }
        IW4x32Vk::Restart(settings);
      }
      else
        Command::Execute("vid_restart", false);
    };
    UIScript::Add("iw4x32ApplyGraphics", [apply](const UIScript::Token&, const Game::uiInfo_s*) { apply(); });
    Command::Add("iw4x32_applyGraphics", [apply] { apply(); });
    Scheduler::Loop(Frame, Scheduler::Pipeline::MAIN, 500ms);
  }
}
