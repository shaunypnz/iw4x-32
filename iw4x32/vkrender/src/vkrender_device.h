/* IW4x-32: vkrender_device.h - what the generated answers borrow from the device object.
 *
 * vkrender_answers.inc (and vk_d3d9_stubs.inc) are #included inside vkrender_device.c and call three
 * helpers of it while they pack a call's arguments into argv. They are declared here rather than at
 * the top of the .c because a generated source may be included by any unit that carries the device,
 * and an implicit declaration of a function this file then defines is a type conflict, not a shortcut
 * (C2040, 2026-11-30).
 *
 * What argv holds per parameter is the CALLER's business, not ours: a pointer as it is, a u32/BOOL as
 * its value in a pointer slot, a float as its bits. The types come from the boundary file's own
 * signature, so the packing lives here and the generated answer keeps the caller's spelling.
 */
#ifndef IW4X32_VKRENDER_DEVICE_H
#define IW4X32_VKRENDER_DEVICE_H

#include "vk_win32.h"

/* the bits of a float, in the pointer slot argv carries: a float arrives in an xmm register, so the
 * answer has to NAME it as one and only the packing is ours */
void* vk_d3d9_bits(float value);

/* the two readers of a packed argv, for an answer written by hand in the device object */
u32 vk_d3d9_arg_u32(void** argv, u32 index);
float vk_d3d9_arg_float(void** argv, u32 index);

#endif /* IW4X32_VKRENDER_DEVICE_H */
