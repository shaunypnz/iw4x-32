#pragma once

// IW4x-32: the loaded map for the ray-traced lighting (r_rtEffects): its surfaces, its static models,
// the textures with holes in them and its reflection probes, handed to backend/vk_rtx.c once a map.
namespace Components::IW4x32Rays
{
  // Called on the main thread, a few times a second. `effects` is r_rtEffects' bits, 0 without Vulkan.
  void Frame(int effects, bool inMatch);
}
