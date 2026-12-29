/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Low DRAM the audio DSP can address through bypassed SMMU streams (32-bit physical addresses).
 * Uses camera@9b300000 and camera-2@9bb00000 (8 MiB each, no-map inside PIL_Reserved; Sm8750Camera
 * allocates its buffers from XNU). This leaves cdsp@9d200000 (25 MiB) whole for PianoCdsp PAS.
 * Define SM8750_DSP_MEMORY_CDSP_CARVEOUT=1 to restore the legacy CDSP split with CDSP off. */
#ifndef SM8750_DSP_MEMORY_H
#define SM8750_DSP_MEMORY_H

#ifndef SM8750_DSP_MEMORY_CDSP_CARVEOUT
#define SM8750_DSP_MEMORY_CDSP_CARVEOUT 0
#endif

#if SM8750_DSP_MEMORY_CDSP_CARVEOUT
#define SM8750_DSP_MEMORY_BASE 0x9d200000ull      /* the CDSP carveout */
#define SM8750_DSP_MEMORY_BYTES 0x1900000ull      /* 25 MiB */

#define SM8750_DSP_MEMORY_SENSORS 0x9d200000ull   /* Sm8750Sensors: the FastRPC arena (SSR_ARENA_BYTES) */
#define SM8750_DSP_MEMORY_SENSORS_BYTES 0x800000ull
#define SM8750_DSP_MEMORY_AUDIO 0x9da00000ull     /* the audio slice */
#define SM8750_DSP_MEMORY_AUDIO_BYTES 0x1000000ull
#define SM8750_DSP_MEMORY_SPARE 0x9ea00000ull     /* unassigned */
#define SM8750_DSP_MEMORY_SPARE_BYTES 0x100000ull
#else
#define SM8750_DSP_MEMORY_BASE 0x9b300000ull      /* camera@9b300000 + camera-2@9bb00000 */
#define SM8750_DSP_MEMORY_BYTES 0x1000000ull      /* 16 MiB */

#define SM8750_DSP_MEMORY_SENSORS 0x9b300000ull   /* Sm8750Sensors: the FastRPC arena (SSR_ARENA_BYTES) */
#define SM8750_DSP_MEMORY_SENSORS_BYTES 0x800000ull
#define SM8750_DSP_MEMORY_AUDIO 0x9bb00000ull     /* camera-2: reserved audio slice */
#define SM8750_DSP_MEMORY_AUDIO_BYTES 0x800000ull
#define SM8750_DSP_MEMORY_SPARE 0x0ull            /* no spare: both 8 MiB carveouts are assigned */
#define SM8750_DSP_MEMORY_SPARE_BYTES 0x0ull
#endif

#endif
