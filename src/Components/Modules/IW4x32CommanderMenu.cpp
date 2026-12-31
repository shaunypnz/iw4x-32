#include <STDInclude.hpp>

#include "IW4x32CommanderMenu.hpp"
#include "Command.hpp"
#include "CommanderHost.hpp" // IW4x-32: the Host page's buttons drive the host
#include "Dedicated.hpp"
#include "Events.hpp"
#include "Logger.hpp"
#include "Menus.hpp"
#include "Scheduler.hpp"

namespace Components
{
  const char* const IW4x32CommanderMenu::MENU_FILE = "ui_mp/iw4x32_commander.menu";
  const char* const IW4x32CommanderMenu::MENU_NAME = "iw4x32_commander";

  namespace
  {
    // Whether the UI has initialized at least once (see RegisteredLine and the constructor).
    bool UIReady = false;

    // Names the page's buttons by; RegisteredLine matches them against the compiled menu.
    constexpr const char* MENU_NAME = "iw4x32_commander";

    // The page. Built from IW4x's own menu macros (ui_mp/main.inc, the same file the stock
    // changelog page uses), so it looks and behaves like IW4x's own pages: a title, the three
    // buttons, and the stock back button. Each button execs the "commander" console command -
    // in this phase the command says what is not built yet; the phases after this one put the
    // IW4x-Commander actions behind it (host a local server, manage one over RCON, join).
    constexpr const char* PAGE = R"IW4X32CMD(#include "ui/menudef.h"
#include "ui_mp/main.inc"

#define MENU_NAME													"iw4x32_commander"

#define ITEM_COMMANDER_TITLE \
	itemDef \
	{ \
		name														"commander_title" \
		rect														-160 16 320 26 HORIZONTAL_ALIGN_CENTER VERTICAL_ALIGN_TOP \
		foreColor													CHOICE_TEXTCOLOR \
		textFont													9 \
		textScale													0.45 \
		textAlign													ITEM_ALIGN_CENTER \
		decoration													\
		text														"IW4X-32 COMMANDER" \
		visible														1 \
	}

#define ITEM_COMMANDER_BUTTON(posArg, nameArg, textArg, actionArg) \
	itemDef \
	{ \
		name														nameArg \
		style														WINDOW_STYLE_FILLED \
		rect														-140 (64 + (posArg) * 32) 280 24 HORIZONTAL_ALIGN_CENTER VERTICAL_ALIGN_TOP \
		group														"mw2_button" \
		foreColor													CHOICE_TEXTCOLOR \
		disableColor												MENU_BUTTON_TEXTCOLOR_DISABLED \
		background													HIGHLIGHT_SHADER_ART \
		type														ITEM_TYPE_BUTTON \
		textFont													UI_FONT_SMALL \
		textAlign													ITEM_ALIGN_CENTER \
		textScale													CHOICE_TEXTSIZE \
		text														textArg \
		visible														1 \
		mouseEnter \
		{ \
			play													CHOICE_FOCUS_SOUND; \
		} \
		onFocus \
		{ \
			setItemColor											self backColor 0 0 0 1; \
		} \
		leaveFocus \
		{ \
			setItemColor											self backColor 0 0 0 0; \
		} \
		action \
		{ \
			play													CHOICE_CLICK_SOUND; \
			actionArg \
		} \
	}

{
	menuDef
	{
		name														MENU_NAME
		rect														0 0 640 480
		foreColor													CHOICE_TEXTCOLOR
		focusColor													CHOICE_TEXTCOLOR

		MENU_ON_ESC(close self;)

		#define BACKGROUND_IW4
		#include "ui_mp/bg.inc"

		ITEM_COMMANDER_TITLE

		ITEM_COMMANDER_BUTTON(0, "commander_host", "Host", exec "commander host";)
		ITEM_COMMANDER_BUTTON(1, "commander_manage", "Manage", exec "commander manage";)
		ITEM_COMMANDER_BUTTON(2, "commander_join", "Join", exec "commander join";)

		ITEM_BUTTON_BACK(close self;)
	}
}
)IW4X32CMD";

    // Greyed out and "coming soon" (owner, 2026-12-28): the game's own disabled button, as Create a Class has while
    // it is locked. Manage and Join are not built yet; the page itself stays reachable with openmenu for the tests.
    // The button our main-menu patch adds, and the rows it shifts: changelog 10, COMMANDER 11,
    // website 11 -> 12, separator 12 -> 13, quit 12 -> 13.
    constexpr const char* COMMANDER_ROW =
        "MENU_CHOICE_DBUTTON_VIS(11, button_11, \"COMMANDER - COMING SOON\", "
        "\"Host, manage and join servers from here. Coming soon.\", 1)";

    // Converts a file path to a lowercase string and replaces backslashes with forward slashes for normalization.
    std::string Normalized(const std::string& file)
    {
      std::string n = Utils::String::ToLower(file);
      std::replace(n.begin(), n.end(), '\\', '/');
      return n;
    }

    // Replace the one `from` in `text` with `to`; false (and text untouched) when `from` is not there
    // exactly once - IW4x changed the file, and a guess would break the main menu.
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

    // IW4x's main menu with our row added after changelog, the website/separator/quit rows moved
    // down one, and our page closed with the others.
    std::optional<std::string> PatchMainMenu(std::string text)
    {
      const std::string nl = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
      std::string out = text;
      const bool ok =
          ReplaceOnce(out, "(11, button_11, \"@MENU_VISIT_WEBSITE_CAPS\"", "(12, button_12, \"@MENU_VISIT_WEBSITE_CAPS\"") &&
          ReplaceOnce(out, "(12, button_12, \"@MENU_QUIT_CAPS\"", "(13, button_13, \"@MENU_QUIT_CAPS\"") &&
          ReplaceOnce(out, "MENU_CHOICE_HORIZONTAL_LINE_VIS(12, 1)", "MENU_CHOICE_HORIZONTAL_LINE_VIS(13, 1)") &&
          ReplaceOnce(out, "MENU_CHOICE_BUTTON_VIS(10, button_10, \"@MENU_CHANGELOG_CAPS\", open changelog;, \"@NULL_EMPTY\", 1)",
                      "MENU_CHOICE_BUTTON_VIS(10, button_10, \"@MENU_CHANGELOG_CAPS\", open changelog;, \"@NULL_EMPTY\", 1)" + nl +
                      "\t\t" + COMMANDER_ROW);

      if (!ok)
      {
        Logger::Print("IW4X32_COMMANDER;main_menu=unpatched (IW4x's main_text.menu changed) - "
                      "open the page with: openmenu iw4x32_commander\n");
        return text;
      }

      return out;
    }

    // Which of the page's three items this is ("" when it is one of the others: the title, the
    // back button, the background).
    const char* CommanderItemText(const Game::itemDef_s* item)
    {
      static const struct
      {
        const char* name;
        const char* text;
      } ITEMS[] = {
          {"commander_host", "Host"},
          {"commander_manage", "Manage"},
          {"commander_join", "Join"},
      };

      // The page's background items (ui_mp/bg.inc's BACKGROUND_IMAGE and the cloud overlays)
      // carry no name, so window.name is NULL there - the client of t1797931446 died in the
      // strcmp on the first one. An unnamed item is never one of ours.
      if (item->window.name == nullptr)
      {
        return "";
      }

      for (const auto& entry : ITEMS)
      {
        if (std::strcmp(entry.name, item->window.name) == 0)
        {
          return entry.text;
        }
      }

      return "";
    }

    // The one line the live test reads: our menu is in the UI and carries all three items.
    // Returns nullopt until it is - a menu that did not load has no line to print.
    std::optional<std::string> RegisteredLine()
    {
      // Before the first UI init the menu list is not the UI's yet (and mid-MemSet it is
      // zeroes); Menus fills it on its own AfterUIInit handler, which runs before ours.
      if (!UIReady)
      {
        return std::nullopt;
      }

      const Game::menuDef_t* menu = Game::Menus_FindByName(Game::uiContext, MENU_NAME);

      if (menu == nullptr)
      {
        return std::nullopt;
      }

      std::string items;

      for (int i = 0; i < menu->itemCount; ++i)
      {
        const Game::itemDef_s* item = menu->items[i];

        if (item == nullptr)
        {
          continue;
        }

        const char* text = CommanderItemText(item);

        if (*text == '\0')
        {
          continue;
        }

        if (!items.empty())
        {
          items += ",";
        }

        items += text;
      }

      if (items != "Host,Manage,Join")
      {
        return std::nullopt;
      }

      return "IW4X32_COMMANDER;menu=loaded;items=" + items;
    }

    // Executes commands like host, stop, restart, address, or manage for the IW4x-32 server.
    void Commander(const Command::Params* params)
    {
      std::string what;

      if (params->size() >= 2)
      {
        what = params->get(1);
      }

      // IW4x-32: the Host page's control verbs. host starts a stock-joinable server (the Host
      // button's one click: 18 slots, mp_rust - commander_host takes the full fields); stop
      // and restart drive the tracked host; address prints where it lives.
      if (what == "host")
      {
        CommanderHost::Config config;
        config.slots = 18; // the rung a stock client may join (the compatibility rule)
        config.port = 28960;
        config.name = "IW4x-32 host";
        config.maps = {"mp_rust"};

        std::string why;
        CommanderHost::Start(config, why);
        return;
      }

      if (what == "stop" || what == "restart")
      {
        std::string why;
        const bool ok = what == "stop" ? CommanderHost::Stop(why) : CommanderHost::Restart(why);

        if (!ok)
        {
          Logger::Print("IW4x-32: commander {} refused - {}.\n", what, why);
        }

        return;
      }

      if (what == "address")
      {
        const auto address = CommanderHost::HostAddress();

        if (address.empty())
        {
          Logger::Print("IW4x-32: no hosted server is running.\n");
        }
        else
        {
          Logger::Print("IW4x-32: hosted server is at {}.\n", address);
        }

        return;
      }

      if (what == "manage" || what == "join")
      {
        Logger::Print("IW4x-32: commander {} is not built yet - the page is loaded; its buttons come with the phases that follow.\n", what);
        return;
      }

      Logger::Print("commander [host|stop|restart|address|manage|join] - the IW4x-32 Commander page (openmenu {})\n", IW4x32CommanderMenu::MENU_NAME);
    }
  }

  // Returns the static string constant used as the page text for the commander menu.
  const char* IW4x32CommanderMenu::PageText()
  {
    return PAGE;
  }

  // Filters a menu file name, returning a specific string if the file matches certain criteria or if a text option
  // is provided.
  std::optional<std::string> IW4x32CommanderMenu::FilterMenuFile(const std::string& file, std::optional<std::string> text)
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

    if (name == "ui_mp/main_text.menu" && text)
    {
      return PatchMainMenu(std::move(*text));
    }

    return text;
  }

  // Prints the menu's registered line now and then, so the log's tail always holds it.
  void IW4x32CommanderMenu::Frame()
  {
    // The page line on registration and after that every 5 s - the same cure
    // IW4x32GraphicsMenu::Frame and vkwin_frame.c's heartbeat apply for the same reason (their
    // words): the live test harness judges the client console from its last 400 KB, and the
    // Vulkan renderer's start-up log runs past that while a map loads, so a line printed once in
    // the first seconds can leave the window a good run is read against. A line nobody can read
    // is a line that did not print. 5 s (not GraphicsMenu's 30) because this is the ONE line a
    // CHECK matches and a loading screen can write more than 400 KB in 30 s.
    static int beat = -1;
    ++beat;

    const auto line = RegisteredLine();

    if (!line)
    {
      return;
    }

    static std::string printed;

    if (printed != *line || beat % 10 == 0) // this loop runs every 500 ms
    {
      printed = *line;
      Logger::Print("{}\n", *line);
    }
  }

  // Sets up the menu filter, adds the menu, registers a UI initialization event, adds a command, and schedules a
  // recurring loop.
  IW4x32CommanderMenu::IW4x32CommanderMenu()
  {
    if (Dedicated::IsEnabled())
    {
      return; // no UI on a dedicated server
    }

    Menus::AddMenuFileFilter([](const std::string& file, std::optional<std::string> text)
    {
      return IW4x32CommanderMenu::FilterMenuFile(file, std::move(text));
    });
    Menus::Add(MENU_FILE);

    // Registered after Menus (Loader), so this runs after its menu reload - the page is in
    // the UI by the time we look.
    Events::AfterUIInit([]
    {
      UIReady = true;
    });

    // What the three page buttons exec (see PAGE). Phase 1 answers plainly; the actions follow.
    Command::Add("commander", Commander);

    Scheduler::Loop(Frame, Scheduler::Pipeline::MAIN, 500ms);
  }
}
