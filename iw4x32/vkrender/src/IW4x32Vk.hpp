#pragma once

// IW4x-32: the r_backend switch of our own Vulkan renderer.
//
// The renderer itself is C and lives in iw4x32/vkrender/src (vkrender_vk.c for the Vulkan device,
// vkrender_device.c for the IDirect3D9 and vkrender_hook.c for the import handover); this is the one
// file of it that speaks to the client, and the only line Loader.cpp carries for it. It sits with the
// renderer rather than in src/Components/Modules so that the private tree stays in one piece - the
// iw4x project picks it up by name (see the iw4x32-vkrender project in premake5.lua for why the rest
// of it cannot be compiled there).
namespace Components
{
  class IW4x32Vk : public Component
  {
  public:
    IW4x32Vk();

    // The two answers of r_backend. An enum rather than a bool: `r_backend` typed on its own then
    // prints both, and a backend added later gets a name of its own instead of a third state of a
    // flag that means "ours, or the runtime's".
    static bool Vulkan();

    // IW4x-32: r_backend is not what this start draws with (it was changed since) - only a new start
    // of the game changes that. Restart() makes one: a new game with the same command line and these
    // settings (r_backend among them), which waits for this one to be gone (WaitForPrevious), then this one quits.
    static bool RestartNeeded();
    static void Restart(const std::vector<std::pair<std::string, std::string>>& settings);
    static void WaitForPrevious();

  private:
    // The registration and the import handover, run from Events::OnDvarInit (see the constructor).
    static void Init();

    // image's own IAT slot for module!function, or nullptr. Found by name rather than read out of
    // x64_boundary.json: that file pins one exe by sha256 to prove its own record, and the game on a
    // player's machine is not necessarily that build.
    static void** ImportSlot(HMODULE image, const char* module, const char* function);

    static const char* const BACKENDS[3];
  };
}
