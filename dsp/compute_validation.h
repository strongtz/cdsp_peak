// SPDX-License-Identifier: BSD-3-Clause-Clear
// Independent scalar references and finite-output checks, outside timed loops.

static float reference_float(uint32_t bits)
{
   float value;
   memcpy(&value, &bits, sizeof(value));
   return value;
}

static float reference_half(uint16_t bits)
{
   uint32_t sign = (uint32_t)(bits & 0x8000) << 16;
   unsigned int exponent = (bits >> 10) & 31;
   unsigned int mantissa = bits & 1023;
   if (!exponent) {
      float value = (float)mantissa / 16777216.0f;
      return sign ? -value : value;
   }
   return reference_float(sign | ((exponent + 112) << 23) | (mantissa << 13));
}

static int verify_accumulators(int kind, int iterations,
                               HVX_Vector a0, HVX_Vector a1, HVX_Vector a2, HVX_Vector a3,
                               HVX_Vector a4, HVX_Vector a5, HVX_Vector a6, HVX_Vector a7, uint64_t *failure)
{
   HVX_Vector values[8] __attribute__((aligned(128))) = {a0,a1,a2,a3,a4,a5,a6,a7};
   for (unsigned int r = 0; r < 8; ++r) {
      if (kind == CDSP_PEAK_KERNEL_FP16) {
         uint16_t expected = (uint16_t)(0x3c00u + r * 0x10u);
         if (iterations & 1) expected ^= 0x8000u;
         for (unsigned int i = 0; i < 64; ++i)
            if (((uint16_t *)&values[r])[i] != expected) return 0;
      } else if (kind == CDSP_PEAK_KERNEL_INT8_FIXED || kind == CDSP_PEAK_KERNEL_INT8_ADD_FIXED) {
         uint32_t expected = (uint32_t)iterations * (16u * r + 10u) * (r + 1u);
         for (unsigned int i = 0; i < 32; ++i)
            if (((uint32_t *)&values[r])[i] != expected) return 0;
      } else if (kind == CDSP_PEAK_KERNEL_FP32) {
         float expected = reference_float(0x3f800000u + r * 0x10000u);
         float b = reference_float(0x3f000000u + r * 0x10000u);
         for (int i = 0; i < iterations; ++i) {
            volatile float product = expected * b; // Separate rounding, no FMA.
            float next = product + b;
            if (next == expected) break; // Remaining iterations are a fixed point.
            expected = next;
         }
         for (unsigned int i = 0; i < 32; ++i)
            if (((float *)&values[r])[i] != expected) return 0;
      } else {
         int half = kind == CDSP_PEAK_KERNEL_QF16;
         float expected = half ? reference_half((uint16_t)(0x3c00u + r * 0x10u)) *
                                 reference_half((uint16_t)(0x1000u + r * 0x10u)) :
                                 reference_float(0x3f800000u + r * 0x10000u) *
                                 reference_float(0x3f000000u + r * 0x10000u);
         expected *= (float)iterations;
         for (unsigned int i = 0; i < (half ? 64u : 32u); ++i) {
            uint32_t bits = half ? ((uint16_t *)&values[r])[i] : ((uint32_t *)&values[r])[i];
            *failure = bits | ((uint64_t)r << 32) | ((uint64_t)i << 40);
            if ((bits & (half ? 0x7c00u : 0x7f800000u)) == (half ? 0x7c00u : 0x7f800000u))
               return 0;
            float actual = half ? reference_half((uint16_t)bits) : reference_float(bits);
            if (actual <= 0) return 0;
            // QFloat has different rounding; short reference tests allow its error.
            if (iterations <= 32) {
               float difference = actual - expected;
               if (difference < 0) difference = -difference;
               if (difference > expected * 0.04f + 1.0e-7f) return 0;
            }
         }
      }
   }
   return 1;
}
