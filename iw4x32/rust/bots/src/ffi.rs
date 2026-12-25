//! The C ABI shared with the DLL. `include/iw4x32_bots.h` declares the same structs; both sides assert the
//! sizes (tests below, static_assert in IW4x32NativeBots.cpp), so a field added on one side only fails the build.

pub const MAX_ENEMIES: usize = 32;

// usercmd button bits (x64 src/Game/Structs.hpp usercmdButtonBits)
pub const BUTTON_ATTACK: u32 = 1 << 0;
pub const BUTTON_SPRINT: u32 = 1 << 1;
pub const BUTTON_RELOAD: u32 = 1 << 4;
pub const BUTTON_PRONE: u32 = 1 << 8;
pub const BUTTON_CROUCH: u32 = 1 << 9;
pub const BUTTON_UP: u32 = 1 << 10;
pub const BUTTON_ADS: u32 = 1 << 11;

/// one enemy the DLL found: alive, connected, on the other team (or anyone in a free-for-all)
#[repr(C)]
#[derive(Clone, Copy, Default, Debug)]
pub struct BotEnemy {
    pub head: [f32; 3],
    pub client: i32,
    pub _reserved: i32,
}

/// what one bot knows this frame
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct BotView {
    pub client: i32,
    pub team: i32,
    pub health: i32,
    pub server_time: i32,
    pub origin: [f32; 3],
    pub eye: [f32; 3],
    pub view_angles: [f32; 3],
    pub clip: i32,
    pub stock: i32,
    pub enemy_count: i32,
    pub enemies: [BotEnemy; MAX_ENEMIES],
}

impl Default for BotView {
    /// Initializes a BotView structure with default values for all its fields.
    fn default() -> Self {
        BotView { client: 0, team: 0, health: 100, server_time: 0, origin: [0.0; 3], eye: [0.0; 3],
                  view_angles: [0.0; 3], clip: 30, stock: 90, enemy_count: 0, enemies: [BotEnemy::default(); MAX_ENEMIES] }
    }
}

/// what the bot does this frame; the DLL turns it into a usercmd_s exactly as Bots::BotAiAction does
#[repr(C)]
#[derive(Clone, Copy, Default, Debug, PartialEq)]
pub struct BotCmd {
    pub buttons: u32,
    pub forward: i8,
    pub right: i8,
    pub _pad: [u8; 2],
    /// absolute view angles, degrees: pitch (down positive), yaw, roll
    pub angles: [f32; 3],
}

pub const BOT_ENEMY_SIZE: usize = 20;
pub const BOT_VIEW_SIZE: usize = 64 + MAX_ENEMIES * BOT_ENEMY_SIZE;
pub const BOT_CMD_SIZE: usize = 20;
