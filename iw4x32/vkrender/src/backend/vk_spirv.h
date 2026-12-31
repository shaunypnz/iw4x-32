#ifndef IW4X32_VK_SPIRV_H
#define IW4X32_VK_SPIRV_H
// IW4x-32: vk_spirv - one D3D9 shader program (vs_3_0 / ps_3_0 token stream) -> one SPIR-V 1.0 module
// (phase 5.1c). Pure translation: no Vulkan call, no global state, so the whole front end's byte code
// can be pushed through it on any host and every module checked by spirv-val
// (tests/test_vk_spirv.c, against the programs the game's own fastfiles carry).
//
// The interface the modules agree on with the pipeline layer (src/backend/vk_draw.c):
//
//   set 0 binding 0          VS float constants: a uniform block of vec4 c[256]
//   set 0 binding 1          PS float constants: the same block type
//   set 0 binding 2 + N      PS sampler sN (N 0..15), a combined image sampler
//   set 0 binding 18 + N     VS sampler sN (N 0..3), the vertex texture fetch samplers
//   location of a semantic   vk_spirv_location(): VS inputs, VS outputs and PS inputs all ask the
//                            same table, which is what makes a VS output meet its PS input
//   oPos                     BuiltIn Position (the y flip / half-pixel offset are the viewport's)
//   oC0..oC3                 fragment outputs 0..3, oDepth BuiltIn FragDepth
//   alpha test               a PS that writes oC0 compares oC0.a against specialization constants
//                            0 (D3DCMPFUNC, 8 = always) and 1 (the reference, 0..1): D3D9's
//                            D3DRS_ALPHATEST* is fixed function, Vulkan has none
//
// What it refuses, by name: relative addressing (a0 / aL), predication, `loop` (`rep` is fine), subroutines,
// boolean/integer branches, the PS 1.x opcodes and modifiers, and any register file it does not
// connect. A refused program never yields words.
//

#include "../win32.h"

#define VK_SPIRV_VS 0u
#define VK_SPIRV_PS 1u

#define VK_SPIRV_BIND_VS_CONST 0u
#define VK_SPIRV_BIND_PS_CONST 1u
#define VK_SPIRV_BIND_PS_SAMPLER 2u
#define VK_SPIRV_PS_SAMPLERS 16u
#define VK_SPIRV_BIND_VS_SAMPLER 18u
#define VK_SPIRV_VS_SAMPLERS 4u
#define VK_SPIRV_BINDINGS 22u
#define VK_SPIRV_CONSTS 256u

#define VK_SPIRV_SPEC_ALPHA_FUNC 0u
#define VK_SPIRV_SPEC_ALPHA_REF 1u

// What a translated program declares - the numbers a pipeline has to agree with.
struct vk_spirv_info
{
  u32 sm;              // major * 10 + minor
  u32 inputMask;       // v registers declared
  u32 inSem[16];       // their (usage << 8 | index)
  u32 samplerMask;     // s registers declared
  u32 samplerDim[16];  // D3DSAMPLER_TEXTURE_TYPE per sampler (2 = 2D, 3 = cube, 4 = volume)
  u32 colorOut;        // oC0..oC3 written, as a mask
  u32 writesDepth;
  u32 kills;           // texkill: it may discard
  u32 outMask;         // VS o registers declared
  u32 outSem[16];
  u32 instructions;    // instructions translated
  u32 usesConsts;      // 1 = it reads the uniform block
  u32 constCount;      // IW4x-32: the highest register it reads there, + 1
  u32 badOpcode;       // the opcode a refusal names (0xFFFFFFFF = none)
};

// Translate `words` tokens (version token first). On success *spv is malloc'ed (the caller frees
// it) and 1 is returned; on refusal 0 and `why` says why. `info` may be NULL.
int vk_spirv_translate(u32 stage, const u32* code, u32 words, u32** spv, u32* spvWords,
                       struct vk_spirv_info* info, char* why, size_t whySize);
// IW4x-32: the same program with the samplers of `shadowMask` reading depth textures: D3D9 compares
// there (the shadow maps), so the module does too and wants a compare sampler on those bindings.
// `rt` (NULL = none): the samplers whose light is traced instead of read (vk_rtx.c); such a module needs
// a device with ray queries, and descriptor set 1.
struct vk_spirv_rt
{
  u32 sun;     // the sun's shadow map (only where shadowMask has the bit too)
  u32 ambient; // the baked ambient light: secondary lightmap, model lighting volume
  u32 reflect; // the reflection cube
  int history; // the answer the last frames settled on goes in
  int stores;  // and this one goes back: a draw that writes depth and discards nothing
};
// What a game shader's own constant table names, by register: -1 where it names no such constant.
struct vk_spirv_roles
{
  struct vk_spirv_rt rt;
  int sunDir;             // PS: lightPosition, the direction to the sun
  int viewProj, world;    // VS: viewProjectionMatrix, worldMatrix (four registers each)
  char matrix[48];        // VS: the last other matrix it names, and where
};
void vk_spirv_roles(const u32* code, u32 words, struct vk_spirv_roles* out);
int vk_spirv_translate_shadow(u32 stage, const u32* code, u32 words, u32 shadowMask,
                              const struct vk_spirv_rt* rt, u32** spv, u32* spvWords,
                              struct vk_spirv_info* info, char* why, size_t whySize);

// The location of a (usage, index) semantic (D3DDECLUSAGE numbering), or -1 when it has none.
int vk_spirv_location(u32 usage, u32 index);

// The opcode's name as d3d9types.h spells it ("an unknown opcode" otherwise).
const char* vk_spirv_op_name(u32 opcode);

#endif // IW4X32_VK_SPIRV_H
