#ifndef IW4X32_VK_SHADER_H
#define IW4X32_VK_SHADER_H
// IW4x-32: vk_shader - the front end's D3D9 byte code, kept per program, and its SPIR-V module on the
// loader's own device (phase 5.1c).
//
// The engine hands CreateVertexShader / CreatePixelShader a token stream (vs_3_0 / ps_3_0) and never
// looks at it again; the object it gets back is the only handle it keeps. This file keeps one record
// per DISTINCT program (a menu run creates ~4500 programs and ~2000 of them are distinct), reads it
// once at create time (the opcode census, and whether src/backend/vk_spirv.c translates it - a
// refusal is printed there, with the reason), and makes the VkShaderModule the first time a DRAW asks
// for the program. That first draw is where the run's one line about the program's conversion is
// printed:
//
//     vkdev shader vs|ps <hash> -> spirv ok <words> word(s) module <handle>
//     vkdev shader vs|ps <hash> -> spirv failed <why>
//
// so the gate counts the programs the front end drew with, and a program the front end loads and never
// draws costs a census line, not a driver compile.
//

#include "../win32.h"

#include <vulkan/vulkan.h>

#include "vk_spirv.h"

// The two stages, spelled as the log line spells them (the same numbers as vk_spirv.h).
#define VK_SH_VS VK_SPIRV_VS
#define VK_SH_PS VK_SPIRV_PS

struct vk_shader_prog
{
  u32 stage;      // VK_SH_VS / VK_SH_PS
  u64 hash;       // the byte code's own id, printed in every line about it
  u32 words;      // the token words this record owns (the version token and `end` included)
  u32* code;      // the program's tokens, copied: the create call's buffer is the engine's to free
  u32 sm;         // the shader model * 10 (30 = ps_3_0 / vs_3_0)
  int refused;    // 1 = the translator refused it at create (why says why)
  int converted;  // 1 once the draw-time conversion ran (successfully or not): it runs at most once
  int builtin;    // 1 = a program this layer made itself (the stand-in for a NULL pixel shader)
  char why[160];  // why it was refused / failed, "" when it converted
  struct vk_spirv_info info; // what it declares (inputs, outputs, samplers)
  u32 spvWords;   // the module's size, once converted
  VkShaderModule module; // VK_NULL_HANDLE until converted (or when it failed)
  struct vk_spirv_roles roles; // IW4x-32: what its own constant table calls its registers
  struct { u32 mask, rt; VkShaderModule module; } shadow[16]; // the depth-compare and ray-traced variants
  u32 shadows;
};

// Record a program a create call handed us. `code` is the engine's token stream, which it may free
// the moment the create call returns - the record keeps its own copy. The SAME byte code handed to a
// second create call comes back as the SAME record. NULL = not a program at all.
struct vk_shader_prog* vk_shader_make(u32 stage, const u32* code);

// The program a draw uses when no pixel shader is bound: an empty ps_3_0 (it writes no colour, which
// is what a depth-only pass of D3D9 with a NULL pixel shader leaves behind), marked builtin in its
// conversion line.
struct vk_shader_prog* vk_shader_null_ps(void);

// The record a create call answered, by the object the engine holds (NULL = not ours / not
// recorded). The device sets this up when it hands a shader object out.
void vk_shader_bind(void* shaderObject, struct vk_shader_prog* p);
struct vk_shader_prog* vk_shader_of(const void* shaderObject);

// The draw-time conversion: SPIR-V words, the VkShaderModule on the resource layer's device, and the
// run's one `-> spirv ok|failed` line. Runs at most once per program; answers the module
// (VK_NULL_HANDLE = failed, p->why says why).
VkShaderModule vk_shader_convert(struct vk_shader_prog* p);
VkShaderModule vk_shader_convert_shadow(struct vk_shader_prog* p, u32 mask, u32 rt); // IW4x-32: see the .c

// The hash of a token stream, the way the record carries it.
u64 vk_shader_hash(u32 stage, const u32* code, u32 tokens);

// Lower-case hex of a hash, the way every line here spells one.
void vk_shader_hex(u64 v, char* out, size_t outSize);

// The stage's short name, as the log line spells it.
const char* vk_shader_stage_name(u32 stage);

// The (usage, index) pair a semantic spells: usage in the high byte, index in the low one.
#define VK_SH_SEM(usage, index) (((usage) << 8) | (index))
#define VK_SH_SEM_USAGE(sem) ((sem) >> 8)
#define VK_SH_SEM_INDEX(sem) ((sem) & 0xFFu)

// The location a semantic has in every module (vk_spirv_location), -1 = none.
int vk_shader_location(u32 sem);

// One line per opcode the front end's programs used (`vkdev d3d9 op <name> 0x<op> calls <n>`), the
// declaration usages and shader models met, then this layer's summary line
// (`vkdev shader census creates .. distinct .. read .. refused .. converted .. failed .. modules ..`).
void vk_shader_report(void);

// The counters a test reads.
u32 vk_shader_programs(void);  // Create*Shader calls answered (repeats included)
u32 vk_shader_distinct(void);
u32 vk_shader_converted(void); // programs whose module was made
u32 vk_shader_failures(void);  // programs whose draw-time conversion failed
u32 vk_shader_refused(void);   // distinct programs the translator refused at create
u32 vk_shader_modules(void);
void vk_shader_reset(void);    // the cache empty again (a test's second case)

#endif // IW4X32_VK_SHADER_H
