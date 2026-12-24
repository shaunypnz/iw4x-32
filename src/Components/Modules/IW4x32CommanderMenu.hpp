#pragma once

namespace Components
{
  // IW4x-32: the Commander submenu on the main menu - phase 1 (the shell) of IW4x-Commander.
  // The page offers Host, Manage and Join; the actions land with the phases after this one
  // (the epic: host a local server, manage it over RCON, join with one click). Like the
  // graphics page (IW4x32GraphicsMenu) the page text lives in this DLL and is served to the
  // menu loader when no file on disk overrides it, and IW4x's own main menu
  // (ui_mp/main_text.menu) gets one more button that opens it.
  class IW4x32CommanderMenu : public Component
  {
  public:
    IW4x32CommanderMenu();

    // The page's file name and menu name.
    static const char* const MENU_FILE;
    static const char* const MENU_NAME;

    // The menu loader's file reader asks here for every menu and include file it reads
    // (Menus::AddMenuFileFilter). `text` is what the disk or the zone has (nullopt when it has
    // nothing); the answer is what the loader should use: our page when nothing overrides it,
    // the main menu with our button added.
    static std::optional<std::string> FilterMenuFile(const std::string& file, std::optional<std::string> text);

    // The page text as compiled into this DLL.
    static const char* PageText();

  private:
    static void Frame();
  };
}
