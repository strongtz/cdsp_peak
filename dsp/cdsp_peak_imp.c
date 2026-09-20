// SPDX-License-Identifier: BSD-3-Clause-Clear

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <hexagon_types.h>
#include <hexagon_protos.h>
#include <hvx_hexagon_protos.h>
#include <HAP_perf.h>
#include <HAP_compute_res.h>
#include <qurt.h>

#include "AEEStdErr.h"
#include "cdsp_peak.h"

#pragma weak qurt_pmu_enable
#pragma weak qurt_pmu_set
#pragma weak qurt_pmu_get
#pragma weak qurt_pmu_get_pmucnt
#pragma weak qurt_user_dma_dmsyncht

#ifndef CDSP_PEAK_ARCH
#error "CDSP_PEAK_ARCH must be defined by the DSP build flags"
#endif
#define CDSP_PEAK_KERNEL_FP32 0
#define CDSP_PEAK_KERNEL_FP16 1
#define CDSP_PEAK_KERNEL_INT8_FIXED 2
#define CDSP_PEAK_KERNEL_INT8_ADD_FIXED 3
#define CDSP_PEAK_KERNEL_QF16 4
#define CDSP_PEAK_KERNEL_QF32 5

struct cdsp_peak_state {
   uint64_t timer_overhead;
};

static struct cdsp_peak_state g_state;

static inline uint64_t read_cycles(void)
{
   uint64_t cycles;
   __asm__ volatile("%0 = c15:14" : "=r"(cycles));
   return cycles;
}

static uint64_t measure_timer_overhead(void)
{
   uint64_t best = UINT64_MAX;

   for (int i = 0; i < 128; ++i) {
      uint64_t start = read_cycles();
      uint64_t end = read_cycles();
      uint64_t delta = end - start;

      if (delta < best)
         best = delta;
   }

   return best == UINT64_MAX ? 0 : best;
}

static inline uint64_t elapsed_cycles(uint64_t start, uint64_t end)
{
   uint64_t delta = end - start;

   return delta > g_state.timer_overhead ? delta - g_state.timer_overhead : delta;
}

static inline HVX_Vector splat_u32(uint32_t value)
{
   return Q6_V_vsplat_R((int)value);
}

#define KEEP_VECTORS4(a, b, c, d) \
   __asm__ volatile("" : "+v"(a), "+v"(b), "+v"(c), "+v"(d))

static uint64_t checksum_vector(HVX_Vector value)
{
   uint32_t words[sizeof(HVX_Vector) / sizeof(uint32_t)] __attribute__((aligned(128)));
   uint64_t sum = 0xcbf29ce484222325ULL;

   *(HVX_Vector *)words = value;
   for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
      sum ^= (uint64_t)words[i] + ((uint64_t)i << 32);
      sum *= 0x100000001b3ULL;
   }

   return sum;
}

static uint64_t checksum_accumulators(HVX_Vector a0, HVX_Vector a1, HVX_Vector a2,
                                      HVX_Vector a3, HVX_Vector a4, HVX_Vector a5,
                                      HVX_Vector a6, HVX_Vector a7)
{
   HVX_Vector sum0 = Q6_Vw_vadd_VwVw(a0, a1);
   HVX_Vector sum1 = Q6_Vw_vadd_VwVw(a2, a3);
   HVX_Vector sum2 = Q6_Vw_vadd_VwVw(a4, a5);
   HVX_Vector sum3 = Q6_Vw_vadd_VwVw(a6, a7);
   HVX_Vector sum4 = Q6_Vw_vadd_VwVw(sum0, sum1);
   HVX_Vector sum5 = Q6_Vw_vadd_VwVw(sum2, sum3);
   HVX_Vector sum = Q6_Vw_vadd_VwVw(sum4, sum5);

   return checksum_vector(sum) ^ checksum_vector(a0) ^ checksum_vector(a3) ^
          checksum_vector(a5) ^ checksum_vector(a7);
}

#include "compute_validation.h"

#if CDSP_PEAK_ARCH >= 79
// Native IEEE HVX arithmetic is not part of the older QFloat baseline.
static uint64_t run_fp32_kernel(int iterations, uint64_t *checksum, uint64_t *timing)
{
   HVX_Vector a0 = splat_u32(0x3f800000u);
   HVX_Vector a1 = splat_u32(0x3f810000u);
   HVX_Vector a2 = splat_u32(0x3f820000u);
   HVX_Vector a3 = splat_u32(0x3f830000u);
   HVX_Vector a4 = splat_u32(0x3f840000u);
   HVX_Vector a5 = splat_u32(0x3f850000u);
   HVX_Vector a6 = splat_u32(0x3f860000u);
   HVX_Vector a7 = splat_u32(0x3f870000u);
   const HVX_Vector b0 = splat_u32(0x3f000000u);
   const HVX_Vector b1 = splat_u32(0x3f010000u);
   const HVX_Vector b2 = splat_u32(0x3f020000u);
   const HVX_Vector b3 = splat_u32(0x3f030000u);
   const HVX_Vector b4 = splat_u32(0x3f040000u);
   const HVX_Vector b5 = splat_u32(0x3f050000u);
   const HVX_Vector b6 = splat_u32(0x3f060000u);
   const HVX_Vector b7 = splat_u32(0x3f070000u);

   __asm__ volatile("" ::: "memory");
   uint64_t start_us = HAP_perf_get_time_us();
   uint64_t start = read_cycles();
   for (int i = 0; i < iterations; ++i) {
      a0 = Q6_Vsf_vadd_VsfVsf(Q6_Vsf_vmpy_VsfVsf(a0, b0), b0);
      a1 = Q6_Vsf_vadd_VsfVsf(Q6_Vsf_vmpy_VsfVsf(a1, b1), b1);
      a2 = Q6_Vsf_vadd_VsfVsf(Q6_Vsf_vmpy_VsfVsf(a2, b2), b2);
      a3 = Q6_Vsf_vadd_VsfVsf(Q6_Vsf_vmpy_VsfVsf(a3, b3), b3);
      a4 = Q6_Vsf_vadd_VsfVsf(Q6_Vsf_vmpy_VsfVsf(a4, b4), b4);
      a5 = Q6_Vsf_vadd_VsfVsf(Q6_Vsf_vmpy_VsfVsf(a5, b5), b5);
      a6 = Q6_Vsf_vadd_VsfVsf(Q6_Vsf_vmpy_VsfVsf(a6, b6), b6);
      a7 = Q6_Vsf_vadd_VsfVsf(Q6_Vsf_vmpy_VsfVsf(a7, b7), b7);
   }
   uint64_t end = read_cycles();
   uint64_t end_us = HAP_perf_get_time_us();
   timing[0] = start;
   timing[1] = end;
   timing[2] = start_us;
   timing[3] = end_us;
   __asm__ volatile("" ::: "memory");

   if (!verify_accumulators(0, iterations, a0, a1, a2, a3, a4, a5, a6, a7, checksum))
      return UINT64_MAX;
   *checksum = checksum_accumulators(a0, a1, a2, a3, a4, a5, a6, a7);
   return elapsed_cycles(start, end);
}

static uint64_t run_fp16_kernel(int iterations, uint64_t *checksum, uint64_t *timing)
{
   HVX_Vector a0 = splat_u32(0x3c003c00u);
   HVX_Vector a1 = splat_u32(0x3c103c10u);
   HVX_Vector a2 = splat_u32(0x3c203c20u);
   HVX_Vector a3 = splat_u32(0x3c303c30u);
   HVX_Vector a4 = splat_u32(0x3c403c40u);
   HVX_Vector a5 = splat_u32(0x3c503c50u);
   HVX_Vector a6 = splat_u32(0x3c603c60u);
   HVX_Vector a7 = splat_u32(0x3c703c70u);
   // a + a * (-2) toggles sign exactly and stays finite for arbitrarily long runs.
   const HVX_Vector b0 = splat_u32(0xc000c000u);
   const HVX_Vector b1 = splat_u32(0xc000c000u);
   const HVX_Vector b2 = splat_u32(0xc000c000u);
   const HVX_Vector b3 = splat_u32(0xc000c000u);
   const HVX_Vector b4 = splat_u32(0xc000c000u);
   const HVX_Vector b5 = splat_u32(0xc000c000u);
   const HVX_Vector b6 = splat_u32(0xc000c000u);
   const HVX_Vector b7 = splat_u32(0xc000c000u);

   __asm__ volatile("" ::: "memory");
   uint64_t start_us = HAP_perf_get_time_us();
   uint64_t start = read_cycles();
   for (int i = 0; i < iterations; ++i) {
      a0 = Q6_Vhf_vmpyacc_VhfVhfVhf(a0, a0, b0);
      a1 = Q6_Vhf_vmpyacc_VhfVhfVhf(a1, a1, b1);
      a2 = Q6_Vhf_vmpyacc_VhfVhfVhf(a2, a2, b2);
      a3 = Q6_Vhf_vmpyacc_VhfVhfVhf(a3, a3, b3);
      a4 = Q6_Vhf_vmpyacc_VhfVhfVhf(a4, a4, b4);
      a5 = Q6_Vhf_vmpyacc_VhfVhfVhf(a5, a5, b5);
      a6 = Q6_Vhf_vmpyacc_VhfVhfVhf(a6, a6, b6);
      a7 = Q6_Vhf_vmpyacc_VhfVhfVhf(a7, a7, b7);
   }
   uint64_t end = read_cycles();
   uint64_t end_us = HAP_perf_get_time_us();
   timing[0] = start;
   timing[1] = end;
   timing[2] = start_us;
   timing[3] = end_us;
   __asm__ volatile("" ::: "memory");

   if (!verify_accumulators(1, iterations, a0, a1, a2, a3, a4, a5, a6, a7, checksum))
      return UINT64_MAX;
   *checksum = checksum_accumulators(a0, a1, a2, a3, a4, a5, a6, a7);
   return elapsed_cycles(start, end);
}

#endif

static uint64_t run_qf16_kernel(int iterations, uint64_t *checksum, uint64_t *timing)
{
   HVX_Vector a0 = splat_u32(0x3c003c00u);
   HVX_Vector a1 = splat_u32(0x3c103c10u);
   HVX_Vector a2 = splat_u32(0x3c203c20u);
   HVX_Vector a3 = splat_u32(0x3c303c30u);
   HVX_Vector a4 = splat_u32(0x3c403c40u);
   HVX_Vector a5 = splat_u32(0x3c503c50u);
   HVX_Vector a6 = splat_u32(0x3c603c60u);
   HVX_Vector a7 = splat_u32(0x3c703c70u);
   HVX_Vector b0 = splat_u32(0x10001000u);
   HVX_Vector b1 = splat_u32(0x10101010u);
   HVX_Vector b2 = splat_u32(0x10201020u);
   HVX_Vector b3 = splat_u32(0x10301030u);
   HVX_Vector b4 = splat_u32(0x10401040u);
   HVX_Vector b5 = splat_u32(0x10501050u);
   HVX_Vector b6 = splat_u32(0x10601060u);
   HVX_Vector b7 = splat_u32(0x10701070u);
   HVX_Vector acc0 = Q6_V_vzero();
   HVX_Vector acc1 = Q6_V_vzero();
   HVX_Vector acc2 = Q6_V_vzero();
   HVX_Vector acc3 = Q6_V_vzero();
   HVX_Vector acc4 = Q6_V_vzero();
   HVX_Vector acc5 = Q6_V_vzero();
   HVX_Vector acc6 = Q6_V_vzero();
   HVX_Vector acc7 = Q6_V_vzero();

   __asm__ volatile("" ::: "memory");
   uint64_t start_us = HAP_perf_get_time_us();
   uint64_t start = read_cycles();
   for (int i = 0; i < iterations; ++i) {
      KEEP_VECTORS4(a0, a1, a2, a3);
      KEEP_VECTORS4(a4, a5, a6, a7);
      KEEP_VECTORS4(b0, b1, b2, b3);
      KEEP_VECTORS4(b4, b5, b6, b7);

      HVX_Vector prod0 = Q6_Vqf16_vmpy_VhfVhf(a0, b0);
      HVX_Vector prod1 = Q6_Vqf16_vmpy_VhfVhf(a1, b1);
      HVX_Vector prod2 = Q6_Vqf16_vmpy_VhfVhf(a2, b2);
      HVX_Vector prod3 = Q6_Vqf16_vmpy_VhfVhf(a3, b3);
      HVX_Vector prod4 = Q6_Vqf16_vmpy_VhfVhf(a4, b4);
      HVX_Vector prod5 = Q6_Vqf16_vmpy_VhfVhf(a5, b5);
      HVX_Vector prod6 = Q6_Vqf16_vmpy_VhfVhf(a6, b6);
      HVX_Vector prod7 = Q6_Vqf16_vmpy_VhfVhf(a7, b7);

      acc0 = Q6_Vqf16_vadd_Vqf16Vqf16(acc0, prod0);
      acc1 = Q6_Vqf16_vadd_Vqf16Vqf16(acc1, prod1);
      acc2 = Q6_Vqf16_vadd_Vqf16Vqf16(acc2, prod2);
      acc3 = Q6_Vqf16_vadd_Vqf16Vqf16(acc3, prod3);
      acc4 = Q6_Vqf16_vadd_Vqf16Vqf16(acc4, prod4);
      acc5 = Q6_Vqf16_vadd_Vqf16Vqf16(acc5, prod5);
      acc6 = Q6_Vqf16_vadd_Vqf16Vqf16(acc6, prod6);
      acc7 = Q6_Vqf16_vadd_Vqf16Vqf16(acc7, prod7);
   }
   /* Convert while the extended QFloat register state is still live.
    * A plain vector copy/store or a call may discard it on v79+. */
   acc0 = Q6_Vhf_equals_Vqf16(acc0);
   acc1 = Q6_Vhf_equals_Vqf16(acc1);
   acc2 = Q6_Vhf_equals_Vqf16(acc2);
   acc3 = Q6_Vhf_equals_Vqf16(acc3);
   acc4 = Q6_Vhf_equals_Vqf16(acc4);
   acc5 = Q6_Vhf_equals_Vqf16(acc5);
   acc6 = Q6_Vhf_equals_Vqf16(acc6);
   acc7 = Q6_Vhf_equals_Vqf16(acc7);
   uint64_t end = read_cycles();
   uint64_t end_us = HAP_perf_get_time_us();
   timing[0] = start;
   timing[1] = end;
   timing[2] = start_us;
   timing[3] = end_us;
   __asm__ volatile("" ::: "memory");

   if (!verify_accumulators(4, iterations, acc0, acc1, acc2, acc3, acc4, acc5, acc6, acc7, checksum))
      return UINT64_MAX;
   *checksum = checksum_accumulators(acc0, acc1, acc2, acc3, acc4, acc5,
                                     acc6, acc7);
   return elapsed_cycles(start, end);
}

static uint64_t run_qf32_kernel(int iterations, uint64_t *checksum, uint64_t *timing)
{
   HVX_Vector a0 = splat_u32(0x3f800000u);
   HVX_Vector a1 = splat_u32(0x3f810000u);
   HVX_Vector a2 = splat_u32(0x3f820000u);
   HVX_Vector a3 = splat_u32(0x3f830000u);
   HVX_Vector a4 = splat_u32(0x3f840000u);
   HVX_Vector a5 = splat_u32(0x3f850000u);
   HVX_Vector a6 = splat_u32(0x3f860000u);
   HVX_Vector a7 = splat_u32(0x3f870000u);
   HVX_Vector b0 = splat_u32(0x3f000000u);
   HVX_Vector b1 = splat_u32(0x3f010000u);
   HVX_Vector b2 = splat_u32(0x3f020000u);
   HVX_Vector b3 = splat_u32(0x3f030000u);
   HVX_Vector b4 = splat_u32(0x3f040000u);
   HVX_Vector b5 = splat_u32(0x3f050000u);
   HVX_Vector b6 = splat_u32(0x3f060000u);
   HVX_Vector b7 = splat_u32(0x3f070000u);
   HVX_Vector acc0 = Q6_V_vzero();
   HVX_Vector acc1 = Q6_V_vzero();
   HVX_Vector acc2 = Q6_V_vzero();
   HVX_Vector acc3 = Q6_V_vzero();
   HVX_Vector acc4 = Q6_V_vzero();
   HVX_Vector acc5 = Q6_V_vzero();
   HVX_Vector acc6 = Q6_V_vzero();
   HVX_Vector acc7 = Q6_V_vzero();

   __asm__ volatile("" ::: "memory");
   uint64_t start_us = HAP_perf_get_time_us();
   uint64_t start = read_cycles();
   for (int i = 0; i < iterations; ++i) {
      KEEP_VECTORS4(a0, a1, a2, a3);
      KEEP_VECTORS4(a4, a5, a6, a7);
      KEEP_VECTORS4(b0, b1, b2, b3);
      KEEP_VECTORS4(b4, b5, b6, b7);

      HVX_Vector prod0 = Q6_Vqf32_vmpy_VsfVsf(a0, b0);
      HVX_Vector prod1 = Q6_Vqf32_vmpy_VsfVsf(a1, b1);
      HVX_Vector prod2 = Q6_Vqf32_vmpy_VsfVsf(a2, b2);
      HVX_Vector prod3 = Q6_Vqf32_vmpy_VsfVsf(a3, b3);
      HVX_Vector prod4 = Q6_Vqf32_vmpy_VsfVsf(a4, b4);
      HVX_Vector prod5 = Q6_Vqf32_vmpy_VsfVsf(a5, b5);
      HVX_Vector prod6 = Q6_Vqf32_vmpy_VsfVsf(a6, b6);
      HVX_Vector prod7 = Q6_Vqf32_vmpy_VsfVsf(a7, b7);

      acc0 = Q6_Vqf32_vadd_Vqf32Vqf32(acc0, prod0);
      acc1 = Q6_Vqf32_vadd_Vqf32Vqf32(acc1, prod1);
      acc2 = Q6_Vqf32_vadd_Vqf32Vqf32(acc2, prod2);
      acc3 = Q6_Vqf32_vadd_Vqf32Vqf32(acc3, prod3);
      acc4 = Q6_Vqf32_vadd_Vqf32Vqf32(acc4, prod4);
      acc5 = Q6_Vqf32_vadd_Vqf32Vqf32(acc5, prod5);
      acc6 = Q6_Vqf32_vadd_Vqf32Vqf32(acc6, prod6);
      acc7 = Q6_Vqf32_vadd_Vqf32Vqf32(acc7, prod7);
   }
   /* Convert while the extended QFloat register state is still live.
    * A plain vector copy/store or a call may discard it on v79+. */
   acc0 = Q6_Vsf_equals_Vqf32(acc0);
   acc1 = Q6_Vsf_equals_Vqf32(acc1);
   acc2 = Q6_Vsf_equals_Vqf32(acc2);
   acc3 = Q6_Vsf_equals_Vqf32(acc3);
   acc4 = Q6_Vsf_equals_Vqf32(acc4);
   acc5 = Q6_Vsf_equals_Vqf32(acc5);
   acc6 = Q6_Vsf_equals_Vqf32(acc6);
   acc7 = Q6_Vsf_equals_Vqf32(acc7);
   uint64_t end = read_cycles();
   uint64_t end_us = HAP_perf_get_time_us();
   timing[0] = start;
   timing[1] = end;
   timing[2] = start_us;
   timing[3] = end_us;
   __asm__ volatile("" ::: "memory");

   if (!verify_accumulators(5, iterations, acc0, acc1, acc2, acc3, acc4, acc5, acc6, acc7, checksum))
      return UINT64_MAX;
   *checksum = checksum_accumulators(acc0, acc1, acc2, acc3, acc4, acc5,
                                     acc6, acc7);
   return elapsed_cycles(start, end);
}

static uint64_t run_int8_fixed_kernel(int iterations, uint64_t *checksum, uint64_t *timing)
{
   const HVX_Vector a0 = splat_u32(0x01020304u);
   const HVX_Vector a1 = splat_u32(0x05060708u);
   const HVX_Vector a2 = splat_u32(0x090a0b0cu);
   const HVX_Vector a3 = splat_u32(0x0d0e0f10u);
   const HVX_Vector a4 = splat_u32(0x11121314u);
   const HVX_Vector a5 = splat_u32(0x15161718u);
   const HVX_Vector a6 = splat_u32(0x191a1b1cu);
   const HVX_Vector a7 = splat_u32(0x1d1e1f20u);
   HVX_Vector acc0 = Q6_V_vzero();
   HVX_Vector acc1 = Q6_V_vzero();
   HVX_Vector acc2 = Q6_V_vzero();
   HVX_Vector acc3 = Q6_V_vzero();
   HVX_Vector acc4 = Q6_V_vzero();
   HVX_Vector acc5 = Q6_V_vzero();
   HVX_Vector acc6 = Q6_V_vzero();
   HVX_Vector acc7 = Q6_V_vzero();
   const HVX_Vector b0 = splat_u32(0x01010101u);
   const HVX_Vector b1 = splat_u32(0x02020202u);
   const HVX_Vector b2 = splat_u32(0x03030303u);
   const HVX_Vector b3 = splat_u32(0x04040404u);
   const HVX_Vector b4 = splat_u32(0x05050505u);
   const HVX_Vector b5 = splat_u32(0x06060606u);
   const HVX_Vector b6 = splat_u32(0x07070707u);
   const HVX_Vector b7 = splat_u32(0x08080808u);

   __asm__ volatile("" ::: "memory");
   uint64_t start_us = HAP_perf_get_time_us();
   uint64_t start = read_cycles();
   for (int i = 0; i < iterations; ++i) {
      acc0 = Q6_Vw_vrmpyacc_VwVubVb(acc0, a0, b0);
      acc1 = Q6_Vw_vrmpyacc_VwVubVb(acc1, a1, b1);
      acc2 = Q6_Vw_vrmpyacc_VwVubVb(acc2, a2, b2);
      acc3 = Q6_Vw_vrmpyacc_VwVubVb(acc3, a3, b3);
      acc4 = Q6_Vw_vrmpyacc_VwVubVb(acc4, a4, b4);
      acc5 = Q6_Vw_vrmpyacc_VwVubVb(acc5, a5, b5);
      acc6 = Q6_Vw_vrmpyacc_VwVubVb(acc6, a6, b6);
      acc7 = Q6_Vw_vrmpyacc_VwVubVb(acc7, a7, b7);
   }
   uint64_t end = read_cycles();
   uint64_t end_us = HAP_perf_get_time_us();
   timing[0] = start;
   timing[1] = end;
   timing[2] = start_us;
   timing[3] = end_us;
   __asm__ volatile("" ::: "memory");

   if (!verify_accumulators(2, iterations, acc0, acc1, acc2, acc3, acc4, acc5, acc6, acc7, checksum))
      return UINT64_MAX;
   *checksum = checksum_accumulators(acc0, acc1, acc2, acc3, acc4, acc5,
                                     acc6, acc7);
   return elapsed_cycles(start, end);
}

static uint64_t run_int8_add_fixed_kernel(int iterations, uint64_t *checksum, uint64_t *timing)
{
   HVX_Vector a0 = splat_u32(0x01020304u);
   HVX_Vector a1 = splat_u32(0x05060708u);
   HVX_Vector a2 = splat_u32(0x090a0b0cu);
   HVX_Vector a3 = splat_u32(0x0d0e0f10u);
   HVX_Vector a4 = splat_u32(0x11121314u);
   HVX_Vector a5 = splat_u32(0x15161718u);
   HVX_Vector a6 = splat_u32(0x191a1b1cu);
   HVX_Vector a7 = splat_u32(0x1d1e1f20u);
   HVX_Vector acc0 = Q6_V_vzero();
   HVX_Vector acc1 = Q6_V_vzero();
   HVX_Vector acc2 = Q6_V_vzero();
   HVX_Vector acc3 = Q6_V_vzero();
   HVX_Vector acc4 = Q6_V_vzero();
   HVX_Vector acc5 = Q6_V_vzero();
   HVX_Vector acc6 = Q6_V_vzero();
   HVX_Vector acc7 = Q6_V_vzero();
   HVX_Vector b0 = splat_u32(0x01010101u);
   HVX_Vector b1 = splat_u32(0x02020202u);
   HVX_Vector b2 = splat_u32(0x03030303u);
   HVX_Vector b3 = splat_u32(0x04040404u);
   HVX_Vector b4 = splat_u32(0x05050505u);
   HVX_Vector b5 = splat_u32(0x06060606u);
   HVX_Vector b6 = splat_u32(0x07070707u);
   HVX_Vector b7 = splat_u32(0x08080808u);

   __asm__ volatile("" ::: "memory");
   uint64_t start_us = HAP_perf_get_time_us();
   uint64_t start = read_cycles();
   for (int i = 0; i < iterations; ++i) {
      KEEP_VECTORS4(a0, a1, a2, a3);
      KEEP_VECTORS4(a4, a5, a6, a7);
      KEEP_VECTORS4(b0, b1, b2, b3);
      KEEP_VECTORS4(b4, b5, b6, b7);

      HVX_Vector prod0 = Q6_Vw_vrmpy_VubVb(a0, b0);
      HVX_Vector prod1 = Q6_Vw_vrmpy_VubVb(a1, b1);
      HVX_Vector prod2 = Q6_Vw_vrmpy_VubVb(a2, b2);
      HVX_Vector prod3 = Q6_Vw_vrmpy_VubVb(a3, b3);
      HVX_Vector prod4 = Q6_Vw_vrmpy_VubVb(a4, b4);
      HVX_Vector prod5 = Q6_Vw_vrmpy_VubVb(a5, b5);
      HVX_Vector prod6 = Q6_Vw_vrmpy_VubVb(a6, b6);
      HVX_Vector prod7 = Q6_Vw_vrmpy_VubVb(a7, b7);

      acc0 = Q6_Vw_vadd_VwVw(acc0, prod0);
      acc1 = Q6_Vw_vadd_VwVw(acc1, prod1);
      acc2 = Q6_Vw_vadd_VwVw(acc2, prod2);
      acc3 = Q6_Vw_vadd_VwVw(acc3, prod3);
      acc4 = Q6_Vw_vadd_VwVw(acc4, prod4);
      acc5 = Q6_Vw_vadd_VwVw(acc5, prod5);
      acc6 = Q6_Vw_vadd_VwVw(acc6, prod6);
      acc7 = Q6_Vw_vadd_VwVw(acc7, prod7);
   }
   uint64_t end = read_cycles();
   uint64_t end_us = HAP_perf_get_time_us();
   timing[0] = start;
   timing[1] = end;
   timing[2] = start_us;
   timing[3] = end_us;
   __asm__ volatile("" ::: "memory");

   if (!verify_accumulators(3, iterations, acc0, acc1, acc2, acc3, acc4, acc5, acc6, acc7, checksum))
      return UINT64_MAX;
   *checksum = checksum_accumulators(acc0, acc1, acc2, acc3, acc4, acc5,
                                     acc6, acc7);
   return elapsed_cycles(start, end);
}

static uint64_t checksum_bytes(const uint8_t *data, int len)
{
   uint64_t sum = 0;

   if (len <= 0)
      return 0;

   for (int i = 0; i < len; i += 4096)
      sum += data[i];
   sum += data[len - 1];
   return sum;
}

int cdsp_peak_open(const char *uri, remote_handle64 *handle)
{
   (void)uri;

   g_state.timer_overhead = measure_timer_overhead();
   *handle = (remote_handle64)(uintptr_t)&g_state;
   return AEE_SUCCESS;
}

int cdsp_peak_close(remote_handle64 handle)
{
   (void)handle;
   return AEE_SUCCESS;
}

int cdsp_peak_get_info(remote_handle64 handle, int *arch, int *hvx_bytes,
                       uint64_t *timer_overhead, uint64_t *current_cycles)
{
   (void)handle;

   *arch = CDSP_PEAK_ARCH;
   *hvx_bytes = (int)sizeof(HVX_Vector);
   *timer_overhead = g_state.timer_overhead;
   *current_cycles = read_cycles();
   return AEE_SUCCESS;
}

int cdsp_peak_bench_compute(remote_handle64 handle, int kernel, int iterations,
                            uint64_t *cycles, uint64_t *checksum,
                            uint64_t *timing, int timingLen)
{
   (void)handle;

   if (!cycles || !checksum || !timing || timingLen != 4 || iterations <= 0)
      return AEE_EBADPARM;

   switch (kernel) {
#if CDSP_PEAK_ARCH >= 79
   case CDSP_PEAK_KERNEL_FP32:
      *cycles = run_fp32_kernel(iterations, checksum, timing);
      break;
   case CDSP_PEAK_KERNEL_FP16:
      *cycles = run_fp16_kernel(iterations, checksum, timing);
      break;
#else
   case CDSP_PEAK_KERNEL_FP32:
   case CDSP_PEAK_KERNEL_FP16:
      return AEE_EUNSUPPORTED;
#endif
   case CDSP_PEAK_KERNEL_INT8_FIXED:
      *cycles = run_int8_fixed_kernel(iterations, checksum, timing);
      break;
   case CDSP_PEAK_KERNEL_INT8_ADD_FIXED:
      *cycles = run_int8_add_fixed_kernel(iterations, checksum, timing);
      break;
   case CDSP_PEAK_KERNEL_QF16:
      *cycles = run_qf16_kernel(iterations, checksum, timing);
      break;
   case CDSP_PEAK_KERNEL_QF32:
      *cycles = run_qf32_kernel(iterations, checksum, timing);
      break;
   default:
      return AEE_EBADPARM;
   }

   return *cycles == UINT64_MAX ? AEE_EFAILED : AEE_SUCCESS;
}

#include "compute_workers.h"

#define MEM_KIND_READ 0
#define MEM_KIND_WRITE 1
#define MEM_KIND_COPY 2
#define MEM_ENGINE_AUTO 0
#define MEM_ENGINE_HVX 1
#define MEM_ENGINE_UDMA 2
#define MEM_FLAG_NONTEMPORAL 0x1
#define MEM_FLAG_L2FETCH 0x2
#define MEM_FLAG_PMU 0x4
#define MEM_FLAG_DMA_BYPASS 0x8
#define MEM_MAX_WORKERS 12
#define MEM_CHUNK_BYTES 1024
#define MEM_UDMA_MAX_DESCRIPTORS 8192
#define MEM_UDMA_MAX_LENGTH 0x100000

static hexagon_udma_descriptor_type0_t
   g_udma_desc[MEM_UDMA_MAX_DESCRIPTORS] __attribute__((aligned(128)));

struct mem_pmu_counts {
   uint32_t count[8];
};

struct mem_run;

struct mem_job {
   struct mem_run *run;
   const uint8_t *src;
   uint8_t *dst;
   int len;
   uint64_t end_cycles;
   uint64_t end_us;
   uint64_t checksum;
   int hvx_status;
};

struct mem_run {
   volatile unsigned ready;
   volatile unsigned go;
   volatile unsigned done;
   volatile unsigned verify;
   int kind;
   int repeats;
   int flags;
   int prefetch_bytes;
   int prefetch_distance;
};

static inline uint32_t pmu_pack4(unsigned e0, unsigned e1,
                                 unsigned e2, unsigned e3)
{
   return (uint32_t)e0 | ((uint32_t)e1 << 8) |
          ((uint32_t)e2 << 16) | ((uint32_t)e3 << 24);
}

static int mem_pmu_start(int enabled)
{
#if CDSP_PEAK_ARCH >= 73 && CDSP_PEAK_ARCH <= 81
   if (!enabled)
      return 0;
   if (!qurt_pmu_enable || !qurt_pmu_set || !qurt_pmu_get)
      return 0;

   qurt_pmu_enable(0);
   qurt_pmu_set(QURT_PMUEVTCFG, pmu_pack4(0x3f, 0x41, 0xcd, 0xce));
   qurt_pmu_set(QURT_PMUEVTCFG1, pmu_pack4(0x43, 0x46, 0x55, 0xcf));
   qurt_pmu_enable(1);
   return 1;
#else
   (void)enabled;
   return 0;
#endif
}

static void mem_pmu_stop(int enabled, struct mem_pmu_counts *counts)
{
   memset(counts, 0, sizeof(*counts));
#if CDSP_PEAK_ARCH >= 73 && CDSP_PEAK_ARCH <= 81
   if (enabled) {
      counts->count[0] = qurt_pmu_get(QURT_PMUCNT0);
      counts->count[1] = qurt_pmu_get(QURT_PMUCNT1);
      counts->count[2] = qurt_pmu_get(QURT_PMUCNT2);
      counts->count[3] = qurt_pmu_get(QURT_PMUCNT3);
      counts->count[4] = qurt_pmu_get(QURT_PMUCNT4);
      counts->count[5] = qurt_pmu_get(QURT_PMUCNT5);
      counts->count[6] = qurt_pmu_get(QURT_PMUCNT6);
      counts->count[7] = qurt_pmu_get(QURT_PMUCNT7);
      qurt_pmu_enable(0);
   }
#else
   (void)enabled;
#endif
}

static uint64_t mem_pmu_read_bytes(const struct mem_pmu_counts *counts)
{
   return (uint64_t)counts->count[0] * 128u +
          (uint64_t)counts->count[1] * 32u +
          (uint64_t)counts->count[2] * 256u +
          (uint64_t)counts->count[3] * 64u;
}

static uint64_t mem_pmu_write_bytes(const struct mem_pmu_counts *counts)
{
   return (uint64_t)counts->count[4] * 32u +
          (uint64_t)counts->count[5] * 128u +
          (uint64_t)counts->count[6] * 256u +
          (uint64_t)counts->count[7] * 64u;
}

static inline void maybe_l2fetch(const uint8_t *ptr, int remaining,
                                 int bytes, int distance)
{
   int width = 128;
   int height;
   uint32_t config;
   const uint8_t *target;

   if (bytes < 128 || bytes > 8192 || remaining <= distance * bytes)
      return;
   height = bytes / width;
   if (height <= 0 || height > 255)
      return;
   target = ptr + distance * bytes;
   config = ((uint32_t)width << 16) | ((uint32_t)width << 8) |
            (uint32_t)height;
   Q6_l2fetch_AR((void *)target, (int)config);
}

static inline void hvx_read_1k(const uint8_t **cursor, int nt)
{
   const uint8_t *p = *cursor;

   if (nt) {
      __asm__ volatile(
         "v0 = vmem(%0++#1):nt\n\t"
         "v1 = vmem(%0++#1):nt\n\t"
         "v2 = vmem(%0++#1):nt\n\t"
         "v3 = vmem(%0++#1):nt\n\t"
         "v4 = vmem(%0++#1):nt\n\t"
         "v5 = vmem(%0++#1):nt\n\t"
         "v6 = vmem(%0++#1):nt\n\t"
         "v7 = vmem(%0++#1):nt\n\t"
         : "+r"(p) : : "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "memory");
   } else {
      __asm__ volatile(
         "v0 = vmem(%0++#1)\n\t"
         "v1 = vmem(%0++#1)\n\t"
         "v2 = vmem(%0++#1)\n\t"
         "v3 = vmem(%0++#1)\n\t"
         "v4 = vmem(%0++#1)\n\t"
         "v5 = vmem(%0++#1)\n\t"
         "v6 = vmem(%0++#1)\n\t"
         "v7 = vmem(%0++#1)\n\t"
         : "+r"(p) : : "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "memory");
   }
   *cursor = p;
}

static inline void hvx_write_1k(uint8_t **cursor, HVX_Vector value, int nt)
{
   uint8_t *p = *cursor;

   if (nt) {
      __asm__ volatile(
         "vmem(%0++#1):nt = %1\n\t"
         "vmem(%0++#1):nt = %1\n\t"
         "vmem(%0++#1):nt = %1\n\t"
         "vmem(%0++#1):nt = %1\n\t"
         "vmem(%0++#1):nt = %1\n\t"
         "vmem(%0++#1):nt = %1\n\t"
         "vmem(%0++#1):nt = %1\n\t"
         "vmem(%0++#1):nt = %1\n\t"
         : "+r"(p) : "v"(value) : "memory");
   } else {
      __asm__ volatile(
         "vmem(%0++#1) = %1\n\t"
         "vmem(%0++#1) = %1\n\t"
         "vmem(%0++#1) = %1\n\t"
         "vmem(%0++#1) = %1\n\t"
         "vmem(%0++#1) = %1\n\t"
         "vmem(%0++#1) = %1\n\t"
         "vmem(%0++#1) = %1\n\t"
         "vmem(%0++#1) = %1\n\t"
         : "+r"(p) : "v"(value) : "memory");
   }
   *cursor = p;
}

static inline void hvx_copy_1k(const uint8_t **src_cursor,
                               uint8_t **dst_cursor, int nt)
{
   const uint8_t *s = *src_cursor;
   uint8_t *d = *dst_cursor;

   if (nt) {
      __asm__ volatile(
         "v0 = vmem(%0++#1):nt\n\t"
         "{ vmem(%1++#1):nt = v0; v1 = vmem(%0++#1):nt }\n\t"
         "{ vmem(%1++#1):nt = v1; v2 = vmem(%0++#1):nt }\n\t"
         "{ vmem(%1++#1):nt = v2; v3 = vmem(%0++#1):nt }\n\t"
         "{ vmem(%1++#1):nt = v3; v4 = vmem(%0++#1):nt }\n\t"
         "{ vmem(%1++#1):nt = v4; v5 = vmem(%0++#1):nt }\n\t"
         "{ vmem(%1++#1):nt = v5; v6 = vmem(%0++#1):nt }\n\t"
         "{ vmem(%1++#1):nt = v6; v7 = vmem(%0++#1):nt }\n\t"
         "vmem(%1++#1):nt = v7\n\t"
         : "+r"(s), "+r"(d) : : "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "memory");
   } else {
      __asm__ volatile(
         "v0 = vmem(%0++#1)\n\t"
         "{ vmem(%1++#1) = v0; v1 = vmem(%0++#1) }\n\t"
         "{ vmem(%1++#1) = v1; v2 = vmem(%0++#1) }\n\t"
         "{ vmem(%1++#1) = v2; v3 = vmem(%0++#1) }\n\t"
         "{ vmem(%1++#1) = v3; v4 = vmem(%0++#1) }\n\t"
         "{ vmem(%1++#1) = v4; v5 = vmem(%0++#1) }\n\t"
         "{ vmem(%1++#1) = v5; v6 = vmem(%0++#1) }\n\t"
         "{ vmem(%1++#1) = v6; v7 = vmem(%0++#1) }\n\t"
         "vmem(%1++#1) = v7\n\t"
         : "+r"(s), "+r"(d) : : "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "memory");
   }
   *src_cursor = s;
   *dst_cursor = d;
}

static void run_hvx_range(struct mem_job *job)
{
   const int nt = (job->run->flags & MEM_FLAG_NONTEMPORAL) != 0;
   const int do_prefetch = (job->run->flags & MEM_FLAG_L2FETCH) != 0;
   HVX_Vector value = splat_u32(0x5a5a5a5au);

   for (int r = 0; r < job->run->repeats; ++r) {
      const uint8_t *src = job->src;
      uint8_t *dst = job->dst;
      int remaining = job->len;

      while (remaining >= MEM_CHUNK_BYTES) {
         if (do_prefetch && job->run->kind != MEM_KIND_WRITE &&
             ((job->len - remaining) % job->run->prefetch_bytes) == 0)
            maybe_l2fetch(src, remaining, job->run->prefetch_bytes,
                          job->run->prefetch_distance);
         if (job->run->kind == MEM_KIND_READ)
            hvx_read_1k(&src, nt);
         else if (job->run->kind == MEM_KIND_WRITE)
            hvx_write_1k(&dst, value, nt);
         else
            hvx_copy_1k(&src, &dst, nt);
         remaining -= MEM_CHUNK_BYTES;
      }

      while (remaining >= (int)sizeof(HVX_Vector)) {
         if (job->run->kind == MEM_KIND_READ) {
            volatile HVX_Vector tail = *(const HVX_Vector *)src;
            __asm__ volatile("" : : "v"(tail) : "memory");
            src += sizeof(HVX_Vector);
         } else if (job->run->kind == MEM_KIND_WRITE) {
            *(HVX_Vector *)dst = value;
            dst += sizeof(HVX_Vector);
         } else {
            *(HVX_Vector *)dst = *(const HVX_Vector *)src;
            src += sizeof(HVX_Vector);
            dst += sizeof(HVX_Vector);
         }
         remaining -= sizeof(HVX_Vector);
      }
   }
}

static uint8_t g_mem_stacks[MEM_MAX_WORKERS][4096]
   __attribute__((aligned(128)));

static void mem_worker(void *opaque)
{
   struct mem_job *job = (struct mem_job *)opaque;

   job->hvx_status = qurt_hvx_lock(QURT_HVX_MODE_128B);
   __sync_add_and_fetch(&job->run->ready, 1);
   while (!job->run->go)
      __asm__ volatile("" ::: "memory");

   if (job->hvx_status == QURT_EOK) {
      run_hvx_range(job);
      qurt_mem_syncht();
   }
   job->end_cycles = read_cycles();
   job->end_us = HAP_perf_get_time_us();
   __sync_add_and_fetch(&job->run->done, 1);
   while (!job->run->verify)
      __asm__ volatile("" ::: "memory");
   if (job->hvx_status == QURT_EOK) {
      job->checksum = checksum_bytes(job->run->kind == MEM_KIND_READ ?
                                     job->src : job->dst, job->len);
      (void)qurt_hvx_unlock();
   }
   qurt_thread_exit(QURT_EOK);
}

static int run_hvx_parallel(int kind, const uint8_t *src, uint8_t *dst,
                            int len, int repeats, int workers, int flags,
                            int prefetch_bytes, int prefetch_distance,
                            uint64_t *cycles, uint64_t *dsp_us,
                            uint64_t *checksum, uint64_t *axi_read_bytes,
                            uint64_t *axi_write_bytes, int *pmu_valid)
{
   struct mem_run run = {0};
   struct mem_job args[MEM_MAX_WORKERS];
   qurt_thread_t tids[MEM_MAX_WORKERS];
   int thread_status[MEM_MAX_WORKERS];
   struct mem_pmu_counts pmu;
   int pmu_on;
   int part;
   uint64_t start_cycles;
   uint64_t start_us;
   uint64_t last_cycles;
   uint64_t last_us;

   unsigned available = (qurt_hvx_get_units() >> 8) & 0xffu;
   if (workers < 1 || workers > MEM_MAX_WORKERS || workers > (int)available)
      return AEE_EBADPARM;

   part = (len / workers) & -128;
   if (part < 128)
      return AEE_EBADPARM;

   memset(args, 0, sizeof(args));
   run.kind = kind;
   run.repeats = repeats;
   run.flags = flags;
   run.prefetch_bytes = prefetch_bytes > 0 ? prefetch_bytes : 8192;
   run.prefetch_distance = prefetch_distance > 0 ? prefetch_distance : 2;
   pmu_on = 0;
   for (int i = 0; i < workers; ++i) {
      qurt_thread_attr_t attr;
      int offset = i * part;
      int job_len = i == workers - 1 ? len - offset : part;

      job_len &= -128;
      args[i].run = &run;
      args[i].src = src ? src + offset : NULL;
      args[i].dst = dst ? dst + offset : NULL;
      args[i].len = job_len;
      qurt_thread_attr_init(&attr);
      qurt_thread_attr_set_stack_addr(&attr, g_mem_stacks[i]);
      qurt_thread_attr_set_stack_size(&attr, 4096);
      qurt_thread_attr_set_priority(&attr, QURT_THREAD_ATTR_PRIORITY_DEFAULT / 2);
      qurt_thread_attr_set_name(&attr, "cdsp-mem");
      if (qurt_thread_create(&tids[i], &attr, mem_worker, &args[i]) != QURT_EOK) {
         run.go = 1;
         for (int j = 0; j < i; ++j)
            (void)qurt_thread_join(tids[j], &thread_status[j]);
         mem_pmu_stop(pmu_on, &pmu);
         return AEE_EQURTTHREADCREATE;
      }
   }

   while (run.ready != (unsigned)workers)
      __asm__ volatile("" ::: "memory");
   pmu_on = mem_pmu_start((flags & MEM_FLAG_PMU) != 0);
   start_cycles = read_cycles();
   start_us = HAP_perf_get_time_us();
   __sync_synchronize();
   run.go = 1;
   while (run.done != (unsigned)workers)
      __asm__ volatile("" ::: "memory");
   mem_pmu_stop(pmu_on, &pmu);
   run.verify = 1;
   for (int i = 0; i < workers; ++i)
      (void)qurt_thread_join(tids[i], &thread_status[i]);

   last_cycles = args[0].end_cycles;
   last_us = args[0].end_us;
   *checksum = 0xcbf29ce484222325ULL;
   for (int i = 0; i < workers; ++i) {
      if (args[i].hvx_status != QURT_EOK)
         return AEE_ERESOURCENOTFOUND;
      if (args[i].end_cycles > last_cycles)
         last_cycles = args[i].end_cycles;
      if (args[i].end_us > last_us)
         last_us = args[i].end_us;
      *checksum ^= args[i].checksum + (uint64_t)i * 0x9e3779b97f4a7c15ULL;
   }

   *cycles = elapsed_cycles(start_cycles, last_cycles);
   *dsp_us = last_us - start_us;
   *axi_read_bytes = mem_pmu_read_bytes(&pmu);
   *axi_write_bytes = mem_pmu_write_bytes(&pmu);
   *pmu_valid = pmu_on;
   return AEE_SUCCESS;
}

static int udma_probe(void)
{
#if CDSP_PEAK_ARCH >= 68
   return qurt_user_dma_dmsyncht && qurt_user_dma_dmsyncht() == QURT_EOK;
#else
   return 0;
#endif
}

static int acquire_udma_vtcm(compute_res_attr_t *attr,
                             unsigned int *context,
                             uint8_t **ptr, unsigned int *size)
{
   static const unsigned int fallback_sizes[] = {
      8u * 1024u * 1024u, 4u * 1024u * 1024u,
      2u * 1024u * 1024u, 1u * 1024u * 1024u
   };
   void *allocated = NULL;

   *context = 0;
   *ptr = NULL;
   *size = 0;

   /* The v2 API can return a smaller, multi-page allocation.  This matters on
    * v68 targets which commonly expose two 4 MiB pages rather than one 8 MiB
    * page. */
   if (HAP_compute_res_attr_init(attr) == 0 &&
       HAP_compute_res_attr_set_vtcm_param_v2(
          attr, 8u * 1024u * 1024u, MEM_UDMA_MAX_LENGTH,
          MEM_UDMA_MAX_LENGTH) == 0) {
      *context = HAP_compute_res_acquire(attr, 100000);
      if (*context &&
          HAP_compute_res_attr_get_vtcm_ptr_v2(
             attr, &allocated, size) == 0 && allocated &&
          *size >= MEM_UDMA_MAX_LENGTH) {
         *ptr = (uint8_t *)allocated;
         return AEE_SUCCESS;
      }
      if (*context)
         HAP_compute_res_release(*context);
      *context = 0;
   }

   /* Older compute-resource implementations only support the v1 single-page
    * request.  Try the largest usable page instead of assuming v81's 8 MiB. */
   for (unsigned i = 0;
        i < sizeof(fallback_sizes) / sizeof(fallback_sizes[0]); ++i) {
      if (HAP_compute_res_attr_init(attr) != 0 ||
          HAP_compute_res_attr_set_vtcm_param(
             attr, fallback_sizes[i], 1) != 0)
         continue;
      *context = HAP_compute_res_acquire(attr, 100000);
      if (!*context)
         continue;
      *ptr = (uint8_t *)HAP_compute_res_attr_get_vtcm_ptr(attr);
      if (*ptr) {
         *size = fallback_sizes[i];
         return AEE_SUCCESS;
      }
      HAP_compute_res_release(*context);
      *context = 0;
   }

   return AEE_ERESOURCENOTFOUND;
}

static int run_udma(int kind, const uint8_t *src, uint8_t *dst, int len,
                    int repeats, int flags, uint64_t *cycles,
                    uint64_t *dsp_us, uint64_t *checksum,
                    uint64_t *axi_read_bytes, uint64_t *axi_write_bytes,
                    int *pmu_valid)
{
   struct mem_pmu_counts pmu;
   int chunks = (len + MEM_UDMA_MAX_LENGTH - 1) / MEM_UDMA_MAX_LENGTH;
   int count = chunks * repeats;
   int bypass = (flags & MEM_FLAG_DMA_BYPASS) != 0;
   uint64_t start_cycles;
   uint64_t start_us;
   uint64_t end_cycles;
   uint64_t end_us;
   int pmu_on;
   compute_res_attr_t vtcm_attr;
   unsigned int vtcm_context = 0;
   uint8_t *vtcm = NULL;
   unsigned int vtcm_size = 0;
   int status = AEE_SUCCESS;

   if (!udma_probe())
      return AEE_ENOSUCH;
   if (count < 1 || count > MEM_UDMA_MAX_DESCRIPTORS)
      return AEE_EBADPARM;

   if (kind != MEM_KIND_COPY) {
      status = acquire_udma_vtcm(&vtcm_attr, &vtcm_context,
                                 &vtcm, &vtcm_size);
      if (status != AEE_SUCCESS)
         return status;
      if (kind == MEM_KIND_WRITE) {
         memset(vtcm, 0x5a, vtcm_size);
         qurt_mem_syncht();
      }
   }

   memset(g_udma_desc, 0, sizeof(g_udma_desc));
   for (int r = 0, i = 0; r < repeats; ++r) {
      int remaining = len;
      int offset = 0;
      for (int c = 0; c < chunks; ++c, ++i) {
         int chunk = remaining > MEM_UDMA_MAX_LENGTH ?
                     MEM_UDMA_MAX_LENGTH : remaining;
         chunk &= -128;
         g_udma_desc[i].next = i + 1 < count ? &g_udma_desc[i + 1] : NULL;
         g_udma_desc[i].length = (unsigned)chunk;
         g_udma_desc[i].desctype = HEXAGON_UDMA_DESC_DESCTYPE_TYPE0;
         g_udma_desc[i].dstcomp = HEXAGON_UDMA_DESC_COMP_NONE;
         g_udma_desc[i].srccomp = HEXAGON_UDMA_DESC_COMP_NONE;
         g_udma_desc[i].dstbypass = kind == MEM_KIND_READ ? 0 : bypass;
         g_udma_desc[i].srcbypass = kind == MEM_KIND_WRITE ? 0 : bypass;
         g_udma_desc[i].order = HEXAGON_UDMA_DESC_ORDER_ORDER;
         g_udma_desc[i].dstate = HEXAGON_UDMA_DESC_DSTATE_INCOMPLETE;
         g_udma_desc[i].src = kind == MEM_KIND_WRITE ?
                              (void *)(vtcm + (offset % vtcm_size)) :
                              (void *)(src + offset);
         g_udma_desc[i].dst = kind == MEM_KIND_READ ?
                              vtcm + (offset % vtcm_size) : dst + offset;
         offset += chunk;
         remaining -= chunk;
      }
   }

   pmu_on = mem_pmu_start((flags & MEM_FLAG_PMU) != 0);
   start_cycles = read_cycles();
   start_us = HAP_perf_get_time_us();
   (void)qurt_mem_cache_clean((qurt_addr_t)g_udma_desc,
                              count * sizeof(g_udma_desc[0]),
                              QURT_MEM_CACHE_FLUSH, QURT_MEM_DCACHE);
   Q6_dmstart_A(&g_udma_desc[0]);
   if (Q6_R_dmwait() == HEXAGON_UDMA_DM0_STATUS_ERROR ||
       qurt_user_dma_dmsyncht() != QURT_EOK)
      status = AEE_EFAILED;
   end_cycles = read_cycles();
   end_us = HAP_perf_get_time_us();
   mem_pmu_stop(pmu_on, &pmu);

   *cycles = elapsed_cycles(start_cycles, end_cycles);
   *dsp_us = end_us - start_us;
   *checksum = checksum_bytes(kind == MEM_KIND_READ ? src : dst, len);
   *axi_read_bytes = mem_pmu_read_bytes(&pmu);
   *axi_write_bytes = mem_pmu_write_bytes(&pmu);
   *pmu_valid = pmu_on;
   if (vtcm_context)
      HAP_compute_res_release(vtcm_context);
   return status;
}

int cdsp_peak_get_mem_caps(remote_handle64 handle, int *max_workers,
                           int *udma_supported, int *pmu_supported)
{
   (void)handle;
   *max_workers = (int)((qurt_hvx_get_units() >> 8) & 0xffu);
   *udma_supported = udma_probe();
   *pmu_supported = CDSP_PEAK_ARCH >= 73 && CDSP_PEAK_ARCH <= 81;
   return AEE_SUCCESS;
}

static int bench_mem_v2(int kind, const uint8_t *src, int srcLen,
                        uint8_t *dst, int dstLen, int repeats, int workers,
                        int engine, int flags, int prefetch_bytes,
                        int prefetch_distance, uint64_t *cycles,
                        uint64_t *dsp_us, uint64_t *checksum,
                        uint64_t *axi_read_bytes, uint64_t *axi_write_bytes,
                        int *pmu_valid, int *engine_used)
{
   int len = kind == MEM_KIND_READ ? srcLen : dstLen;

   if (kind == MEM_KIND_COPY && srcLen < len)
      len = srcLen;
   len &= -128;
   if (len <= 0 || repeats <= 0 || workers <= 0 ||
       (kind != MEM_KIND_WRITE && !src) ||
       (kind != MEM_KIND_READ && !dst))
      return AEE_EBADPARM;

   if (engine == MEM_ENGINE_UDMA) {
      if (workers != 1)
         return AEE_EBADPARM;
      *engine_used = MEM_ENGINE_UDMA;
      return run_udma(kind, src, dst, len, repeats, flags, cycles, dsp_us,
                      checksum, axi_read_bytes, axi_write_bytes, pmu_valid);
   }
   if (engine == MEM_ENGINE_AUTO && workers == 1 && udma_probe()) {
      *engine_used = MEM_ENGINE_UDMA;
      return run_udma(kind, src, dst, len, repeats, flags, cycles, dsp_us,
                      checksum, axi_read_bytes, axi_write_bytes, pmu_valid);
   }
   if (engine != MEM_ENGINE_AUTO && engine != MEM_ENGINE_HVX)
      return AEE_EBADPARM;

   *engine_used = MEM_ENGINE_HVX;
   return run_hvx_parallel(kind, src, dst, len, repeats, workers, flags,
                           prefetch_bytes, prefetch_distance, cycles, dsp_us,
                           checksum, axi_read_bytes, axi_write_bytes,
                           pmu_valid);
}

int cdsp_peak_bench_mem_read_v2(remote_handle64 handle, const uint8_t *src,
                                int srcLen, int repeats, int workers,
                                int engine, int flags, int prefetch_bytes,
                                int prefetch_distance, uint64_t *cycles,
                                uint64_t *dsp_us, uint64_t *checksum,
                                uint64_t *axi_read_bytes,
                                uint64_t *axi_write_bytes, int *pmu_valid,
                                int *engine_used)
{
   (void)handle;
   return bench_mem_v2(MEM_KIND_READ, src, srcLen, NULL, 0, repeats, workers,
                       engine, flags, prefetch_bytes, prefetch_distance,
                       cycles, dsp_us, checksum, axi_read_bytes,
                       axi_write_bytes, pmu_valid, engine_used);
}

int cdsp_peak_bench_mem_write_v2(remote_handle64 handle, uint8_t *dst,
                                 int dstLen, int repeats, int workers,
                                 int engine, int flags, uint64_t *cycles,
                                 uint64_t *dsp_us, uint64_t *checksum,
                                 uint64_t *axi_read_bytes,
                                 uint64_t *axi_write_bytes, int *pmu_valid,
                                 int *engine_used)
{
   (void)handle;
   return bench_mem_v2(MEM_KIND_WRITE, NULL, 0, dst, dstLen, repeats, workers,
                       engine, flags, 0, 0, cycles, dsp_us, checksum,
                       axi_read_bytes, axi_write_bytes, pmu_valid,
                       engine_used);
}

int cdsp_peak_bench_mem_copy_v2(remote_handle64 handle, const uint8_t *src,
                                int srcLen, uint8_t *dst, int dstLen,
                                int repeats, int workers, int engine,
                                int flags, int prefetch_bytes,
                                int prefetch_distance, uint64_t *cycles,
                                uint64_t *dsp_us, uint64_t *checksum,
                                uint64_t *axi_read_bytes,
                                uint64_t *axi_write_bytes, int *pmu_valid,
                                int *engine_used)
{
   (void)handle;
   return bench_mem_v2(MEM_KIND_COPY, src, srcLen, dst, dstLen, repeats,
                       workers, engine, flags, prefetch_bytes,
                       prefetch_distance, cycles, dsp_us, checksum,
                       axi_read_bytes, axi_write_bytes, pmu_valid,
                       engine_used);
}

int cdsp_peak_bench_mem_read(remote_handle64 handle, const uint8_t *src,
                             int srcLen, int repeats, uint64_t *cycles,
                             uint64_t *checksum)
{
   uint64_t dsp_us, rb, wb;
   int pmu_valid, engine_used;
   return cdsp_peak_bench_mem_read_v2(handle, src, srcLen, repeats, 1,
                                      MEM_ENGINE_HVX, MEM_FLAG_PMU, 0, 0,
                                      cycles, &dsp_us, checksum, &rb, &wb,
                                      &pmu_valid, &engine_used);
}

int cdsp_peak_bench_mem_write(remote_handle64 handle, uint8_t *dst, int dstLen,
                              int repeats, uint64_t *cycles,
                              uint64_t *checksum)
{
   uint64_t dsp_us, rb, wb;
   int pmu_valid, engine_used;
   return cdsp_peak_bench_mem_write_v2(handle, dst, dstLen, repeats, 1,
                                       MEM_ENGINE_HVX, MEM_FLAG_PMU, cycles,
                                       &dsp_us, checksum, &rb, &wb,
                                       &pmu_valid, &engine_used);
}

int cdsp_peak_bench_mem_copy(remote_handle64 handle, const uint8_t *src,
                             int srcLen, uint8_t *dst, int dstLen,
                             int repeats, uint64_t *cycles,
                             uint64_t *checksum)
{
   uint64_t dsp_us, rb, wb;
   int pmu_valid, engine_used;
   return cdsp_peak_bench_mem_copy_v2(handle, src, srcLen, dst, dstLen,
                                      repeats, 1, MEM_ENGINE_HVX,
                                      MEM_FLAG_PMU, 0, 0, cycles, &dsp_us,
                                      checksum, &rb, &wb, &pmu_valid,
                                      &engine_used);
}
