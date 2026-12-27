/* hw.h for running audio.c on the build machine: see tools/checksound.py */
#ifndef HW_H
#define HW_H
#include <stdint.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32;
typedef int8_t s8; typedef int16_t s16; typedef int32_t s32;
extern u16 regs[256]; extern u32 ptrs[4];
#define REG(o) regs[(o) >> 1]
#define REGP(o) ptrs[((o) - 0xa0) >> 4]
#define MULU(a, b) ((u32)(u16)(a) * (u16)(b))
#endif
