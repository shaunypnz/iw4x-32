#pragma once

namespace Components
{
  // IW4x-32: the in-game graphics page (Options -> IW4X-32 GRAPHICS) for the IW4x-32 graphics settings.
  // The page text lives in this DLL and is served to the menu loader when no file on disk overrides it,
  // and the stock options list (IW4x's ui_mp/leftside_options.inc) gets one more button that opens it.
  // Every setting on the page is a plain dvar: `+set NAME VALUE` on the command line and `seta` in the
  // config set the same thing, and the page shows what they set.
  class IW4x32GraphicsMenu : public Component
  {
  public:
    IW4x32GraphicsMenu();

    // The page's file name and menu name.
    static const char* const MENU_FILE;
    static const char* const MENU_NAME;

    // "IW4X32-GFX name ..." - every dvar the page controls, in page order. check_graphics_menu.py reads
    // this row out of the built DLL, so it and the page cannot drift apart unseen.
    static const char* const SETTINGS_ROW;

    // The menu loader's file reader asks here for every menu and include file it reads (Menus.cpp).
    // `text` is what the disk or the zone has (nullopt when it has nothing); the answer is what the
    // loader should use: our page when nothing overrides it, the options list with our button added.
    static std::optional<std::string> FilterMenuFile(const std::string& file, std::optional<std::string> text);

    // The page text as compiled into this DLL.
    static const char* PageText();

  private:
    static void Frame();
    static std::string Summary();
  };
}
