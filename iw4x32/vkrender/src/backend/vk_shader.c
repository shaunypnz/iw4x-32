// IW4x-32: vk_shader.c - the front end's D3D9 programs, one record per distinct byte code, and their
// SPIR-V modules on the loader's own Vulkan device (phase 5.1c). See vk_shader.h.
//
// The translation itself is src/backend/vk_spirv.c (pure, host-testable: tests/test_vk_spirv.c runs
// every program of the game's own fastfiles through it and spirv-val). This file is the cache in
// front of it, the run's census of what the front end hands over, and the module on the device.
//

#include "vk_shader.h"

#include "vk_res.h"
#include "vk_rtx.h"

#include "vk_sys.h" // IW4x-32 step 2: the lock on both lines (vk_port.h here, POSIX there)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VK_SH_MAX 8192u        // distinct programs kept (a menu run measured ~2000)
#define VK_SH_BIND_MAX 65536u  // objects bound since the last reset (a menu run creates ~4500)
#define VK_SH_MAX_WORDS 65536u // the largest program read: a stream that never closes is refused

static struct vk_shader_prog* g_progs[VK_SH_MAX];
static u32 g_progCount;
static u32 g_creates;   // Create*Shader calls answered
static u32 g_refused;   // distinct programs the translator refused at create
static u32 g_converted; // modules made at a draw
static u32 g_failed;    // draw-time conversions that failed
static u32 g_notPrograms; // create calls whose buffer was not a program of the stage
static u32 g_opSeen[128], g_opCode[128], g_opCount; // opcode census over distinct programs
static u32 g_dclSeen[16]; // dcl usages, per D3DDECLUSAGE
static u32 g_smSeen[8], g_smCount;
static u64 g_bytes;
static pthread_mutex_t g_shLock = PTHREAD_MUTEX_INITIALIZER; // never held across a driver call

// The object the engine holds -> the record of its byte code: open addressing on the pointer, because
// the object itself belongs to vk_d3d9.c and its layout is what the engine's Release walks.
static const void* g_bindObj[VK_SH_BIND_MAX];
static struct vk_shader_prog* g_bindProg[VK_SH_BIND_MAX];
static u32 g_bindCount, g_bindOverflows;

static struct vk_shader_prog* g_nullPs;

// Returns the count of created shader programs.
u32 vk_shader_programs(void)
{
  return g_creates;
}
// Returns the total count of distinct shader programs currently loaded.
u32 vk_shader_distinct(void)
{
  return g_progCount;
}
// Returns the value of the global variable g_converted.
u32 vk_shader_converted(void)
{
  return g_converted;
}
// Returns the count of shader compilation failures recorded in the global variable.
u32 vk_shader_failures(void)
{
  return g_failed;
}
// Returns how many shaders could not be translated.
u32 vk_shader_refused(void)
{
  return g_refused;
}
// Returns the count of converted shader modules.
u32 vk_shader_modules(void)
{
  return g_converted;
}

// Releases memory for all stored shader programs and resets various global counters and state variables.
void vk_shader_reset(void)
{
  u32 i;

  pthread_mutex_lock(&g_shLock);
  for (i = 0; i < g_progCount; i++)
  {
    free(g_progs[i]->code);
    free(g_progs[i]);
    g_progs[i] = NULL;
  }
  g_progCount = g_creates = g_refused = g_converted = g_failed = g_notPrograms = 0;
  g_opCount = g_smCount = 0;
  g_bytes = 0;
  g_bindCount = g_bindOverflows = 0;
  g_nullPs = NULL;
  memset(g_dclSeen, 0, sizeof(g_dclSeen));
  memset((void*)g_bindObj, 0, sizeof(g_bindObj)); // C4090 at /W4: memset takes void*, the table is const void*
  memset(g_bindProg, 0, sizeof(g_bindProg));
  pthread_mutex_unlock(&g_shLock);
}

// Computes a unique 64-bit hash value from a shader stage and its tokenized code.
u64 vk_shader_hash(u32 stage, const u32* code, u32 tokens)
{
  u64 h = 0xCBF29CE484222325ull ^ (u64)(stage + 1u);
  u32 i;

  for (i = 0; i < tokens; i++)
  {
    h ^= (u64)code[i];
    h *= 0x100000001B3ull;
  }
  return h;
}

// Formats a 64-bit unsigned integer into a 16-character hexadecimal string.
void vk_shader_hex(u64 v, char* out, size_t outSize)
{
  snprintf(out, outSize, "%016llx", (unsigned long long)v);
}

// Returns a string representing the shader stage name based on the provided stage enumeration value.
const char* vk_shader_stage_name(u32 stage)
{
  return stage == VK_SH_VS ? "vs" : "ps";
}

// Calculates the shader location index from a semantic value.
int vk_shader_location(u32 sem)
{
  return vk_spirv_location(VK_SH_SEM_USAGE(sem), VK_SH_SEM_INDEX(sem));
}

// The optional container the effects layer can put in front of a token stream ("PS  " / "VS  "
// fourcc, four words). Detected, never assumed: a bare stream starts with its version token.
static u32 container_offset(const u32* code)
{
  return (code[0] == 0x20205350u || code[0] == 0x20205356u) ? 4u : 0u;
}

// The program's length from its version token to the `end` closing it, stepping over each
// instruction by the operand count its own token carries (SM 2+). 0 = no end inside the limit.
static u32 program_words(const u32* code)
{
  u32 at = 1u;

  while (at < VK_SH_MAX_WORDS)
  {
    u32 tok = code[at], op = tok & 0xFFFFu;

    if (op == 0xFFFFu)
    {
      return at + 1u;
    }
    at += (op == 0xFFFEu) ? 1u + ((tok >> 16) & 0x7FFFu) : 1u + ((tok >> 24) & 0xFu);
  }
  return 0;
}

// The census of one new program, under the lock.
static void census_locked(const u32* code, u32 words, u32 sm)
{
  u32 at = 1u, i;

  for (i = 0; i < g_smCount && g_smSeen[i] != sm; i++)
  {
  }
  if (i == g_smCount && g_smCount < 8u)
  {
    g_smSeen[g_smCount++] = sm;
  }
  while (at < words)
  {
    u32 tok = code[at], op = tok & 0xFFFFu;

    if (op == 0xFFFFu)
    {
      break;
    }
    if (op == 0xFFFEu)
    {
      at += 1u + ((tok >> 16) & 0x7FFFu);
      continue;
    }
    if (op == 0x1Fu && at + 2u < words && (((code[at + 2u] >> 28) & 7u) | ((code[at + 2u] >> 8) & 0x18u)) != 10u)
    {
      g_dclSeen[code[at + 1u] & 0xFu]++;
    }
    for (i = 0; i < g_opCount && g_opCode[i] != op; i++)
    {
    }
    if (i == g_opCount && g_opCount < 128u)
    {
      g_opCode[g_opCount] = op;
      g_opSeen[g_opCount] = 0;
      g_opCount++;
    }
    if (i < g_opCount)
    {
      g_opSeen[i]++;
    }
    at += 1u + ((tok >> 24) & 0xFu);
  }
}

// Creates or retrieves a cached shader program structure based on its stage, code, and word count.
static struct vk_shader_prog* make(u32 stage, const u32* code, int builtin)
{
  struct vk_shader_prog* p;
  u32 off, words, i, sm, ver;
  u64 hash;
  char hex[20];
  int ok;

  if (!code)
  {
    return NULL;
  }
  off = container_offset(code);
  code += off;
  ver = code[0];
  pthread_mutex_lock(&g_shLock);
  g_creates++;
  pthread_mutex_unlock(&g_shLock);
  if ((ver >> 16) != (stage == VK_SH_PS ? 0xFFFFu : 0xFFFEu))
  {
    pthread_mutex_lock(&g_shLock);
    g_notPrograms++;
    pthread_mutex_unlock(&g_shLock);
    printf("vkdev shader %s refused at create: its version token %08x names no %s program\n",
           vk_shader_stage_name(stage), (unsigned)ver, vk_shader_stage_name(stage));
    fflush(stdout);
    return NULL;
  }
  words = program_words(code);
  if (!words)
  {
    pthread_mutex_lock(&g_shLock);
    g_notPrograms++;
    pthread_mutex_unlock(&g_shLock);
    printf("vkdev shader %s refused at create: no end token inside %u word(s)\n", vk_shader_stage_name(stage),
           VK_SH_MAX_WORDS);
    fflush(stdout);
    return NULL;
  }
  sm = ((ver >> 8) & 0xFFu) * 10u + (ver & 0xFFu);
  hash = vk_shader_hash(stage, code, words);

  pthread_mutex_lock(&g_shLock);
  for (i = 0; i < g_progCount; i++)
  {
    if (g_progs[i]->hash == hash && g_progs[i]->stage == stage && g_progs[i]->words == words &&
        memcmp(g_progs[i]->code, code, (size_t)words * 4u) == 0)
    {
      p = g_progs[i];
      pthread_mutex_unlock(&g_shLock);
      return p; // the same byte code: the record and its lines exist once
    }
  }
  pthread_mutex_unlock(&g_shLock);

  p = calloc(1, sizeof(*p));
  if (!p)
  {
    return NULL;
  }
  p->code = malloc((size_t)words * 4u);
  if (!p->code)
  {
    free(p);
    return NULL;
  }
  memcpy(p->code, code, (size_t)words * 4u);
  p->stage = stage;
  p->hash = hash;
  p->words = words;
  p->sm = sm;
  p->builtin = builtin;
  // The translator's verdict now, so a program it cannot translate is named at create (the census
  // line says how many). The words are thrown away: the module is made at the first draw.
  vk_spirv_roles(p->code, words, &p->roles);
  ok = vk_spirv_translate(stage, p->code, words, NULL, NULL, &p->info, p->why, sizeof(p->why));
  p->refused = !ok;

  pthread_mutex_lock(&g_shLock);
  for (i = 0; i < g_progCount; i++) // a second thread may have recorded the same program meanwhile
  {
    if (g_progs[i]->hash == hash && g_progs[i]->stage == stage && g_progs[i]->words == words &&
        memcmp(g_progs[i]->code, code, (size_t)words * 4u) == 0)
    {
      struct vk_shader_prog* q = g_progs[i];

      pthread_mutex_unlock(&g_shLock);
      free(p->code);
      free(p);
      return q;
    }
  }
  if (g_progCount >= VK_SH_MAX)
  {
    pthread_mutex_unlock(&g_shLock);
    printf("vkdev shader %s refused at create: the cache holds %u distinct programs already\n",
           vk_shader_stage_name(stage), VK_SH_MAX);
    fflush(stdout);
    free(p->code);
    free(p);
    return NULL;
  }
  g_progs[g_progCount++] = p;
  g_bytes += (u64)words * 4u;
  if (p->refused)
  {
    g_refused++;
  }
  census_locked(p->code, words, sm);
  pthread_mutex_unlock(&g_shLock);

  vk_shader_hex(hash, hex, sizeof(hex));
  printf("vkdev shader %s %s created sm%u %u word(s): %s%s\n", vk_shader_stage_name(stage), hex, sm, words,
         p->refused ? "refused - " : "translates", p->refused ? p->why : "");
  // VKDBG556: the byte code of every program, for offline disassembly - only when IW4X32_VK_SHADER_DUMP is set.
  // IW4x-32 (2026-12-12, live5): on the x64 DLL every printf is ONE console line (vk_port_printf), so the old
  // word-per-printf dump wrote ~100k console lines a menu run once the render thread's lines stopped being
  // dropped, drowning the main thread (the client never joined). Off by default, one line per program when on.
  if (getenv("IW4X32_VK_SHADER_DUMP"))
  {
    char* line = (char*)malloc(64u + (size_t)words * 9u);

    if (line)
    {
      u32 wd;
      int at = snprintf(line, 64, "vkdbg code %s %s", vk_shader_stage_name(stage), hex);

      for (wd = 0; wd < words && at > 0; wd++)
      {
        at += snprintf(line + at, 10, " %08x", p->code[wd]);
      }
      printf("%s\n", line);
      free(line);
    }
  }
  fflush(stdout);
  return p;
}

// Creates a shader program by calling another function with the specified stage and shader code.
struct vk_shader_prog* vk_shader_make(u32 stage, const u32* code)
{
  return make(stage, code, 0);
}

// Creates and returns a static null pixel shader program if one does not already exist.
struct vk_shader_prog* vk_shader_null_ps(void)
{
  static const u32 empty[2] = { 0xFFFF0300u, 0x0000FFFFu }; // ps_3_0, end

  if (!g_nullPs)
  {
    g_nullPs = make(VK_SH_PS, empty, 1);
  }
  return g_nullPs;
}

// Calculates a unique slot index from a given object pointer to bind a shader resource.
static u32 bind_slot(const void* obj)
{
  uintptr_t v = (uintptr_t)obj;

  return (u32)((v >> 4) ^ (v >> 16)) & (VK_SH_BIND_MAX - 1u);
}

// Binds a shader object to a program, returning early if a slot is found or incrementing an overflow counter
// otherwise.
void vk_shader_bind(void* shaderObject, struct vk_shader_prog* p)
{
  u32 s, n;

  if (!shaderObject)
  {
    return;
  }
  pthread_mutex_lock(&g_shLock);
  s = bind_slot(shaderObject);
  for (n = 0; n < VK_SH_BIND_MAX; n++, s = (s + 1u) & (VK_SH_BIND_MAX - 1u))
  {
    if (g_bindObj[s] == shaderObject || !g_bindObj[s])
    {
      if (!g_bindObj[s])
      {
        g_bindCount++;
      }
      g_bindObj[s] = shaderObject;
      g_bindProg[s] = p; // a reused object slot is rebound; NULL = a create this layer refused
      pthread_mutex_unlock(&g_shLock);
      return;
    }
  }
  g_bindOverflows++;
  pthread_mutex_unlock(&g_shLock);
}

// Retrieves a shader program pointer given a shader object pointer, checking for existing bindings.
struct vk_shader_prog* vk_shader_of(const void* shaderObject)
{
  u32 s, n;
  struct vk_shader_prog* p = NULL;

  if (!shaderObject)
  {
    return NULL;
  }
  pthread_mutex_lock(&g_shLock);
  s = bind_slot(shaderObject);
  for (n = 0; n < VK_SH_BIND_MAX && g_bindObj[s]; n++, s = (s + 1u) & (VK_SH_BIND_MAX - 1u))
  {
    if (g_bindObj[s] == shaderObject)
    {
      p = g_bindProg[s];
      break;
    }
  }
  pthread_mutex_unlock(&g_shLock);
  return p;
}

// IW4x-32: the module of a pixel shader for a draw with depth textures on the samplers of `mask`, and with
// the light of the effects of `rt` (VK_RTX_*) traced.
VkShaderModule vk_shader_convert_shadow(struct vk_shader_prog* p, u32 mask, u32 rt)
{
  struct vk_spirv_rt traced = { 0 };
  struct vk_spirv_info info;
  struct vk_res* res;
  VkDevice dev;
  PFN_vkGetDeviceProcAddr gdpa;
  PFN_vkCreateShaderModule create;
  VkShaderModule m = VK_NULL_HANDLE;
  u32 *spv = NULL, words = 0, i;
  char why[160] = "", hex[20];

  if (!p || (!mask && !rt))
  {
    return vk_shader_convert(p);
  }
  for (i = 0; i < p->shadows; i++) // the draw path is one thread, and it alone writes these
  {
    if (p->shadow[i].mask == mask && p->shadow[i].rt == rt)
    {
      return p->shadow[i].module;
    }
  }
  traced.sun = (rt & VK_RTX_SUN) ? p->roles.rt.sun : 0u;
  traced.ambient = (rt & VK_RTX_AO) ? p->roles.rt.ambient : 0u;
  traced.reflect = (rt & VK_RTX_REFLECT) ? p->roles.rt.reflect : 0u;
  traced.history = (rt & (VK_RTX_HISTORY | VK_RTX_READS)) != 0;
  traced.stores = (rt & VK_RTX_HISTORY) != 0;
  res = vk_res_get();
  dev = res ? vk_res_device_handle(res) : VK_NULL_HANDLE;
  gdpa = res ? vk_res_device_proc_addr(res) : NULL;
  create = (dev && gdpa) ? (PFN_vkCreateShaderModule)gdpa(dev, "vkCreateShaderModule") : NULL;
  if (create && vk_spirv_translate_shadow(p->stage, p->code, p->words, mask, rt ? &traced : NULL, &spv,
                                          &words, &info, why, sizeof(why)))
  {
    VkShaderModuleCreateInfo ci;

    memset(&ci, 0, sizeof(ci));
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = (size_t)words * 4u;
    ci.pCode = spv;
    if (create(dev, &ci, NULL, &m) != VK_SUCCESS)
    {
      m = VK_NULL_HANDLE;
    }
  }
  free(spv);
  if (p->shadows < sizeof(p->shadow) / sizeof(p->shadow[0]))
  {
    p->shadow[p->shadows].mask = mask;
    p->shadow[p->shadows].rt = rt;
    p->shadow[p->shadows].module = m;
    p->shadows++;
  }
  vk_shader_hex(p->hash, hex, sizeof(hex));
  printf("vkdev shader ps %s with depth textures on 0x%x, traced %u: %s\n", hex, mask, rt, m ? "ok" : why[0] ? why : "no module");
  fflush(stdout);
  return m;
}

// Converts a shader program into a Vulkan shader module, returning the handle or VK_NULL_HANDLE upon failure.
VkShaderModule vk_shader_convert(struct vk_shader_prog* p)
{
  char hex[20];
  u32* spv = NULL;
  u32 words = 0;
  VkShaderModule m = VK_NULL_HANDLE;
  int ok;

  if (!p)
  {
    return VK_NULL_HANDLE;
  }
  pthread_mutex_lock(&g_shLock);
  if (p->converted)
  {
    m = p->module;
    pthread_mutex_unlock(&g_shLock);
    return m;
  }
  p->converted = 1; // the draw path is one thread; a second asker sees the verdict, not a retry
  pthread_mutex_unlock(&g_shLock);

  vk_shader_hex(p->hash, hex, sizeof(hex));
  ok = vk_spirv_translate(p->stage, p->code, p->words, &spv, &words, &p->info, p->why, sizeof(p->why));
  if (ok)
  {
    struct vk_res* res = vk_res_get();
    VkDevice dev = res ? vk_res_device_handle(res) : VK_NULL_HANDLE;
    PFN_vkGetDeviceProcAddr gdpa = res ? vk_res_device_proc_addr(res) : NULL;
    PFN_vkCreateShaderModule create =
        (dev && gdpa) ? (PFN_vkCreateShaderModule)gdpa(dev, "vkCreateShaderModule") : NULL;

    if (!create)
    {
      snprintf(p->why, sizeof(p->why), "no Vulkan device to make the module on (%s)",
               res ? "no vkCreateShaderModule" : vk_res_why());
      ok = 0;
    }
    else
    {
      VkShaderModuleCreateInfo ci;
      VkResult r;

      memset(&ci, 0, sizeof(ci));
      ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      ci.codeSize = (size_t)words * 4u;
      ci.pCode = spv;
      r = create(dev, &ci, NULL, &m);
      if (r != VK_SUCCESS)
      {
        snprintf(p->why, sizeof(p->why), "vkCreateShaderModule answered %d", (int)r);
        m = VK_NULL_HANDLE;
        ok = 0;
      }
    }
  }
  free(spv);

  pthread_mutex_lock(&g_shLock);
  p->module = m;
  p->spvWords = ok ? words : 0;
  if (ok)
  {
    g_converted++;
  }
  else
  {
    g_failed++;
  }
  pthread_mutex_unlock(&g_shLock);
  if (ok)
  {
    printf("vkdev shader %s %s -> spirv ok %u word(s) module %llx%s - %u instruction(s), inputs 0x%x "
           "samplers 0x%x%s\n",
           vk_shader_stage_name(p->stage), hex, words, (unsigned long long)(uintptr_t)m,
           p->builtin ? " builtin (no pixel shader bound)" : "", p->info.instructions, p->info.inputMask,
           p->info.samplerMask, p->info.usesConsts ? " constants" : "");
  }
  else
  {
    printf("vkdev shader %s %s -> spirv failed %s\n", vk_shader_stage_name(p->stage), hex, p->why);
  }
  fflush(stdout);
  return m;
}

// Returns a string name corresponding to a given usage integer, providing a fallback for unknown values.
static const char* usage_name(u32 usage)
{
  static const char* const names[] = { "position", "blendweight", "blendindices", "normal", "psize",
                                       "texcoord", "tangent", "binormal", "tessfactor", "positiont",
                                       "color", "fog", "depth", "sample" };

  return usage < sizeof(names) / sizeof(names[0]) ? names[usage] : "unknown";
}

// Prints a summary of shader operations and module statistics to standard output.
void vk_shader_report(void)
{
  u32 i, j, order[128];

  pthread_mutex_lock(&g_shLock);
  for (i = 0; i < g_opCount; i++)
  {
    order[i] = i;
  }
  for (i = 0; i < g_opCount; i++) // biggest first: the front end's real instruction mix
  {
    for (j = i + 1u; j < g_opCount; j++)
    {
      if (g_opSeen[order[j]] > g_opSeen[order[i]])
      {
        u32 x = order[i];

        order[i] = order[j];
        order[j] = x;
      }
    }
  }
  for (i = 0; i < g_opCount; i++)
  {
    printf("vkdev d3d9 op %s 0x%02X calls %u\n", vk_spirv_op_name(g_opCode[order[i]]), (unsigned)g_opCode[order[i]],
           g_opSeen[order[i]]);
  }
  for (i = 0; i < 16u; i++)
  {
    if (g_dclSeen[i])
    {
      printf("vkdev d3d9 dcl %s calls %u\n", usage_name(i), g_dclSeen[i]);
    }
  }
  for (i = 0; i < g_smCount; i++)
  {
    printf("vkdev d3d9 sm %u.%u\n", g_smSeen[i] / 10u, g_smSeen[i] % 10u);
  }
  printf("vkdev shader census creates %u distinct %u read %u refused %u converted %u failed %u modules %u "
         "objects %u%s not_programs %u word(s) %llu\n",
         g_creates, g_progCount, g_progCount - g_refused, g_refused, g_converted, g_failed, g_converted,
         g_bindCount, g_bindOverflows ? " bind_overflow" : "", g_notPrograms,
         (unsigned long long)(g_bytes / 4u));
  fflush(stdout);
  pthread_mutex_unlock(&g_shLock);
}
