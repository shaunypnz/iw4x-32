#pragma once

// IW4x-32 massive mode phase 1 (task 1014): bot_native 1 hands every test client's per-frame usercmd to the
// Rust bot brain (iw4x32/rust/bots, linked into iw4x.dll by build_iw4x_fork.sh). Server-side only: nothing a
// client can tell changes. bot_native 0 (the default) costs one dvar read per bot per frame.

namespace Components
{
  class IW4x32NativeBots : public Component
  {
  public:
    IW4x32NativeBots();

    // Bots::BotAiAction asks this first. true = the native brain built and ran this bot's usercmd.
    static bool Think(Game::client_s* cl);

  private:
    static const Game::dvar_t* bot_native;
    static void NewFrame();
    static void LoadMap(const std::string& map);
  };
}
