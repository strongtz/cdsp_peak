// SPDX-License-Identifier: BSD-3-Clause-Clear
// Host reference tests. Included after the scenario declarations.

static uint16_t small_half(int value)
{
   static const uint16_t bits[] = {0xc000, 0xbc00, 0, 0x3c00, 0x4000};
   return bits[value + 2];
}

static float half_value(uint16_t bits)
{
   unsigned int e = (bits >> 10) & 31, m = bits & 1023;
   float value;
   if (!e) value = (float)m / 16777216.0f;
   else if (e == 31) return bits & 0x8000 ? -INFINITY : INFINITY;
   else {
      value = 1.0f + (float)m / 1024.0f;
      for (unsigned int i = 15; i < e; ++i) value *= 2;
      for (unsigned int i = e; i < 15; ++i) value *= 0.5f;
   }
   return bits & 0x8000 ? -value : value;
}

static void put_half(uint8_t *data, unsigned offset, int value)
{
   uint16_t bits = small_half(value);
   data[offset] = (uint8_t)bits;
   data[offset + 1] = (uint8_t)(bits >> 8);
}

static uint32_t validation_random(uint32_t *state)
{
   *state = *state * 1664525u + 1013904223u;
   return *state;
}

static int validate_hmx_reference(remote_handle64 handle,
                                  const struct hmx_scenario *scenario,
                                  uint8_t *activation, uint8_t *weight,
                                  uint8_t *output)
{
   if (!scenario->ops_per_repeat) return 0;
   int fp16 = scenario->mode == HMX_FP16_HF_X64;
   int rows = fp16 ? 32 : 64;
   int cols = (scenario->mode == HMX_INT8_UB_WDEEP_FULL_X64 ||
               scenario->mode == HMX_INT8_UB_WDEEP_FULL_X256) ? 64 : 32;
   int a[64][32], w[32][64];
   int cases = cols == 64 ? 12 : fp16 ? 9 : 10;
   for (int test = 0; test < cases; ++test) {
      uint32_t random = 0x63707364u + (unsigned)test;
      memset(activation, 0, scenario->activation_bytes);
      memset(weight, 0, scenario->weight_bytes);
      memset(output, 0xa5, scenario->output_bytes);
      for (int r = 0; r < rows; ++r) {
         for (int k = 0; k < 32; ++k) {
            int value = 1;
            if (test == 1) value = r % 3;
            if (test == 3) value = (r % 32) == k;
            if (test == 4 || test == 5)
               value = (int)(validation_random(&random) % 3);
            if (test == 6) value = r == rows - 1 && k == 31;
            if (test == 7) value = r == 0 && k == 0;
            if (test == 8) value = fp16 ? (int)(validation_random(&random) % 5) - 2 : k < 2;
            if (test == 9) value = k == 0 ? 200 : k == 1 ? 100 : 0;
            a[r][k] = value;
            if (fp16) put_half(activation, (r / 2) * 128 + k * 4 + (r & 1) * 2, value);
            else activation[(r / 4) * 128 + k * 4 + (r & 3)] = (uint8_t)value;
         }
      }
      for (int k = 0; k < 32; ++k) {
         for (int c = 0; c < cols; ++c) {
            int value = 1;
            if (test == 2) value = c % 3;
            if (test == 3) value = k == c;
            if (test == 4) value = (int)(validation_random(&random) % 3);
            if (test == 5) value = (int)(validation_random(&random) % 5) - 2;
            if (test == 6) value = k == 31 && c == cols - 1;
            if (test == 7) value = k == 0 && c == 0;
            if (test == 8) value = fp16 ? (int)(validation_random(&random) % 5) - 2 :
                                         k == 0 ? 127 : k == 1 ? -64 : 0;
            if (test == 9) value = k == 0 ? 1 : k == 1 ? -1 : 0;
            if (test == 10) value = c < 32 ? 1 : 0;
            if (test == 11) value = c < 32 ? 0 : 2;
            w[k][c] = value;
            if (fp16) put_half(weight, (k / 2) * 128 + c * 4 + (k & 1) * 2, value);
            else weight[(c / 32) * 1024 + (k / 4) * 128 + (c % 32) * 4 + (k & 3)] = (uint8_t)value;
         }
      }
      uint64_t cycles, checksum, dsp_us;
      int err = cdsp_peak_bench_hmx_int8(handle, activation, (int)scenario->activation_bytes,
                                        weight, (int)scenario->weight_bytes,
                                        output, (int)scenario->output_bytes,
                                        scenario->mode, 3, &cycles, &checksum, &dsp_us);
      if (err) return err;
      for (int r = 0; r < rows; ++r) {
         for (int c = 0; c < cols; ++c) {
            int expected = 0;
            for (int k = 0; k < 32; ++k) expected += a[r][k] * w[k][c];
            float actual;
            if (fp16) {
               unsigned offset = (r / 2) * 128 + c * 4 + (r & 1) * 2;
               actual = half_value((uint16_t)(output[offset] | (output[offset + 1] << 8)));
               expected *= 64;
            } else {
               actual = output[(c / 32) * 2048 + (r / 4) * 128 + (c % 32) * 4 + (r & 3)];
               if (expected < 0) expected = 0;
               if (expected > 255) expected = 255;
            }
            if (actual != (float)expected) {
               terminal_diagnostic(stderr, "%s validation failed: test=%d row=%d col=%d actual=%g expected=%d\n",
                       scenario->name, test, r, c, (double)actual, expected);
               return -EIO;
            }
         }
      }
   }
   terminal_printf("\033[32m", "  validation %s: PASS cases=%d all-elements MAC=2 shape=%dx32x%d precision=%s\n",
          scenario->name, cases, rows, cols, fp16 ? "FP16" : "A8W8");
   return 0;
}

static int validate_hmx_sample(const struct hmx_scenario *scenario, const uint8_t *output)
{
   if (!scenario->ops_per_repeat) return 0;
   for (size_t i = 0; i < scenario->output_bytes; ++i) {
      uint8_t expected = scenario->mode == HMX_FP16_HF_X64 ? (i & 1 ? 0x68 : 0) : 32;
      if (output[i] != expected) {
         terminal_diagnostic(stderr, "%s timed output mismatch at byte %zu: %u != %u\n",
                 scenario->name, i, output[i], expected);
         return -EIO;
      }
   }
   return 0;
}
