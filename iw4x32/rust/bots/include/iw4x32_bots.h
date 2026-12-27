// IW4x-32 native bot brain - the C ABI of iw4x32/rust/bots (src/ffi.rs, src/lib.rs). Keep both sides in step:
// the sizes are asserted here and in the crate's tests.
#pragma once
#include <cstdint>

namespace iw4x32_bots
{
  constexpr int MAX_ENEMIES = 32;

  struct BotEnemy { float head[3]; std::int32_t client; std::int32_t reserved; };
  struct BotView
  {
    std::int32_t client, team, health, server_time;
    float origin[3], eye[3], view_angles[3];
    std::int32_t clip, stock, enemy_count;
    BotEnemy enemies[MAX_ENEMIES];
  };
  struct BotCmd { std::uint32_t buttons; std::int8_t forward, right; std::uint8_t pad[2]; float angles[3]; };

  static_assert(sizeof(BotEnemy) == 20);
  static_assert(sizeof(BotView) == 64 + MAX_ENEMIES * 20);
  static_assert(sizeof(BotCmd) == 20);

  using TraceFn = int (*)(const float* start, const float* end, int pass_client);
}

extern "C"
{
  void iw4x32_bots_set_trace(iw4x32_bots::TraceFn f);
  int iw4x32_bots_load_map(const char* path);
  int iw4x32_bots_load_map_embedded(const char* map);   // the CSVs packed into the DLL by the crate's build.rs
  void iw4x32_bots_reset();
  void iw4x32_bots_frame(unsigned frame, unsigned bot_count);
  int iw4x32_bots_think(const iw4x32_bots::BotView* view, iw4x32_bots::BotCmd* out);
  int iw4x32_bots_stats(unsigned long long* out, int n);   // n >= 7: thinks, heavy, routes, failed, traces, K, us/think
}
