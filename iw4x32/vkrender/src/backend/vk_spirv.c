// IW4x-32: vk_spirv - D3D9 shader byte code (SM 2.0 / 3.0 tokens) -> SPIR-V 1.0 (phase 5.1c).
// See vk_spirv.h for the interface the modules keep with the pipeline layer.
//
// The token layout is d3d9types.h's: opcode [15:0], control [23:16], operand count [27:24] (SM 2+),
// predicated [28]; a register operand's number [10:0], its type split over [30:28] and [12:11],
// relative addressing [13], a destination's write mask [19:16], result modifier [23:20] and shift
// [27:24], a source's swizzle [23:16] and modifier [27:24].
//
// How a program becomes a module:
//   * every D3D9 register file becomes one place: r# and the output files (o#, oC#, oDepth) are
//     Function-scope vec4 variables, so a masked write is load / shuffle / store everywhere, and the
//     outputs are copied to the real Output variables once, at the program's end;
//   * c# is a uniform block of vec4[256] unless a `def` gave that register a literal, which is then
//     an OpConstantComposite (no relative addressing is accepted, so every c index is known);
//   * v# are Input vec4 at the location their dcl semantic names; s# are combined image samplers of
//     the dimension their dcl names;
//   * scalar instructions (rcp, rsq, exp, log, pow) read component 0 of the swizzled source, as
//     every SM 2+ program fxc writes carries a replicate swizzle there.
//

#include "vk_spirv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rtx_spv.h"

// ---- SPIR-V numbers (the unified spec, 1.0) ----
enum
{
  SpvOpExtension = 10,
  SpvOpExtInstImport = 11,
  SpvOpExtInst = 12,
  SpvOpMemoryModel = 14,
  SpvOpEntryPoint = 15,
  SpvOpExecutionMode = 16,
  SpvOpCapability = 17,
  SpvOpTypeVoid = 19,
  SpvOpTypeBool = 20,
  SpvOpTypeInt = 21,
  SpvOpTypeFloat = 22,
  SpvOpTypeVector = 23,
  SpvOpTypeImage = 25,
  SpvOpTypeSampledImage = 27,
  SpvOpTypeArray = 28,
  SpvOpTypeStruct = 30,
  SpvOpTypePointer = 32,
  SpvOpTypeFunction = 33,
  SpvOpConstantTrue = 41,
  SpvOpConstantFalse = 42,
  SpvOpConstant = 43,
  SpvOpConstantComposite = 44,
  SpvOpSpecConstant = 50,
  SpvOpFunction = 54,
  SpvOpFunctionEnd = 56,
  SpvOpFunctionCall = 57,
  SpvOpVariable = 59,
  SpvOpLoad = 61,
  SpvOpStore = 62,
  SpvOpAccessChain = 65,
  SpvOpDecorate = 71,
  SpvOpMemberDecorate = 72,
  SpvOpVectorShuffle = 79,
  SpvOpCompositeConstruct = 80,
  SpvOpCompositeExtract = 81,
  SpvOpImageSampleImplicitLod = 87,
  SpvOpImageSampleExplicitLod = 88,
  SpvOpImageSampleDrefExplicitLod = 90,
  SpvOpFNegate = 127,
  SpvOpFAdd = 129,
  SpvOpFSub = 131,
  SpvOpFMul = 133,
  SpvOpFDiv = 136,
  SpvOpVectorTimesScalar = 142,
  SpvOpDot = 148,
  SpvOpLogicalOr = 166,
  SpvOpLogicalNot = 168,
  SpvOpSelect = 169,
  SpvOpIEqual = 170,
  SpvOpFOrdEqual = 180,
  SpvOpFOrdNotEqual = 182,
  SpvOpFUnordNotEqual = 183,
  SpvOpFOrdLessThan = 184,
  SpvOpFOrdGreaterThan = 186,
  SpvOpFOrdLessThanEqual = 188,
  SpvOpFOrdGreaterThanEqual = 190,
  SpvOpDPdx = 207,
  SpvOpDPdy = 208,
  SpvOpLoopMerge = 246,
  SpvOpSelectionMerge = 247,
  SpvOpLabel = 248,
  SpvOpBranch = 249,
  SpvOpBranchConditional = 250,
  SpvOpKill = 252,
  SpvOpReturn = 253,
};

enum
{
  GLSLstd450FAbs = 4,
  GLSLstd450FSign = 6,
  GLSLstd450Fract = 10,
  GLSLstd450Sin = 13,
  GLSLstd450Cos = 14,
  GLSLstd450Pow = 26,
  GLSLstd450Exp2 = 29,
  GLSLstd450Log2 = 30,
  GLSLstd450InverseSqrt = 32,
  GLSLstd450FMin = 37,
  GLSLstd450FMax = 40,
  GLSLstd450FClamp = 43,
  GLSLstd450Cross = 68,
};

#define SC_UNIFORMCONSTANT 0u
#define SC_INPUT 1u
#define SC_UNIFORM 2u
#define SC_OUTPUT 3u
#define SC_FUNCTION 7u

#define DEC_SPECID 1u
#define DEC_BLOCK 2u
#define DEC_ARRAYSTRIDE 6u
#define DEC_BUILTIN 11u
#define DEC_CENTROID 16u
#define DEC_LOCATION 30u
#define DEC_BINDING 33u
#define DEC_DESCRIPTORSET 34u
#define DEC_OFFSET 35u

#define BI_POSITION 0u
#define BI_POINTSIZE 1u
#define BI_FRAGCOORD 15u
#define BI_FRONTFACING 17u
#define BI_FRAGDEPTH 22u

#define IMGOP_BIAS 1u
#define IMGOP_LOD 2u
#define IMGOP_GRAD 4u

// ---- D3D9 numbers (d3d9types.h) ----
#define D3D_RT_TEMP 0u
#define D3D_RT_INPUT 1u
#define D3D_RT_CONST 2u
#define D3D_RT_OUTPUT 6u
#define D3D_RT_COLOROUT 8u
#define D3D_RT_DEPTHOUT 9u
#define D3D_RT_SAMPLER 10u
#define D3D_RT_MISCTYPE 17u

#define TOK_OP(t) ((t) & 0xFFFFu)
#define TOK_CTRL(t) (((t) >> 16) & 0xFFu)
#define TOK_LEN(t) (((t) >> 24) & 0xFu)
#define REG_NUM(w) ((w) & 0x7FFu)
#define REG_TYPE(w) ((((w) >> 28) & 7u) | (((w) >> 8) & 0x18u))
#define REG_REL(w) (((w) >> 13) & 1u)
#define DST_MASK(w) (((w) >> 16) & 0xFu)
#define DST_MOD(w) (((w) >> 20) & 0xFu)
#define DST_SHIFT(w) (((w) >> 24) & 0xFu)
#define SRC_SWZ(w) (((w) >> 16) & 0xFFu)
#define SRC_MOD(w) (((w) >> 24) & 0xFu)

#define SWZ_IDENTITY 0xE4u // x y z w: two bits per component, x in the low pair

static const struct
{
  u16 op;
  const char* name;
} g_names[] = {
  { 0x00, "nop" },        { 0x01, "mov" },         { 0x02, "add" },        { 0x03, "sub" },
  { 0x04, "mad" },        { 0x05, "mul" },         { 0x06, "rcp" },        { 0x07, "rsq" },
  { 0x08, "dp3" },        { 0x09, "dp4" },         { 0x0A, "min" },        { 0x0B, "max" },
  { 0x0C, "slt" },        { 0x0D, "sge" },         { 0x0E, "exp" },        { 0x0F, "log" },
  { 0x10, "lit" },        { 0x11, "dst" },         { 0x12, "lrp" },        { 0x13, "frc" },
  { 0x14, "m4x4" },       { 0x15, "m4x3" },        { 0x16, "m3x4" },       { 0x17, "m3x3" },
  { 0x18, "m3x2" },       { 0x19, "call" },        { 0x1A, "callnz" },     { 0x1B, "loop" },
  { 0x1C, "ret" },        { 0x1D, "endloop" },     { 0x1E, "label" },      { 0x1F, "dcl" },
  { 0x20, "pow" },        { 0x21, "crs" },         { 0x22, "sgn" },        { 0x23, "abs" },
  { 0x24, "nrm" },        { 0x25, "sincos" },      { 0x26, "rep" },        { 0x27, "endrep" },
  { 0x28, "if" },         { 0x29, "ifc" },         { 0x2A, "else" },       { 0x2B, "endif" },
  { 0x2C, "break" },      { 0x2D, "breakc" },      { 0x2E, "mova" },       { 0x2F, "defb" },
  { 0x30, "defi" },       { 0x40, "texcoord" },    { 0x41, "texkill" },    { 0x42, "texld" },
  { 0x43, "texbem" },     { 0x44, "texbeml" },     { 0x45, "texreg2ar" },  { 0x46, "texreg2gb" },
  { 0x47, "texm3x2pad" }, { 0x48, "texm3x2tex" },  { 0x49, "texm3x3pad" }, { 0x4A, "texm3x3tex" },
  { 0x4C, "texm3x3spec" }, { 0x4D, "texm3x3vspec" }, { 0x4E, "expp" },     { 0x4F, "logp" },
  { 0x50, "cnd" },        { 0x51, "def" },         { 0x52, "texreg2rgb" }, { 0x53, "texdp3tex" },
  { 0x54, "texm3x2depth" }, { 0x55, "texdp3" },    { 0x56, "texm3x3" },    { 0x57, "texdepth" },
  { 0x58, "cmp" },        { 0x59, "bem" },         { 0x5A, "dp2add" },     { 0x5B, "dsx" },
  { 0x5C, "dsy" },        { 0x5D, "texldd" },      { 0x5E, "setp" },       { 0x5F, "texldl" },
  { 0x60, "breakp" },     { 0xFFFD, "phase" },     { 0xFFFE, "comment" },  { 0xFFFF, "end" },
};

// Returns the name of a D3D9 shader instruction.
const char* vk_spirv_op_name(u32 opcode)
{
  u32 i;

  for (i = 0; i < sizeof(g_names) / sizeof(g_names[0]); i++)
  {
    if (g_names[i].op == opcode)
    {
      return g_names[i].name;
    }
  }
  return "an unknown opcode";
}

// Gives the shader location for a D3D9 vertex usage and index, or -1 if there is none.
int vk_spirv_location(u32 usage, u32 index)
{
  switch (usage)
  {
  case 5: // texcoord
    return index < 16u ? (int)index : -1;
  case 10: // color
    return index < 4u ? 16 + (int)index : -1;
  case 3: // normal
    return index < 2u ? 20 + (int)index : -1;
  case 6: // tangent
    return index == 0 ? 22 : -1;
  case 7: // binormal
    return index == 0 ? 23 : -1;
  case 11: // fog
    return index == 0 ? 24 : -1;
  case 4: // psize
    return index == 0 ? 25 : -1;
  case 1: // blendweight
    return index == 0 ? 26 : -1;
  case 2: // blendindices
    return index == 0 ? 27 : -1;
  case 0: // position (a VS input; a VS output position 0 is BuiltIn Position)
    return index < 2u ? 28 + (int)index : -1;
  case 12: // depth
    return index == 0 ? 30 : -1;
  case 9: // positiont
    return index == 0 ? 31 : -1;
  default:
    return -1;
  }
}

// ---- word buffers ----
struct wbuf
{
  u32* w;
  u32 n, cap;
};

struct tr
{
  u32 stage;
  int bad;
  char why[160];
  u32 badOp;
  struct wbuf ent, deco, types, fvars, body;
  u32 next;
  u32 glsl;
  // types
  u32 tVoid, tFn, tBool, tF, tI, tV2, tV3, tV4, tB4;
  u32 pFnV4, pInV4, pOutV4, pOutF, pUniV4, pInB;
  u32 tArr, tBlock, pBlock;
  // constants
  u32 cKey[256][2]; // (type, bits) -> id
  u32 cId[256];
  u32 cCount;
  u32 zero4, one4;
  // registers
  u32 temp[32];
  u32 inVar[16];
  u32 outShadow[16]; // VS o#
  u32 outDcl[16];    // usage << 8 | index, + 1 (0 = not declared)
  u32 colShadow[4];
  u32 depthShadow;
  u32 ubo;
  u32 defMask[8];    // c registers a def gave a literal
  u32 defVal[256][4];
  u32 defId[256];
  u32 sampVar[16];
  u32 sampDim[16];
  struct vk_spirv_rt rt;          // IW4x-32: the samplers whose light is traced (vk_rtx.c)
  int rtOn;
  u32 rtSun, rtAo;                // this block's answers: one trace serves every read of it
  u32 shadowMask;   // IW4x-32: samplers a depth texture is bound to: their reads compare, as D3D9's do
  u32 sampType[16]; // the sampled image type
  u32 dimType[8], dimPtr[8]; // per D3DSAMPLER_TEXTURE_TYPE: the sampled image type and its pointer
  u32 fragCoord, frontFacing;
  u32 iface[64];
  u32 nIface;
  // control flow: ifc / else / endif, and rep / endrep (loopL is set, and count is its turns so far)
  struct
  {
    u32 elseL, mergeL;
    int hadElse;
    u32 loopL, contL, count;
  } cf[24];
  u32 defi[16], defiMask; // the first component of the integer literals: how often a rep goes round
  int depth;
  struct vk_spirv_info* info;
};

// Records the first D3D9 instruction that cannot be translated and why.
static void bad(struct tr* t, u32 op, const char* fmt, const char* a)
{
  if (t->bad)
  {
    return;
  }
  t->bad = 1;
  t->badOp = op;
  snprintf(t->why, sizeof(t->why), fmt, a);
}

// Adds a value to a write buffer, resizing the buffer if it becomes full.
static void put(struct tr* t, struct wbuf* b, u32 v)
{
  if (b->n == b->cap)
  {
    u32 cap = b->cap ? b->cap * 2u : 256u;
    u32* w = realloc(b->w, (size_t)cap * 4u);

    if (!w)
    {
      bad(t, 0, "%s", "out of memory");
      return;
    }
    b->w = w;
    b->cap = cap;
  }
  b->w[b->n++] = v;
}

// Writes an operation code followed by an array of operands to the buffer.
static void ins(struct tr* t, struct wbuf* b, u32 op, const u32* a, u32 n)
{
  u32 i;

  put(t, b, ((n + 1u) << 16) | op);
  for (i = 0; i < n; i++)
  {
    put(t, b, a[i]);
  }
}

#define INS(t, b, op, ...)                                                                         \
  do                                                                                               \
  {                                                                                                \
    const u32 a_[] = { __VA_ARGS__ };                                                              \
    ins((t), (b), (op), a_, sizeof(a_) / sizeof(a_[0]));                                           \
  } while (0)

/* IW4x-32: the zero-operand form. MSVC (C7757) refuses `const u32 a_[] = {}` that the variadic
 * INS expands to when an instruction takes no words beyond its opcode (SpvOpKill); GCC/clang take
 * it, which is why the 32-bit line never saw this. A word-free instruction spells INS0 here. */
#define INS0(t, b, op) ins((t), (b), (op), NULL, 0)

// Increments and returns the next available ID for a structure pointer.
static u32 id(struct tr* t)
{
  return t->next++;
}

// A literal string operand, NUL-terminated and padded to a word.
static void put_str(struct tr* t, struct wbuf* b, const char* s, u32* countOut)
{
  u32 len = (u32)strlen(s) + 1u, words = (len + 3u) / 4u, i;

  for (i = 0; i < words; i++)
  {
    u32 w = 0, k;

    for (k = 0; k < 4u; k++)
    {
      u32 at = i * 4u + k;

      if (at < len - 1u)
      {
        w |= (u32)(unsigned char)s[at] << (8u * k);
      }
    }
    put(t, b, w);
  }
  *countOut = words;
}

// ---- types and constants ----
// IW4x-32: a plain type may be declared once in a module, and the linked helper brings its own.
static u32 type_of(struct tr* t, u32 op, const u32* a, u32 n)
{
  u32 at, r;

  for (at = 0; t->rtOn && at < t->types.n; at += t->types.w[at] >> 16)
  {
    if (t->types.w[at] == (((n + 2u) << 16) | op) && memcmp(t->types.w + at + 2u, a, (size_t)n * 4u) == 0)
    {
      return t->types.w[at + 1u];
    }
  }
  r = id(t);
  put(t, &t->types, ((n + 2u) << 16) | op);
  put(t, &t->types, r);
  for (at = 0; at < n; at++)
  {
    put(t, &t->types, a[at]);
  }
  return r;
}

#define TYPE(t, op, ...) type_of((t), (op), (const u32[]){ __VA_ARGS__ }, sizeof((const u32[]){ __VA_ARGS__ }) / 4u)

// Constructs a pointer type using the provided structure, scope, and type arguments.
static u32 ptr_type(struct tr* t, u32 sc, u32 type)
{
  return TYPE(t, SpvOpTypePointer, sc, type);
}

// Declares the SPIR-V types that the translated shader uses.
static void make_types(struct tr* t)
{
  t->tVoid = type_of(t, SpvOpTypeVoid, NULL, 0);
  t->tFn = TYPE(t, SpvOpTypeFunction, t->tVoid);
  t->tBool = type_of(t, SpvOpTypeBool, NULL, 0);
  t->tF = TYPE(t, SpvOpTypeFloat, 32);
  t->tI = TYPE(t, SpvOpTypeInt, 32, 1);
  t->tV2 = TYPE(t, SpvOpTypeVector, t->tF, 2);
  t->tV3 = TYPE(t, SpvOpTypeVector, t->tF, 3);
  t->tV4 = TYPE(t, SpvOpTypeVector, t->tF, 4);
  t->tB4 = TYPE(t, SpvOpTypeVector, t->tBool, 4);
  t->pFnV4 = ptr_type(t, SC_FUNCTION, t->tV4);
}

// Finds or registers a constant ID based on a provided type and bit count for use in SPIR-V.
static u32 konst(struct tr* t, u32 type, u32 bits)
{
  u32 i, c;

  for (i = 0; i < t->cCount; i++)
  {
    if (t->cKey[i][0] == type && t->cKey[i][1] == bits)
    {
      return t->cId[i];
    }
  }
  c = id(t);
  INS(t, &t->types, SpvOpConstant, type, c, bits);
  if (t->cCount < 256u)
  {
    t->cKey[t->cCount][0] = type;
    t->cKey[t->cCount][1] = bits;
    t->cId[t->cCount] = c;
    t->cCount++;
  }
  return c;
}

// Converts a float to an unsigned 32-bit integer by copying its raw byte representation.
static u32 fbits(float f)
{
  u32 b;

  memcpy(&b, &f, 4);
  return b;
}

// Returns the constant for a float.
static u32 kf(struct tr* t, float f)
{
  return konst(t, t->tF, fbits(f));
}

// Returns the constant for a whole number.
static u32 ki(struct tr* t, int v)
{
  return konst(t, t->tI, (u32)v);
}

// Makes a constant vector from four constants.
static u32 kv4(struct tr* t, u32 x, u32 y, u32 z, u32 w)
{
  u32 c = id(t);

  INS(t, &t->types, SpvOpConstantComposite, t->tV4, c, x, y, z, w);
  return c;
}

// Returns a vector of four zeros, calculating and storing it if it hasn't been computed before.
static u32 v4_zero(struct tr* t)
{
  if (!t->zero4)
  {
    u32 z = kf(t, 0.0f);

    t->zero4 = kv4(t, z, z, z, z);
  }
  return t->zero4;
}

// Calculates and returns a packed vector representing the value one, ensuring it is computed only once.
static u32 v4_one(struct tr* t)
{
  if (!t->one4)
  {
    u32 o = kf(t, 1.0f);

    t->one4 = kv4(t, o, o, o, o);
  }
  return t->one4;
}

// Inserts a SPIR-V decoration operation into the structure's decoration field.
static void decorate(struct tr* t, u32 target, u32 dec, u32 value)
{
  INS(t, &t->deco, SpvOpDecorate, target, dec, value);
}

// Records a SPIR-V variable and conditionally adds it to the interface array if it is an input, output, or if ray
// tracing is enabled.
static u32 global_var(struct tr* t, u32 ptr, u32 sc)
{
  u32 v = id(t);

  INS(t, &t->types, SpvOpVariable, ptr, v, sc);
  if ((sc == SC_INPUT || sc == SC_OUTPUT || t->rtOn) && t->nIface < sizeof(t->iface) / sizeof(t->iface[0]))
  {
    t->iface[t->nIface++] = v;
  }
  return v;
}

// Registers a function variable within the structure using the provided ID.
static u32 fn_var(struct tr* t)
{
  u32 v = id(t);

  INS(t, &t->fvars, SpvOpVariable, t->pFnV4, v, SC_FUNCTION, v4_zero(t));
  return v;
}

// ---- value helpers (all into the body) ----
static u32 op1(struct tr* t, u32 op, u32 type, u32 a)
{
  u32 r = id(t);

  INS(t, &t->body, op, type, r, a);
  return r;
}

// Records an instruction into the structure's body using provided operation and type codes.
static u32 op2(struct tr* t, u32 op, u32 type, u32 a, u32 b)
{
  u32 r = id(t);

  INS(t, &t->body, op, type, r, a, b);
  return r;
}

static u32 ext1(struct tr* t, u32 type, u32 fn, u32 a)
{
  u32 r = id(t);

  INS(t, &t->body, SpvOpExtInst, type, r, t->glsl, fn, a);
  return r;
}

static u32 ext2(struct tr* t, u32 type, u32 fn, u32 a, u32 b)
{
  u32 r = id(t);

  INS(t, &t->body, SpvOpExtInst, type, r, t->glsl, fn, a, b);
  return r;
}

static u32 ext3(struct tr* t, u32 type, u32 fn, u32 a, u32 b, u32 c)
{
  u32 r = id(t);

  INS(t, &t->body, SpvOpExtInst, type, r, t->glsl, fn, a, b, c);
  return r;
}

// Calls op1 to record a SPIR-V load operation into the structure.
static u32 load(struct tr* t, u32 type, u32 var)
{
  return op1(t, SpvOpLoad, type, var);
}

// Records a SPIR-V store operation into the provided structure.
static void store(struct tr* t, u32 var, u32 val)
{
  INS(t, &t->body, SpvOpStore, var, val);
}

// Executes a vector shuffle operation on the SPIR-V intermediate representation.
static u32 shuffle4(struct tr* t, u32 v, u32 x, u32 y, u32 z, u32 w)
{
  u32 r = id(t);

  INS(t, &t->body, SpvOpVectorShuffle, t->tV4, r, v, v, x, y, z, w);
  return r;
}

// Records a SPIR-V composite extract operation into the structure's body.
static u32 extract(struct tr* t, u32 v, u32 i)
{
  u32 r = id(t);

  INS(t, &t->body, SpvOpCompositeExtract, t->tF, r, v, i);
  return r;
}

// Constructs a vector by setting all components to the value of the first component.
static u32 splat(struct tr* t, u32 s)
{
  u32 r = id(t);

  INS(t, &t->body, SpvOpCompositeConstruct, t->tV4, r, s, s, s, s);
  return r;
}

// Constructs a vector4 structure within the SPIR-V intermediate representation.
static u32 vec4_of(struct tr* t, u32 x, u32 y, u32 z, u32 w)
{
  u32 r = id(t);

  INS(t, &t->body, SpvOpCompositeConstruct, t->tV4, r, x, y, z, w);
  return r;
}

// Takes the first two or three components of a four-part vector.
static u32 narrow(struct tr* t, u32 v, u32 n) // vec4 -> vec2 / vec3 (x y [z])
{
  u32 r = id(t);

  if (n == 2u)
  {
    INS(t, &t->body, SpvOpVectorShuffle, t->tV2, r, v, v, 0, 1);
  }
  else
  {
    INS(t, &t->body, SpvOpVectorShuffle, t->tV3, r, v, v, 0, 1, 2);
  }
  return r;
}

// Inserts a label operation into the SPIR-V instruction stream at the given location.
static u32 label(struct tr* t, u32 l)
{
  INS(t, &t->body, SpvOpLabel, l);
  return l;
}

// if (cond) kill: a selection whose true block ends in OpKill
static void kill_if(struct tr* t, u32 cond)
{
  u32 k = id(t), m = id(t);

  INS(t, &t->body, SpvOpSelectionMerge, m, 0);
  INS(t, &t->body, SpvOpBranchConditional, cond, k, m);
  label(t, k);
  INS0(t, &t->body, SpvOpKill);
  label(t, m);
}

// ---- registers ----
static u32 ubo_var(struct tr* t)
{
  if (!t->ubo)
  {
    t->tArr = id(t);
    INS(t, &t->types, SpvOpTypeArray, t->tArr, t->tV4, ki(t, (int)VK_SPIRV_CONSTS));
    decorate(t, t->tArr, DEC_ARRAYSTRIDE, 16);
    t->tBlock = id(t);
    INS(t, &t->types, SpvOpTypeStruct, t->tBlock, t->tArr);
    INS(t, &t->deco, SpvOpDecorate, t->tBlock, DEC_BLOCK);
    INS(t, &t->deco, SpvOpMemberDecorate, t->tBlock, 0, DEC_OFFSET, 0);
    t->pBlock = ptr_type(t, SC_UNIFORM, t->tBlock);
    t->pUniV4 = ptr_type(t, SC_UNIFORM, t->tV4);
    t->ubo = global_var(t, t->pBlock, SC_UNIFORM);
    decorate(t, t->ubo, DEC_DESCRIPTORSET, 0);
    decorate(t, t->ubo, DEC_BINDING, t->stage == VK_SPIRV_VS ? VK_SPIRV_BIND_VS_CONST
                                                                : VK_SPIRV_BIND_PS_CONST);
    if (t->info)
    {
      t->info->usesConsts = 1;
    }
  }
  return t->ubo;
}

// Returns the variable that stands for a D3D9 temporary register and makes it on first use.
static u32 temp_var(struct tr* t, u32 n)
{
  if (n >= 32u)
  {
    bad(t, 0, "%s", "a temporary register past r31");
    return 0;
  }
  if (!t->temp[n])
  {
    t->temp[n] = fn_var(t);
  }
  return t->temp[n];
}

// The raw value of a source register (no swizzle, no modifier).
static u32 reg_value(struct tr* t, u32 type, u32 num)
{
  switch (type)
  {
  case D3D_RT_TEMP:
  {
    u32 v = temp_var(t, num);

    return v ? load(t, t->tV4, v) : 0;
  }
  case D3D_RT_INPUT:
    if (num >= 16u || !t->inVar[num])
    {
      bad(t, 0, "%s", "an input register the program never declared");
      return 0;
    }
    return load(t, t->tV4, t->inVar[num]);
  case D3D_RT_CONST:
    if (num >= VK_SPIRV_CONSTS)
    {
      bad(t, 0, "%s", "a constant register past c255");
      return 0;
    }
    if (t->defMask[num >> 5] & (1u << (num & 31u)))
    {
      if (!t->defId[num])
      {
        t->defId[num] = kv4(t, konst(t, t->tF, t->defVal[num][0]), konst(t, t->tF, t->defVal[num][1]),
                            konst(t, t->tF, t->defVal[num][2]), konst(t, t->tF, t->defVal[num][3]));
      }
      return t->defId[num];
    }
    else
    {
      u32 u = ubo_var(t), p = id(t);

      if (t->info && num >= t->info->constCount)
      {
        t->info->constCount = num + 1u;
      }
      INS(t, &t->body, SpvOpAccessChain, t->pUniV4, p, u, ki(t, 0), ki(t, (int)num));
      return load(t, t->tV4, p);
    }
  case D3D_RT_MISCTYPE:
    if (t->stage != VK_SPIRV_PS)
    {
      break;
    }
    if (num == 0) // vPos: the pixel's top-left corner in D3D9, its centre in Vulkan
    {
      u32 half = kf(t, 0.5f), z = kf(t, 0.0f);
      u32 c;

      if (!t->fragCoord)
      {
        t->pInV4 = t->pInV4 ? t->pInV4 : ptr_type(t, SC_INPUT, t->tV4);
        t->fragCoord = global_var(t, t->pInV4, SC_INPUT);
        decorate(t, t->fragCoord, DEC_BUILTIN, BI_FRAGCOORD);
      }
      c = load(t, t->tV4, t->fragCoord);
      return op2(t, SpvOpFSub, t->tV4, c, kv4(t, half, half, z, z));
    }
    if (num == 1) // vFace: +1 front, -1 back
    {
      u32 f;

      if (!t->frontFacing)
      {
        t->pInB = ptr_type(t, SC_INPUT, t->tBool);
        t->frontFacing = global_var(t, t->pInB, SC_INPUT);
        decorate(t, t->frontFacing, DEC_BUILTIN, BI_FRONTFACING);
      }
      f = load(t, t->tBool, t->frontFacing);
      {
        u32 r = id(t);

        INS(t, &t->body, SpvOpSelect, t->tF, r, f, kf(t, 1.0f), kf(t, -1.0f));
        return splat(t, r);
      }
    }
    break;
  default:
    break;
  }
  {
    char n[16];

    snprintf(n, sizeof(n), "%u", type);
    bad(t, 0, "source register file %s is not connected", n);
  }
  return 0;
}

// Applies a specified swizzle pattern to a vector component value.
static u32 apply_swizzle(struct tr* t, u32 v, u32 swz)
{
  if (swz == SWZ_IDENTITY)
  {
    return v;
  }
  return shuffle4(t, v, swz & 3u, (swz >> 2) & 3u, (swz >> 4) & 3u, (swz >> 6) & 3u);
}

// A full source operand: register, swizzle, modifier.
static u32 src(struct tr* t, u32 w)
{
  u32 v;

  if (REG_REL(w))
  {
    bad(t, 0, "%s", "relative addressing (a0 / aL) is not translated");
    return 0;
  }
  v = reg_value(t, REG_TYPE(w), REG_NUM(w));
  if (!v)
  {
    return 0;
  }
  v = apply_swizzle(t, v, SRC_SWZ(w));
  switch (SRC_MOD(w))
  {
  case 0:
    return v;
  case 1: // neg
    return op1(t, SpvOpFNegate, t->tV4, v);
  case 2: // bias
    return op2(t, SpvOpFSub, t->tV4, v, splat(t, kf(t, 0.5f)));
  case 3: // bias neg
    return op1(t, SpvOpFNegate, t->tV4, op2(t, SpvOpFSub, t->tV4, v, splat(t, kf(t, 0.5f))));
  case 4: // sign (x * 2 - 1)
    return op2(t, SpvOpFSub, t->tV4, op2(t, SpvOpFMul, t->tV4, v, splat(t, kf(t, 2.0f))), v4_one(t));
  case 5: // sign neg
    return op1(t, SpvOpFNegate, t->tV4,
               op2(t, SpvOpFSub, t->tV4, op2(t, SpvOpFMul, t->tV4, v, splat(t, kf(t, 2.0f))), v4_one(t)));
  case 6: // complement (1 - x)
    return op2(t, SpvOpFSub, t->tV4, v4_one(t), v);
  case 7: // x2
    return op2(t, SpvOpFMul, t->tV4, v, splat(t, kf(t, 2.0f)));
  case 8: // x2 neg
    return op2(t, SpvOpFMul, t->tV4, v, splat(t, kf(t, -2.0f)));
  case 11: // abs
    return ext1(t, t->tV4, GLSLstd450FAbs, v);
  case 12: // abs neg
    return op1(t, SpvOpFNegate, t->tV4, ext1(t, t->tV4, GLSLstd450FAbs, v));
  default:
    bad(t, 0, "%s", "a source modifier (dz / dw / not) that is not translated");
    return 0;
  }
}

// Extracts the first component of a swizzled source value, which is needed to retrieve the component 0 of the
// source.
static u32 src_scalar(struct tr* t, u32 w) // component 0 of the swizzled source
{
  u32 v = src(t, w);

  return v ? extract(t, v, 0) : 0;
}

// The variable a destination register writes to.
static u32 dst_var(struct tr* t, u32 w)
{
  u32 type = REG_TYPE(w), num = REG_NUM(w);

  if (REG_REL(w))
  {
    bad(t, 0, "%s", "a relatively addressed destination is not translated");
    return 0;
  }
  switch (type)
  {
  case D3D_RT_TEMP:
    return temp_var(t, num);
  case D3D_RT_OUTPUT:
    if (t->stage == VK_SPIRV_VS && num < 16u)
    {
      if (!t->outDcl[num])
      {
        bad(t, 0, "%s", "a write to an output register the program never declared");
        return 0;
      }
      return t->outShadow[num];
    }
    break;
  case D3D_RT_COLOROUT:
    if (t->stage == VK_SPIRV_PS && num < 4u)
    {
      if (!t->colShadow[num])
      {
        t->colShadow[num] = fn_var(t);
      }
      if (t->info)
      {
        t->info->colorOut |= 1u << num;
      }
      return t->colShadow[num];
    }
    break;
  case D3D_RT_DEPTHOUT:
    if (t->stage == VK_SPIRV_PS && num == 0)
    {
      if (!t->depthShadow)
      {
        t->depthShadow = fn_var(t);
      }
      if (t->info)
      {
        t->info->writesDepth = 1;
      }
      return t->depthShadow;
    }
    break;
  default:
    break;
  }
  {
    char n[16];

    snprintf(n, sizeof(n), "%u", type);
    bad(t, 0, "destination register file %s is not connected", n);
  }
  return 0;
}

// Writes a value to a destination variable, handling shifts and applying a shuffle instruction if necessary.
static void write_dst(struct tr* t, u32 w, u32 value)
{
  u32 var, mask;

  if (!value || t->bad)
  {
    return;
  }
  if (DST_SHIFT(w))
  {
    bad(t, 0, "%s", "a PS 1.x result shift is not translated");
    return;
  }
  var = dst_var(t, w);
  if (!var)
  {
    return;
  }
  if (DST_MOD(w) & 1u) // saturate
  {
    value = ext3(t, t->tV4, GLSLstd450FClamp, value, v4_zero(t), v4_one(t));
  }
  mask = DST_MASK(w);
  if (mask == 0 || mask == 0xFu)
  {
    store(t, var, value);
    return;
  }
  {
    u32 old = load(t, t->tV4, var);
    u32 r = id(t);

    INS(t, &t->body, SpvOpVectorShuffle, t->tV4, r, old, value, (mask & 1u) ? 4u : 0u,
        (mask & 2u) ? 5u : 1u, (mask & 4u) ? 6u : 2u, (mask & 8u) ? 7u : 3u);
    store(t, var, r);
  }
}

// ---- declarations (a pre-pass: dcl and def can be anywhere before their use) ----
// One image type per dimension: SPIR-V forbids two identical non-aggregate types.
#define SHADOW_DIM 5u // IW4x-32: a 2D depth image, read with a compare
// Determines and sets the appropriate sampled image type for a given dimension based on existing type information.
static u32 sampled_type(struct tr* t, u32 dim)
{
  u32 img, si, ptr;
  u32 spvDim = dim == 3u ? 3u : (dim == 4u ? 2u : 1u); // Cube, 3D, 2D

  if (t->dimType[dim & 7u])
  {
    return t->dimType[dim & 7u];
  }
  img = TYPE(t, SpvOpTypeImage, t->tF, spvDim, dim == SHADOW_DIM ? 1u : 0u, 0, 0, 1, 0);
  si = TYPE(t, SpvOpTypeSampledImage, img);
  ptr = ptr_type(t, SC_UNIFORMCONSTANT, si);
  t->dimType[dim & 7u] = si;
  t->dimPtr[dim & 7u] = ptr;
  return si;
}

// Handles a D3D9 dcl instruction: makes the input, output or sampler it declares.
static void declare(struct tr* t, const u32* a, u32 n)
{
  u32 usageTok, reg, type, num, usage, index;

  if (n < 2u)
  {
    bad(t, 0x1F, "%s", "a dcl with no register");
    return;
  }
  usageTok = a[0];
  reg = a[1];
  type = REG_TYPE(reg);
  num = REG_NUM(reg);
  usage = usageTok & 0x1Fu;
  index = (usageTok >> 16) & 0xFu;
  if (type == D3D_RT_SAMPLER)
  {
    u32 dim = (usageTok >> 27) & 0xFu;
    u32 limit = t->stage == VK_SPIRV_PS ? VK_SPIRV_PS_SAMPLERS : VK_SPIRV_VS_SAMPLERS;
    u32 ptr;

    if (num >= limit || dim < 2u || dim > 4u)
    {
      bad(t, 0x1F, "%s", "a sampler dcl this layer cannot bind (1D, unknown, or past the last binding)");
      return;
    }
    t->sampDim[num] = dim;
    if (t->stage == VK_SPIRV_PS && dim == 2u && (t->shadowMask & (1u << num)))
    {
      t->sampType[num] = sampled_type(t, SHADOW_DIM);
      ptr = t->dimPtr[SHADOW_DIM];
    }
    else
    {
      t->sampType[num] = sampled_type(t, dim);
      ptr = t->dimPtr[dim & 7u];
    }
    t->sampVar[num] = global_var(t, ptr, SC_UNIFORMCONSTANT);
    decorate(t, t->sampVar[num], DEC_DESCRIPTORSET, 0);
    decorate(t, t->sampVar[num], DEC_BINDING,
             (t->stage == VK_SPIRV_PS ? VK_SPIRV_BIND_PS_SAMPLER : VK_SPIRV_BIND_VS_SAMPLER) + num);
    if (t->info)
    {
      t->info->samplerMask |= 1u << num;
      t->info->samplerDim[num] = dim;
    }
    return;
  }
  if (type == D3D_RT_INPUT)
  {
    int loc;

    if (num >= 16u)
    {
      bad(t, 0x1F, "%s", "an input register past v15");
      return;
    }
    loc = vk_spirv_location(usage, index);
    if (loc < 0)
    {
      bad(t, 0x1F, "%s", "an input semantic with no location");
      return;
    }
    t->pInV4 = t->pInV4 ? t->pInV4 : ptr_type(t, SC_INPUT, t->tV4);
    t->inVar[num] = global_var(t, t->pInV4, SC_INPUT);
    decorate(t, t->inVar[num], DEC_LOCATION, (u32)loc);
    if (t->stage == VK_SPIRV_PS && (DST_MOD(reg) & 4u))
    {
      INS(t, &t->deco, SpvOpDecorate, t->inVar[num], DEC_CENTROID);
    }
    if (t->info)
    {
      t->info->inputMask |= 1u << num;
      t->info->inSem[num] = (usage << 8) | index;
    }
    return;
  }
  if (type == D3D_RT_OUTPUT && t->stage == VK_SPIRV_VS)
  {
    if (num >= 16u)
    {
      bad(t, 0x1F, "%s", "an output register past o15");
      return;
    }
    if (!(usage == 0 && index == 0) && !(usage == 4 && index == 0) && vk_spirv_location(usage, index) < 0)
    {
      bad(t, 0x1F, "%s", "an output semantic with no location");
      return;
    }
    t->outDcl[num] = ((usage << 8) | index) + 1u;
    t->outShadow[num] = fn_var(t);
    if (t->info)
    {
      t->info->outMask |= 1u << num;
      t->info->outSem[num] = (usage << 8) | index;
    }
    return;
  }
  if (type == D3D_RT_MISCTYPE && t->stage == VK_SPIRV_PS)
  {
    return; // vPos / vFace: their variables are made where they are read
  }
  bad(t, 0x1F, "%s", "a dcl of a register file this layer does not connect");
}

// ---- the program's end: outputs and the alpha test ----
static void epilogue(struct tr* t)
{
  u32 i;

  if (t->stage == VK_SPIRV_VS)
  {
    for (i = 0; i < 16u; i++)
    {
      u32 sem, usage, index, v, var;

      if (!t->outDcl[i])
      {
        continue;
      }
      sem = t->outDcl[i] - 1u;
      usage = sem >> 8;
      index = sem & 0xFFu;
      v = load(t, t->tV4, t->outShadow[i]);
      if (usage == 0 && index == 0)
      {
        t->pOutV4 = t->pOutV4 ? t->pOutV4 : ptr_type(t, SC_OUTPUT, t->tV4);
        var = global_var(t, t->pOutV4, SC_OUTPUT);
        decorate(t, var, DEC_BUILTIN, BI_POSITION);
        // IW4x-32 (5.1d): D3D9 clip space has +y UP, Vulkan's has +y DOWN. Storing oPos as it is drew
        // every frame upside down, and the mirror reversed every triangle's screen winding, so the
        // pipelines' D3D9-correct frontFace CLOCKWISE + cull BACK culled the engine's FRONT faces:
        // 391 accepted draws and a black target (task 556, vk_frame_match nonblack 0.0000). With y
        // negated here the framebuffer image IS the D3D9 screen, and so is its winding.
        {
          u32 neg = op1(t, SpvOpFNegate, t->tV4, v);
          u32 r = id(t);

          INS(t, &t->body, SpvOpVectorShuffle, t->tV4, r, v, neg, 0u, 5u, 2u, 3u);
          v = r;
        }
        store(t, var, v);
      }
      else if (usage == 4 && index == 0)
      {
        t->pOutF = t->pOutF ? t->pOutF : ptr_type(t, SC_OUTPUT, t->tF);
        var = global_var(t, t->pOutF, SC_OUTPUT);
        decorate(t, var, DEC_BUILTIN, BI_POINTSIZE);
        store(t, var, extract(t, v, 0));
      }
      else
      {
        t->pOutV4 = t->pOutV4 ? t->pOutV4 : ptr_type(t, SC_OUTPUT, t->tV4);
        var = global_var(t, t->pOutV4, SC_OUTPUT);
        decorate(t, var, DEC_LOCATION, (u32)vk_spirv_location(usage, index));
        store(t, var, v);
      }
    }
    return;
  }
  // PS: the fixed-function alpha test D3D9 runs after the shader, on oC0.a
  if (t->colShadow[0])
  {
    u32 func = id(t), ref = id(t), a, pass, f;
    static const u32 cmpOps[8] = { 0, 0, SpvOpFOrdLessThan, SpvOpFOrdEqual, SpvOpFOrdLessThanEqual,
                                   SpvOpFOrdGreaterThan, SpvOpFOrdNotEqual,
                                   SpvOpFOrdGreaterThanEqual };

    INS(t, &t->types, SpvOpSpecConstant, t->tI, func, 8);
    INS(t, &t->types, SpvOpSpecConstant, t->tF, ref, 0);
    decorate(t, func, DEC_SPECID, VK_SPIRV_SPEC_ALPHA_FUNC);
    decorate(t, ref, DEC_SPECID, VK_SPIRV_SPEC_ALPHA_REF);
    a = extract(t, load(t, t->tV4, t->colShadow[0]), 3);
    pass = id(t);
    INS(t, &t->types, SpvOpConstantTrue, t->tBool, pass);
    for (f = 1; f <= 7u; f++)
    {
      u32 is = op2(t, SpvOpIEqual, t->tBool, func, ki(t, (int)f));
      u32 cond, r = id(t);

      if (f == 1)
      {
        cond = id(t);
        INS(t, &t->types, SpvOpConstantFalse, t->tBool, cond);
      }
      else
      {
        cond = op2(t, cmpOps[f], t->tBool, a, ref);
      }
      INS(t, &t->body, SpvOpSelect, t->tBool, r, is, cond, pass);
      pass = r;
    }
    kill_if(t, op1(t, SpvOpLogicalNot, t->tBool, pass));
  }
  for (i = 0; i < 4u; i++)
  {
    u32 var;

    if (!t->colShadow[i])
    {
      continue;
    }
    t->pOutV4 = t->pOutV4 ? t->pOutV4 : ptr_type(t, SC_OUTPUT, t->tV4);
    var = global_var(t, t->pOutV4, SC_OUTPUT);
    decorate(t, var, DEC_LOCATION, i);
    store(t, var, load(t, t->tV4, t->colShadow[i]));
  }
  if (t->depthShadow)
  {
    u32 var;

    t->pOutF = t->pOutF ? t->pOutF : ptr_type(t, SC_OUTPUT, t->tF);
    var = global_var(t, t->pOutF, SC_OUTPUT);
    decorate(t, var, DEC_BUILTIN, BI_FRAGDEPTH);
    store(t, var, extract(t, load(t, t->tV4, t->depthShadow), 0));
  }
}

// ---- instructions ----
static u32 dot_n(struct tr* t, u32 a, u32 b, u32 n)
{
  if (n == 4u)
  {
    return op2(t, SpvOpDot, t->tF, a, b);
  }
  return op2(t, SpvOpDot, t->tF, narrow(t, a, n), narrow(t, b, n));
}

// Writes a compare and picks one of two values by its result.
static u32 cmp_select(struct tr* t, u32 cmpOp, u32 a, u32 b, u32 ifTrue, u32 ifFalse)
{
  u32 c = op2(t, cmpOp, t->tB4, a, b), r = id(t);

  INS(t, &t->body, SpvOpSelect, t->tV4, r, c, ifTrue, ifFalse);
  return r;
}

// Translates a D3D9 texture read.
static void sample(struct tr* t, u32 op, u32 ctrl, const u32* a, u32 n)
{
  u32 sreg, snum, dim, coord, si, r, comps, c, seen = 0;

  if (n < 3u)
  {
    bad(t, op, "%s", "a texture instruction with too few operands");
    return;
  }
  sreg = a[2];
  snum = REG_NUM(sreg);
  if (REG_TYPE(sreg) != D3D_RT_SAMPLER || snum >= 16u || !t->sampVar[snum])
  {
    bad(t, op, "%s", "a texture read from a sampler the program never declared");
    return;
  }
  dim = t->sampDim[snum];
  comps = dim == 2u ? 2u : 3u;
  c = src(t, a[1]);
  if (!c)
  {
    return;
  }
  si = load(t, t->sampType[snum], t->sampVar[snum]);
  if (t->stage == VK_SPIRV_PS && dim == 2u && (t->shadowMask & (1u << snum)))
  {
    // IW4x-32: a D3D9 read of a depth texture answers "is z in front of what is stored", filtered over
    // the neighbouring texels, in every channel. A float depth image does not clamp the z itself.
    u32 z, lit;

    if (t->rtOn && (t->rt.sun & (1u << snum)))
    {
      if (!t->rtSun)
      {
        t->rtSun = id(t);
        INS(t, &t->body, SpvOpFunctionCall, t->tF, t->rtSun, RTX_FN_SUN);
      }
      write_dst(t, a[0], splat(t, t->rtSun)); // the same light in every channel, however it is swizzled
      return;
    }
    lit = id(t);
    if (op == 0x42u && ctrl == 1u)
    {
      c = op2(t, SpvOpFDiv, t->tV4, c, splat(t, extract(t, c, 3)));
    }
    z = ext3(t, t->tF, GLSLstd450FClamp, extract(t, c, 2), kf(t, 0.0f), kf(t, 1.0f));
    INS(t, &t->body, SpvOpImageSampleDrefExplicitLod, t->tF, lit, si, narrow(t, c, 2), z, IMGOP_LOD,
        kf(t, 0.0f));
    write_dst(t, a[0], apply_swizzle(t, splat(t, lit), SRC_SWZ(sreg)));
    return;
  }
  if (t->rtOn && (t->rt.reflect & (1u << snum)) && dim == 3u && ctrl != 1u)
  {
    u32 v = id(t);

    INS(t, &t->body, SpvOpFunctionCall, t->tV4, v, RTX_FN_REFLECT, narrow(t, c, 3));
    seen = extract(t, v, 3);
    c = vec4_of(t, extract(t, v, 0), extract(t, v, 1), extract(t, v, 2), extract(t, c, 3));
  }
  r = id(t);
  if (op == 0x42u) // texld / texldp / texldb
  {
    if (ctrl == 1u) // texldp: divide by w
    {
      c = op2(t, SpvOpFDiv, t->tV4, c, splat(t, extract(t, c, 3)));
    }
    coord = narrow(t, c, comps);
    if (t->stage != VK_SPIRV_PS)
    {
      INS(t, &t->body, SpvOpImageSampleExplicitLod, t->tV4, r, si, coord, IMGOP_LOD, kf(t, 0.0f));
    }
    else if (ctrl == 2u)
    {
      INS(t, &t->body, SpvOpImageSampleImplicitLod, t->tV4, r, si, coord, IMGOP_BIAS, extract(t, c, 3));
    }
    else if (ctrl == 0u || ctrl == 1u)
    {
      INS(t, &t->body, SpvOpImageSampleImplicitLod, t->tV4, r, si, coord);
    }
    else
    {
      bad(t, op, "%s", "a texld control this layer does not know");
      return;
    }
  }
  else if (op == 0x5Fu) // texldl: lod in w
  {
    coord = narrow(t, c, comps);
    INS(t, &t->body, SpvOpImageSampleExplicitLod, t->tV4, r, si, coord, IMGOP_LOD, extract(t, c, 3));
  }
  else // texldd: explicit gradients
  {
    u32 dx, dy;

    if (n < 5u)
    {
      bad(t, op, "%s", "texldd with too few operands");
      return;
    }
    dx = src(t, a[3]);
    dy = src(t, a[4]);
    if (!dx || !dy)
    {
      return;
    }
    coord = narrow(t, c, comps);
    INS(t, &t->body, SpvOpImageSampleExplicitLod, t->tV4, r, si, coord, IMGOP_GRAD,
        narrow(t, dx, comps), narrow(t, dy, comps));
  }
  if (t->rtOn && (t->rt.ambient & (1u << snum)))
  {
    if (!t->rtAo)
    {
      t->rtAo = id(t);
      INS(t, &t->body, SpvOpFunctionCall, t->tF, t->rtAo, RTX_FN_AO);
    }
    seen = t->rtAo;
  }
  if (seen) // the colour only: alpha carries other things (the baked sun, a normal)
  {
    r = op2(t, SpvOpFMul, t->tV4, r, vec4_of(t, seen, seen, seen, kf(t, 1.0f)));
  }
  write_dst(t, a[0], apply_swizzle(t, r, SRC_SWZ(sreg)));
}

// The source register `w` stepped `k` registers on (the rows of a matrix instruction).
static u32 src_row(struct tr* t, u32 w, u32 k)
{
  return src(t, (w & ~0x7FFu) | ((REG_NUM(w) + k) & 0x7FFu));
}

// Translates one D3D9 shader instruction to SPIR-V.
static void instruction(struct tr* t, u32 op, u32 ctrl, const u32* a, u32 n, int lastBeforeEnd)
{
  u32 s0, s1, s2, r;

  if (op >= 0x28u && op <= 0x2Bu)
  {
    t->rtSun = t->rtAo = 0; // another block: what the last one traced may not have run
  }

  switch (op)
  {
  case 0x00: // nop
  case 0x1F: // dcl (pre-pass)
  case 0x51: // def (pre-pass)
    return;
  case 0x2F: // defb
    return;
  case 0x30: // defi: a rep's turns
    if (n >= 2u && REG_NUM(a[0]) < 16u)
    {
      t->defi[REG_NUM(a[0])] = a[1];
      t->defiMask |= 1u << REG_NUM(a[0]);
    }
    return;
  case 0x1C: // ret
    if (lastBeforeEnd && t->depth == 0)
    {
      return; // `ret` closing the main program: the end token says the same
    }
    bad(t, op, "%s", "ret inside the program (subroutines are not translated)");
    return;
  case 0x01: // mov
    write_dst(t, a[0], src(t, a[1]));
    return;
  case 0x02: // add
    s0 = src(t, a[1]);
    s1 = src(t, a[2]);
    if (s0 && s1)
    {
      write_dst(t, a[0], op2(t, SpvOpFAdd, t->tV4, s0, s1));
    }
    return;
  case 0x03: // sub
    s0 = src(t, a[1]);
    s1 = src(t, a[2]);
    if (s0 && s1)
    {
      write_dst(t, a[0], op2(t, SpvOpFSub, t->tV4, s0, s1));
    }
    return;
  case 0x04: // mad
    s0 = src(t, a[1]);
    s1 = src(t, a[2]);
    s2 = src(t, a[3]);
    if (s0 && s1 && s2)
    {
      write_dst(t, a[0], op2(t, SpvOpFAdd, t->tV4, op2(t, SpvOpFMul, t->tV4, s0, s1), s2));
    }
    return;
  case 0x05: // mul
    s0 = src(t, a[1]);
    s1 = src(t, a[2]);
    if (s0 && s1)
    {
      write_dst(t, a[0], op2(t, SpvOpFMul, t->tV4, s0, s1));
    }
    return;
  case 0x06: // rcp
    s0 = src_scalar(t, a[1]);
    if (s0)
    {
      write_dst(t, a[0], splat(t, op2(t, SpvOpFDiv, t->tF, kf(t, 1.0f), s0)));
    }
    return;
  case 0x07: // rsq: of |x|
    s0 = src_scalar(t, a[1]);
    if (s0)
    {
      write_dst(t, a[0], splat(t, ext1(t, t->tF, GLSLstd450InverseSqrt, ext1(t, t->tF, GLSLstd450FAbs, s0))));
    }
    return;
  case 0x08: // dp3
  case 0x09: // dp4
    s0 = src(t, a[1]);
    s1 = src(t, a[2]);
    if (s0 && s1)
    {
      write_dst(t, a[0], splat(t, dot_n(t, s0, s1, op == 0x08 ? 3u : 4u)));
    }
    return;
  case 0x0A: // min
  case 0x0B: // max
    s0 = src(t, a[1]);
    s1 = src(t, a[2]);
    if (s0 && s1)
    {
      write_dst(t, a[0], ext2(t, t->tV4, op == 0x0A ? GLSLstd450FMin : GLSLstd450FMax, s0, s1));
    }
    return;
  case 0x0C: // slt
  case 0x0D: // sge
    s0 = src(t, a[1]);
    s1 = src(t, a[2]);
    if (s0 && s1)
    {
      write_dst(t, a[0], cmp_select(t, op == 0x0C ? SpvOpFOrdLessThan : SpvOpFOrdGreaterThanEqual, s0, s1,
                                    v4_one(t), v4_zero(t)));
    }
    return;
  case 0x0E: // exp (full precision, SM 2+)
    s0 = src_scalar(t, a[1]);
    if (s0)
    {
      write_dst(t, a[0], splat(t, ext1(t, t->tF, GLSLstd450Exp2, s0)));
    }
    return;
  case 0x0F: // log: of |x|
    s0 = src_scalar(t, a[1]);
    if (s0)
    {
      write_dst(t, a[0], splat(t, ext1(t, t->tF, GLSLstd450Log2, ext1(t, t->tF, GLSLstd450FAbs, s0))));
    }
    return;
  case 0x12: // lrp: s0 * (s1 - s2) + s2
    s0 = src(t, a[1]);
    s1 = src(t, a[2]);
    s2 = src(t, a[3]);
    if (s0 && s1 && s2)
    {
      write_dst(t, a[0],
                op2(t, SpvOpFAdd, t->tV4, op2(t, SpvOpFMul, t->tV4, s0, op2(t, SpvOpFSub, t->tV4, s1, s2)), s2));
    }
    return;
  case 0x13: // frc
    s0 = src(t, a[1]);
    if (s0)
    {
      write_dst(t, a[0], ext1(t, t->tV4, GLSLstd450Fract, s0));
    }
    return;
  case 0x14: // m4x4
  case 0x15: // m4x3
  case 0x16: // m3x4
  case 0x17: // m3x3
  case 0x18: // m3x2
  {
    u32 dims = (op == 0x14 || op == 0x15) ? 4u : 3u;
    u32 rows = (op == 0x14 || op == 0x16) ? 4u : (op == 0x18 ? 2u : 3u);
    u32 out[4], k, z = kf(t, 0.0f);

    s0 = src(t, a[1]);
    if (!s0)
    {
      return;
    }
    for (k = 0; k < 4u; k++)
    {
      out[k] = z;
    }
    for (k = 0; k < rows; k++)
    {
      u32 row = src_row(t, a[2], k);

      if (!row)
      {
        return;
      }
      out[k] = dot_n(t, s0, row, dims);
    }
    write_dst(t, a[0], vec4_of(t, out[0], out[1], out[2], out[3]));
    return;
  }
  case 0x20: // pow: |x| ^ y
    s0 = src_scalar(t, a[1]);
    s1 = src_scalar(t, a[2]);
    if (s0 && s1)
    {
      write_dst(t, a[0], splat(t, ext2(t, t->tF, GLSLstd450Pow, ext1(t, t->tF, GLSLstd450FAbs, s0), s1)));
    }
    return;
  case 0x21: // crs
  {
    u32 c, z = kf(t, 0.0f);

    s0 = src(t, a[1]);
    s1 = src(t, a[2]);
    if (!s0 || !s1)
    {
      return;
    }
    c = ext2(t, t->tV3, GLSLstd450Cross, narrow(t, s0, 3), narrow(t, s1, 3));
    r = id(t);
    INS(t, &t->body, SpvOpCompositeConstruct, t->tV4, r, c, z);
    write_dst(t, a[0], r);
    return;
  }
  case 0x22: // sgn
    s0 = src(t, a[1]);
    if (s0)
    {
      write_dst(t, a[0], ext1(t, t->tV4, GLSLstd450FSign, s0));
    }
    return;
  case 0x23: // abs
    s0 = src(t, a[1]);
    if (s0)
    {
      write_dst(t, a[0], ext1(t, t->tV4, GLSLstd450FAbs, s0));
    }
    return;
  case 0x24: // nrm: x * rsq(dot3(x, x))
    s0 = src(t, a[1]);
    if (s0)
    {
      u32 f = ext1(t, t->tF, GLSLstd450InverseSqrt, dot_n(t, s0, s0, 3));

      write_dst(t, a[0], op2(t, SpvOpVectorTimesScalar, t->tV4, s0, f));
    }
    return;
  case 0x25: // sincos: x = cos, y = sin (SM 3.0: 2 operands, SM 2.0: 4, the extra two are constants)
  {
    u32 z = kf(t, 0.0f);

    s0 = src_scalar(t, a[1]);
    if (s0)
    {
      write_dst(t, a[0], vec4_of(t, ext1(t, t->tF, GLSLstd450Cos, s0), ext1(t, t->tF, GLSLstd450Sin, s0), z, z));
    }
    return;
  }
  case 0x29: // ifc
  {
    static const u32 cmp[7] = { 0, SpvOpFOrdGreaterThan, SpvOpFOrdEqual, SpvOpFOrdGreaterThanEqual,
                                SpvOpFOrdLessThan, SpvOpFUnordNotEqual, SpvOpFOrdLessThanEqual };
    u32 thenL, cond;

    if (ctrl < 1u || ctrl > 6u)
    {
      bad(t, op, "%s", "ifc with a comparison this layer does not know");
      return;
    }
    if (t->depth >= (int)(sizeof(t->cf) / sizeof(t->cf[0])))
    {
      bad(t, op, "%s", "ifc nested deeper than this layer keeps");
      return;
    }
    s0 = src_scalar(t, a[0]);
    s1 = src_scalar(t, a[1]);
    if (!s0 || !s1)
    {
      return;
    }
    cond = op2(t, cmp[ctrl], t->tBool, s0, s1);
    thenL = id(t);
    t->cf[t->depth].elseL = id(t);
    t->cf[t->depth].mergeL = id(t);
    t->cf[t->depth].hadElse = 0;
    t->cf[t->depth].loopL = 0;
    INS(t, &t->body, SpvOpSelectionMerge, t->cf[t->depth].mergeL, 0);
    INS(t, &t->body, SpvOpBranchConditional, cond, thenL, t->cf[t->depth].elseL);
    label(t, thenL);
    t->depth++;
    return;
  }
  case 0x2A: // else
    if (t->depth <= 0 || t->cf[t->depth - 1].hadElse || t->cf[t->depth - 1].loopL)
    {
      bad(t, op, "%s", "an else with no open ifc");
      return;
    }
    INS(t, &t->body, SpvOpBranch, t->cf[t->depth - 1].mergeL);
    label(t, t->cf[t->depth - 1].elseL);
    t->cf[t->depth - 1].hadElse = 1;
    return;
  case 0x2B: // endif
    if (t->depth <= 0 || t->cf[t->depth - 1].loopL)
    {
      bad(t, op, "%s", "an endif with no open ifc");
      return;
    }
    t->depth--;
    INS(t, &t->body, SpvOpBranch, t->cf[t->depth].mergeL);
    if (!t->cf[t->depth].hadElse)
    {
      label(t, t->cf[t->depth].elseL);
      INS(t, &t->body, SpvOpBranch, t->cf[t->depth].mergeL);
    }
    label(t, t->cf[t->depth].mergeL);
    return;
  case 0x26: // rep i#: the body as many times as the literal says
  {
    u32 num = REG_NUM(a[0]), bodyL, testL, cond;

    if (num >= 16u || !(t->defiMask & (1u << num)))
    {
      bad(t, op, "%s", "a rep whose count is not a literal of the program");
      return;
    }
    if (t->depth >= (int)(sizeof(t->cf) / sizeof(t->cf[0])))
    {
      bad(t, op, "%s", "a rep nested deeper than this layer keeps");
      return;
    }
    memset(&t->cf[t->depth], 0, sizeof(t->cf[0]));
    t->cf[t->depth].count = fn_var(t);
    t->cf[t->depth].loopL = id(t);
    t->cf[t->depth].contL = id(t);
    t->cf[t->depth].mergeL = id(t);
    store(t, t->cf[t->depth].count, v4_zero(t));
    testL = id(t);
    bodyL = id(t);
    INS(t, &t->body, SpvOpBranch, t->cf[t->depth].loopL);
    label(t, t->cf[t->depth].loopL);
    INS(t, &t->body, SpvOpLoopMerge, t->cf[t->depth].mergeL, t->cf[t->depth].contL, 0);
    INS(t, &t->body, SpvOpBranch, testL);
    label(t, testL);
    cond = op2(t, SpvOpFOrdLessThan, t->tBool, extract(t, load(t, t->tV4, t->cf[t->depth].count), 0),
               kf(t, (float)(t->defi[num] & 0xFFu)));
    INS(t, &t->body, SpvOpBranchConditional, cond, bodyL, t->cf[t->depth].mergeL);
    label(t, bodyL);
    t->depth++;
    return;
  }
  case 0x27: // endrep
  {
    u32 one;

    if (t->depth <= 0 || !t->cf[t->depth - 1].loopL)
    {
      bad(t, op, "%s", "an endrep with no open rep");
      return;
    }
    t->depth--;
    INS(t, &t->body, SpvOpBranch, t->cf[t->depth].contL);
    label(t, t->cf[t->depth].contL);
    one = splat(t, kf(t, 1.0f));
    store(t, t->cf[t->depth].count, op2(t, SpvOpFAdd, t->tV4, load(t, t->tV4, t->cf[t->depth].count), one));
    INS(t, &t->body, SpvOpBranch, t->cf[t->depth].loopL);
    label(t, t->cf[t->depth].mergeL);
    return;
  }
  case 0x2C: // break
  case 0x2D: // breakc: out of the loop around it
  {
    static const u32 cmp[7] = { 0, SpvOpFOrdGreaterThan, SpvOpFOrdEqual, SpvOpFOrdGreaterThanEqual,
                                SpvOpFOrdLessThan, SpvOpFUnordNotEqual, SpvOpFOrdLessThanEqual };
    u32 nextL;
    int at = t->depth - 1;

    while (at >= 0 && !t->cf[at].loopL)
    {
      at--;
    }
    if (at < 0 || (op == 0x2D && (ctrl < 1u || ctrl > 6u)))
    {
      bad(t, op, "%s", "a break outside a rep, or with a comparison this layer does not know");
      return;
    }
    if (op == 0x2D)
    {
      s0 = src_scalar(t, a[0]);
      s1 = src_scalar(t, a[1]);
      if (!s0 || !s1)
      {
        return;
      }
      s0 = op2(t, cmp[ctrl], t->tBool, s0, s1);
      nextL = id(t);
      INS(t, &t->body, SpvOpBranchConditional, s0, t->cf[at].mergeL, nextL);
    }
    else
    {
      nextL = id(t); // whatever the program has after it: never reached, but a block of its own
      INS(t, &t->body, SpvOpBranch, t->cf[at].mergeL);
    }
    label(t, nextL);
    return;
  }
  case 0x41: // texkill: any masked component < 0
    if (t->info)
    {
      t->info->kills = 1;
    }
  {
    u32 w = a[0], v, lt, mask = DST_MASK(a[0]), k, any = 0;

    if (t->stage != VK_SPIRV_PS)
    {
      bad(t, op, "%s", "texkill outside a pixel shader");
      return;
    }
    v = reg_value(t, REG_TYPE(w), REG_NUM(w));
    if (!v)
    {
      return;
    }
    lt = op2(t, SpvOpFOrdLessThan, t->tB4, v, v4_zero(t));
    if (!mask)
    {
      mask = 0xFu;
    }
    for (k = 0; k < 4u; k++)
    {
      if (mask & (1u << k))
      {
        u32 b = id(t);

        INS(t, &t->body, SpvOpCompositeExtract, t->tBool, b, lt, k);
        any = any ? op2(t, SpvOpLogicalOr, t->tBool, any, b) : b;
      }
    }
    kill_if(t, any);
    return;
  }
  case 0x42: // texld
  case 0x5D: // texldd
  case 0x5F: // texldl
    sample(t, op, ctrl, a, n);
    return;
  case 0x50: // cnd: s0 > 0.5 ? s1 : s2
  case 0x58: // cmp: s0 >= 0 ? s1 : s2
    s0 = src(t, a[1]);
    s1 = src(t, a[2]);
    s2 = src(t, a[3]);
    if (s0 && s1 && s2)
    {
      if (op == 0x50)
      {
        write_dst(t, a[0], cmp_select(t, SpvOpFOrdGreaterThan, s0, splat(t, kf(t, 0.5f)), s1, s2));
      }
      else
      {
        write_dst(t, a[0], cmp_select(t, SpvOpFOrdGreaterThanEqual, s0, v4_zero(t), s1, s2));
      }
    }
    return;
  case 0x5A: // dp2add: dot(s0.xy, s1.xy) + s2.x
    s0 = src(t, a[1]);
    s1 = src(t, a[2]);
    s2 = src_scalar(t, a[3]);
    if (s0 && s1 && s2)
    {
      write_dst(t, a[0], splat(t, op2(t, SpvOpFAdd, t->tF, dot_n(t, s0, s1, 2), s2)));
    }
    return;
  case 0x5B: // dsx
  case 0x5C: // dsy
    if (t->stage != VK_SPIRV_PS)
    {
      bad(t, op, "%s", "a derivative outside a pixel shader");
      return;
    }
    s0 = src(t, a[1]);
    if (s0)
    {
      write_dst(t, a[0], op1(t, op == 0x5B ? SpvOpDPdx : SpvOpDPdy, t->tV4, s0));
    }
    return;
  default:
  {
    char msg[64];

    snprintf(msg, sizeof(msg), "opcode %u (%s)", (unsigned)op, vk_spirv_op_name(op));
    bad(t, op, "%s is not translated", msg);
    return;
  }
  }
}

// How many operand words an instruction carries. SM 2+ tokens say it themselves.
static int operand_words(u32 token, u32 sm, u32* n)
{
  if (sm < 20u)
  {
    return 0;
  }
  *n = TOK_LEN(token);
  return 1;
}

// Frees the memory allocated for the buffer's content and resets the buffer's size and capacity.
static void wfree(struct wbuf* b)
{
  free(b->w);
  b->w = NULL;
  b->n = b->cap = 0;
}

// IW4x-32: the names in the constant table the game's compiler left in a comment (D3DXSHADER_CONSTANTTABLE:
// size, creator, version, count, offset of { name, set, register, registers, .., type, default }).
void vk_spirv_roles(const u32* code, u32 words, struct vk_spirv_roles* out)
{
  u32 at;

  memset(out, 0, sizeof(*out));
  out->sunDir = out->viewProj = out->world = -1;
  for (at = 1; at < words && TOK_OP(code[at]) == 0xFFFEu; at += 1u + ((code[at] >> 16) & 0x7FFFu))
  {
    const u32* t = code + at + 2u;
    const char* b = (const char*)t;
    u32 n = (code[at] >> 16) & 0x7FFFu, bytes, i;

    if (n < 8u || at + 1u + n > words || code[at + 1u] != 0x42415443u) // "CTAB"
    {
      continue;
    }
    bytes = (n - 1u) * 4u;
    for (i = 0; i < t[3] && i < 256u && (u64)t[4] + (i + 1u) * 20u <= bytes; i++)
    {
      const u32* c = (const u32*)(b + t[4] + i * 20u);
      u32 set = c[1] & 0xFFFFu, reg = c[1] >> 16, bit = reg < 16u ? 1u << reg : 0u;
      const char* name = b + c[0];

      if (t[4] % 4u || c[0] >= bytes || !memchr(name, 0, bytes - c[0]))
      {
        break;
      }
      if (set == 3u) // a sampler
      {
        out->rt.sun |= strcmp(name, "shadowmapSamplerSun") == 0 ? bit : 0u;
        out->rt.reflect |= strcmp(name, "reflectionProbeSampler") == 0 ? bit : 0u;
        out->rt.ambient |= strcmp(name, "lightmapSamplerSecondary") == 0 || strcmp(name, "modelLightingSampler") == 0
                             ? bit : 0u;
      }
      else if (set == 2u && reg < VK_SPIRV_CONSTS - 3u) // float registers
      {
        out->sunDir = strcmp(name, "lightPosition") == 0 ? (int)reg : out->sunDir;
        out->viewProj = strcmp(name, "viewProjectionMatrix") == 0 ? (int)reg : out->viewProj;
        out->world = strcmp(name, "worldMatrix") == 0 ? (int)reg : out->world;
        if (strstr(name, "Matrix") && strcmp(name, "worldMatrix") != 0 && strcmp(name, "viewProjectionMatrix") != 0)
        {
          snprintf(out->matrix, sizeof(out->matrix), "%s at c%u", name, reg);
        }
      }
    }
    return;
  }
}

// Translates a D3D9 shader to SPIR-V without shadow samplers or ray tracing.
int vk_spirv_translate(u32 stage, const u32* code, u32 words, u32** spvOut, u32* spvWords,
                       struct vk_spirv_info* info, char* why, size_t whySize)
{
  return vk_spirv_translate_shadow(stage, code, words, 0u, NULL, spvOut, spvWords, info, why, whySize);
}

// Translates a D3D9 shader to SPIR-V, with the given samplers read as shadow maps and optional ray tracing.
int vk_spirv_translate_shadow(u32 stage, const u32* code, u32 words, u32 shadowMask,
                              const struct vk_spirv_rt* rt, u32** spvOut, u32* spvWords,
                              struct vk_spirv_info* info, char* why, size_t whySize)
{
  struct tr* t;
  u32 at, sm, ver, n, i, main, entryLabel, total, nameWords = 0;
  u32* out;
  struct wbuf head = { 0 };
  int ok;

  if (spvOut)
  {
    *spvOut = NULL;
  }
  if (spvWords)
  {
    *spvWords = 0;
  }
  if (info)
  {
    memset(info, 0, sizeof(*info));
    info->badOpcode = 0xFFFFFFFFu;
  }
  if (!code || words < 2u)
  {
    snprintf(why, whySize, "no token stream");
    return 0;
  }
  ver = code[0];
  if ((ver >> 16) != (stage == VK_SPIRV_PS ? 0xFFFFu : 0xFFFEu))
  {
    snprintf(why, whySize, "the version token names the other stage");
    return 0;
  }
  sm = ((ver >> 8) & 0xFFu) * 10u + (ver & 0xFFu);
  if (info)
  {
    info->sm = sm;
  }
  if (sm != 30u)
  {
    // the SM 2.0 register files (t#, oPos, oT#, oD#) and their implicit declarations are not connected
    snprintf(why, whySize, "shader model %u.%u is not translated (3.0 is)", sm / 10u, sm % 10u);
    return 0;
  }
  t = calloc(1, sizeof(*t));
  if (!t)
  {
    snprintf(why, whySize, "out of memory");
    return 0;
  }
  t->shadowMask = shadowMask;
  t->stage = stage;
  t->info = info;
  t->next = 1;
  if (rt && stage == VK_SPIRV_PS)
  {
    // IW4x-32: the traced lighting functions come first, with the ids they were compiled with
    t->rtOn = 1;
    t->rt = *rt;
    t->next = RTX_BOUND;
    t->glsl = RTX_GLSL;
    for (i = 0; i < sizeof(rtx_deco) / 4u; i++)
    {
      put(t, &t->deco, rtx_deco[i]);
    }
    for (i = 0; i < sizeof(rtx_types) / 4u; i++)
    {
      put(t, &t->types, rtx_types[i]);
    }
    for (i = 0; i < sizeof(rtx_iface) / 4u; i++)
    {
      t->iface[t->nIface++] = rtx_iface[i];
    }
  }
  else
  {
    t->glsl = id(t);
  }
  make_types(t);

  // pre-pass: dcl and def
  for (at = 1; at < words && !t->bad;)
  {
    u32 tok = code[at], op = TOK_OP(tok);

    if (op == 0xFFFFu)
    {
      break;
    }
    if (op == 0xFFFEu)
    {
      at += 1u + ((tok >> 16) & 0x7FFFu);
      continue;
    }
    if (!operand_words(tok, sm, &n) || at + 1u + n > words)
    {
      bad(t, op, "%s", "an instruction that runs past the program");
      break;
    }
    if (op == 0x1Fu)
    {
      declare(t, code + at + 1u, n);
    }
    else if (op == 0x51u && n == 5u)
    {
      u32 reg = code[at + 1u], num = REG_NUM(reg);

      if (REG_TYPE(reg) == D3D_RT_CONST && num < VK_SPIRV_CONSTS)
      {
        t->defMask[num >> 5] |= 1u << (num & 31u);
        memcpy(t->defVal[num], code + at + 2u, 16);
      }
    }
    at += 1u + n;
  }

  // the function
  main = id(t);
  entryLabel = id(t);
  if (t->rtOn && !t->bad)
  {
    t->pInV4 = t->pInV4 ? t->pInV4 : ptr_type(t, SC_INPUT, t->tV4);
    t->fragCoord = global_var(t, t->pInV4, SC_INPUT);
    decorate(t, t->fragCoord, DEC_BUILTIN, BI_FRAGCOORD);
    INS(t, &t->body, SpvOpFunctionCall, t->tVoid, id(t), RTX_FN_SETUP, load(t, t->tV4, t->fragCoord));
    if (t->rt.history)
    {
      INS(t, &t->body, SpvOpFunctionCall, t->tVoid, id(t), RTX_FN_HISTORY, load(t, t->tV4, t->fragCoord));
    }
  }
  for (at = 1; at < words && !t->bad;)
  {
    u32 tok = code[at], op = TOK_OP(tok);

    if (op == 0xFFFFu)
    {
      break;
    }
    if (op == 0xFFFEu)
    {
      at += 1u + ((tok >> 16) & 0x7FFFu);
      continue;
    }
    operand_words(tok, sm, &n);
    if ((tok >> 28) & 1u)
    {
      bad(t, op, "%s", "a predicated instruction is not translated");
      break;
    }
    if ((tok >> 30) & 1u)
    {
      bad(t, op, "%s", "a co-issued (PS 1.x) instruction is not translated");
      break;
    }
    {
      static const u32 empty[5] = { 0, 0, 0, 0, 0 };
      u32 opsNeed = 0;

      // the operand count each opcode reads, so a short instruction is refused rather than read past
      switch (op)
      {
      case 0x00: case 0x1C: case 0x2A: case 0x2B: case 0x2F: case 0x30: case 0x1F: case 0x51: case 0x27: case 0x2C:
        opsNeed = 0;
        break;
      case 0x41: case 0x26:
        opsNeed = 1;
        break;
      case 0x01: case 0x06: case 0x07: case 0x0E: case 0x0F: case 0x13: case 0x22: case 0x23:
      case 0x24: case 0x25: case 0x5B: case 0x5C: case 0x29: case 0x2D:
        opsNeed = 2;
        break;
      case 0x04: case 0x12: case 0x50: case 0x58: case 0x5A:
        opsNeed = 4;
        break;
      case 0x5D:
        opsNeed = 5;
        break;
      case 0x02: case 0x03: case 0x05: case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D:
      case 0x14: case 0x15: case 0x16: case 0x17: case 0x18: case 0x20: case 0x21: case 0x42: case 0x5F:
        opsNeed = 3;
        break;
      default:
        opsNeed = 0; // an opcode with no block below: refused by name, not by operand count
        break;
      }
      if (n < opsNeed)
      {
        bad(t, op, "%s", "an instruction with fewer operands than its opcode reads");
        break;
      }
      {
        u32 nextAt = at + 1u + n;
        int lastBeforeEnd = nextAt < words && TOK_OP(code[nextAt]) == 0xFFFFu;

        instruction(t, op, TOK_CTRL(tok), n ? code + at + 1u : empty, n, lastBeforeEnd);
      }
      if (op != 0x1F && op != 0x51 && op != 0x00 && info)
      {
        info->instructions++;
      }
    }
    at += 1u + n;
  }
  if (!t->bad && (at >= words || TOK_OP(code[at]) != 0xFFFFu))
  {
    bad(t, 0xFFFF, "%s", "no end token");
  }
  if (!t->bad && t->depth != 0)
  {
    bad(t, 0x2B, "%s", "an ifc or rep that never closes");
  }
  if (!t->bad)
  {
    epilogue(t);
    if (t->rtOn && t->rt.history)
    {
      INS(t, &t->body, SpvOpFunctionCall, t->tVoid, id(t), RTX_FN_STORE);
    }
  }
  if (t->bad)
  {
    snprintf(why, whySize, "%s", t->why);
    if (info)
    {
      info->badOpcode = t->badOp;
    }
    ok = 0;
    goto done;
  }

  // assemble: header, capability, ext import, memory model, entry point, execution modes,
  // decorations, types / constants / globals, then the one function
  put(t, &head, 0x07230203u);
  put(t, &head, t->rtOn ? 0x00010500u : 0x00010000u); // ray queries need 1.4; the helper is 1.5
  put(t, &head, 0x00495734u); // generator: "IW4" (unregistered)
  put(t, &head, 0);           // bound, patched below
  put(t, &head, 0);
  INS(t, &head, SpvOpCapability, 1); // Shader
  if (t->rtOn)
  {
    INS(t, &head, SpvOpCapability, 4472); // RayQueryKHR
    INS(t, &head, SpvOpCapability, 50); // ImageQuery: the history images' size
    INS(t, &head, SpvOpCapability, 51); // DerivativeControl: one reflection ray for 2x2 pixels
    INS(t, &head, SpvOpCapability, 5301); // ShaderNonUniform
    INS(t, &head, SpvOpCapability, 5302); // RuntimeDescriptorArray
    INS(t, &head, SpvOpCapability, 5307); // SampledImageArrayNonUniformIndexing
    i = head.n;
    put(t, &head, 0);
    put_str(t, &head, "SPV_KHR_ray_query", &nameWords);
    head.w[i] = ((1u + nameWords) << 16) | SpvOpExtension;
  }
  {
    u32 at0 = head.n;

    put(t, &head, 0);
    put(t, &head, t->glsl);
    put_str(t, &head, "GLSL.std.450", &nameWords);
    head.w[at0] = ((2u + nameWords) << 16) | SpvOpExtInstImport;
  }
  INS(t, &head, SpvOpMemoryModel, 0, 1); // Logical GLSL450
  {
    u32 at0 = head.n;

    put(t, &head, 0);
    put(t, &head, stage == VK_SPIRV_PS ? 4u : 0u); // Fragment / Vertex
    put(t, &head, main);
    put_str(t, &head, "main", &nameWords);
    for (i = 0; i < t->nIface; i++)
    {
      put(t, &head, t->iface[i]);
    }
    head.w[at0] = ((3u + nameWords + t->nIface) << 16) | SpvOpEntryPoint;
  }
  if (stage == VK_SPIRV_PS)
  {
    INS(t, &head, SpvOpExecutionMode, main, 7); // OriginUpperLeft
    if (t->rtOn && t->rt.history)
    {
      INS(t, &head, SpvOpExecutionMode, main, 9); // EarlyFragmentTests: what is hidden must not store
    }
    if (t->depthShadow)
    {
      INS(t, &head, SpvOpExecutionMode, main, 12); // DepthReplacing
    }
  }
  if (t->bad)
  {
    snprintf(why, whySize, "%s", t->why);
    ok = 0;
    goto done;
  }
  total = head.n + t->deco.n + t->types.n + 5u + 2u + t->fvars.n + t->body.n + 1u + 1u +
          (t->rtOn ? (u32)(sizeof(rtx_funcs) / 4u) : 0u);
  out = malloc((size_t)total * 4u);
  if (!out)
  {
    snprintf(why, whySize, "out of memory");
    ok = 0;
    goto done;
  }
  {
    u32 k = 0;

    memcpy(out + k, head.w, head.n * 4u);
    k += head.n;
    if (t->deco.n)
    {
      memcpy(out + k, t->deco.w, t->deco.n * 4u);
      k += t->deco.n;
    }
    memcpy(out + k, t->types.w, t->types.n * 4u);
    k += t->types.n;
    out[k++] = (5u << 16) | SpvOpFunction;
    out[k++] = t->tVoid;
    out[k++] = main;
    out[k++] = 0;
    out[k++] = t->tFn;
    out[k++] = (2u << 16) | SpvOpLabel;
    out[k++] = entryLabel;
    if (t->fvars.n)
    {
      memcpy(out + k, t->fvars.w, t->fvars.n * 4u);
      k += t->fvars.n;
    }
    if (t->body.n)
    {
      memcpy(out + k, t->body.w, t->body.n * 4u);
      k += t->body.n;
    }
    out[k++] = (1u << 16) | SpvOpReturn;
    out[k++] = (1u << 16) | SpvOpFunctionEnd;
    if (t->rtOn)
    {
      memcpy(out + k, rtx_funcs, sizeof(rtx_funcs));
      k += (u32)(sizeof(rtx_funcs) / 4u);
    }
    out[3] = t->next; // the id bound
    if (spvOut)
    {
      *spvOut = out;
    }
    else
    {
      free(out);
    }
    if (spvWords)
    {
      *spvWords = k;
    }
  }
  ok = 1;
  if (why && whySize)
  {
    why[0] = 0;
  }

done:
  wfree(&head);
  wfree(&t->ent);
  wfree(&t->deco);
  wfree(&t->types);
  wfree(&t->fvars);
  wfree(&t->body);
  free(t);
  return ok;
}
