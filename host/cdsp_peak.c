// SPDX-License-Identifier: BSD-3-Clause-Clear

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "AEEStdErr.h"
#include "cdsp_peak.h"
#include "remote.h"
#include "rpcmem.h"
#include "terminal_colors.h"

#define KERNEL_FP32 0
#define KERNEL_FP16 1
#define KERNEL_INT8_FIXED 2
#define KERNEL_INT8_ADD_FIXED 3
#define KERNEL_QF16 4
#define KERNEL_QF32 5

#define HMX_INT8_UB 0
#define HMX_INT8_CM_UB 1
#define HMX_INT8_UH 2
#define HMX_INT8_UB_X16 10
#define HMX_INT8_UH_X16 11
#define HMX_INT8_UB_FULL_X16 12
#define HMX_INT8_UB_FULL_X32 13
#define HMX_INT8_UB_FULL_X64 14
#define HMX_INT8_UH2X2_FULL_X64 15
#define HMX_INT8_UB_ADEEP32 16
#define HMX_INT8_UB_WDEEP_FULL_X64 17
#define HMX_FP16_HF_X64 18
#define HMX_INT4_UB_WN2X_FULL_X64 19
#define HMX_INT8_UB_WDEEP_FULL_X256 20
#define HMX_PROBE_RESOURCE 100
#define HMX_PROBE_CACHED 101
#define HMX_PROBE_LOCK 102
#define HMX_TILE_U8_BYTES 1024
#define HMX_TILE_U16_BYTES 2048
#define HMX_DEEP_TILES 32
#define HMX_OUTPUT_BYTES 2048
#define HMX_OUTPUT_2X2_BYTES 8192

#define POWER_NONE 0
#define POWER_MAX 1

#define UNSIGNED_PD_OFF 0
#define UNSIGNED_PD_REQUIRED 1
#define UNSIGNED_PD_OPTIONAL 2

#define POWER_STEP_APPTYPE 1
#define POWER_STEP_DCVS_MAX 2
#define POWER_STEP_HVX 3
#define POWER_STEP_HMX 4
#define POWER_STEP_HMX_V2 5

#define MEM_ENGINE_AUTO 0
#define MEM_ENGINE_HVX 1
#define MEM_ENGINE_UDMA 2
#define MEM_CACHE_AUTO 0
#define MEM_CACHE_CACHED 1
#define MEM_CACHE_UNCACHED 2
#define MEM_PREFETCH_AUTO 0
#define MEM_PREFETCH_NONE 1
#define MEM_PREFETCH_L2 2
#define MEM_FLAG_NONTEMPORAL 0x1
#define MEM_FLAG_L2FETCH 0x2
#define MEM_FLAG_PMU 0x4
#define MEM_FLAG_DMA_BYPASS 0x8

#define CDSP_PEAK_SKEL_URI_FORMAT \
   "file:///libcdsp_peak_skel_v4_%s.so?cdsp_peak_skel_handle_invoke" \
   "&_modver=1.0&_idlver=0.3.0"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define ITERATION_GROUP_NONE 0
#define ITERATION_GROUP_INT8 1
#define MAX_COMPUTE_ITERATIONS 0x30000000
#define MAX_HMX_REPEATS 0x1000000
#define MAX_THREADS 256

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

struct options {
   int domain;
   int unsigned_pd;
   int reset;
   int min_ms;
   int samples;
   int iterations;
   int threads;
   int threads_auto;
   int power_mode;
   int mem_engine;
   int mem_cache;
   int mem_prefetch;
   int mem_pmu;
   int mem_nt;
   int autotune;
   int prefetch_bytes;
   int prefetch_distance;
   size_t offset_bytes;
   size_t size_mib;
   const char *scenario_filter;
};

struct compute_scenario {
   const char *name;
   const char *unit;
   int kernel;
   double ops_per_iter;
   int start_iterations;
   int iteration_group;
};

struct bench_result {
   uint64_t count;
   uint64_t cycles;
   uint64_t checksum;
   double elapsed_ms;
   uint64_t dsp_us;
   uint64_t dsp_us_min, dsp_us_max;
   int samples;
   uint64_t axi_read_bytes;
   uint64_t axi_write_bytes;
   uint64_t logical_bytes;
   int pmu_valid;
   int engine_used;
};

struct mem_scenario {
   const char *name;
   int kind;
   double bytes_scale;
};

struct hmx_scenario {
   const char *name;
   int mode;
   const char *unit;
   double ops_per_repeat;
   int start_repeats;
   size_t activation_bytes;
   size_t weight_bytes;
   size_t output_bytes;
   int default_enabled;
   int default_min_arch;
};

static const struct compute_scenario compute_scenarios[] = {
   {"fp32-vmuladd", "GFLOPS", KERNEL_FP32, 8.0 * 32.0 * 2.0, 10000,
    ITERATION_GROUP_NONE},
   {"fp16-vmpyacc", "GFLOPS", KERNEL_FP16, 8.0 * 64.0 * 2.0, 10000,
    ITERATION_GROUP_NONE},
   {"qf16-vmpyadd", "GFLOPS", KERNEL_QF16, 8.0 * 64.0 * 2.0, 10000,
    ITERATION_GROUP_NONE},
   {"qf32-vmpyadd", "GFLOPS", KERNEL_QF32, 8.0 * 32.0 * 2.0, 10000,
    ITERATION_GROUP_NONE},
   {"int8-vrmpyacc", "GIOPS", KERNEL_INT8_FIXED, 8.0 * 32.0 * 4.0 * 2.0,
    10000, ITERATION_GROUP_INT8},
   {"int8-vrmpy-add", "GIOPS", KERNEL_INT8_ADD_FIXED,
    8.0 * 32.0 * 4.0 * 2.0, 10000, ITERATION_GROUP_INT8},
};

static const struct mem_scenario mem_scenarios[] = {
   {"mem-read", 0, 1.0},
   {"mem-write", 1, 1.0},
   {"mem-copy", 2, 2.0},
};

static const struct hmx_scenario hmx_scenarios[] = {
   {"hmx-resource", HMX_PROBE_RESOURCE, "probe", 0.0, 1, 2048, 1024, 16, 1, 0},
   {"hmx-cached", HMX_PROBE_CACHED, "probe", 0.0, 1, 2048, 1024, 16, 1, 0},
   {"hmx-lock", HMX_PROBE_LOCK, "probe", 0.0, 1, 2048, 1024, 16, 1, 0},
   {"hmx-int8-ub", HMX_INT8_UB, "GIOPS", 131072.0, 1, 2048, 1024, 2048, 1, 0},
   {"hmx-int8-cm-ub", HMX_INT8_CM_UB, "probe", 0.0, 1, 2048, 1024, 2048, 1, 0},
   {"hmx-int8-uh", HMX_INT8_UH, "probe", 0.0, 1, 2048, 1024, 2048, 1, 0},
   {"hmx-int8-ub-x16", HMX_INT8_UB_X16, "GIOPS", 2097152.0, 1, 2048, 1024, 2048, 1, 0},
   {"hmx-int8-uh-x16", HMX_INT8_UH_X16, "probe", 0.0, 1, 2048, 1024, 2048, 1, 0},
   {"hmx-int8-ub-full-x16", HMX_INT8_UB_FULL_X16, "GIOPS", 2097152.0, 1, 2048, 1024, 2048, 1, 0},
   {"hmx-int8-ub-full-x32", HMX_INT8_UB_FULL_X32, "GIOPS", 4194304.0, 1, 2048, 1024, 2048, 1, 0},
   {"hmx-int8-ub-full-x64", HMX_INT8_UB_FULL_X64, "GIOPS", 8388608.0, 1, 2048, 1024, 2048, 1, 0},
   {"hmx-int8-uh2x2-full-x64", HMX_INT8_UH2X2_FULL_X64, "probe", 0.0, 1, 2048, 1024, 8192, 1, 69},
   {"hmx-int8-ub-adeep32", HMX_INT8_UB_ADEEP32, "probe", 0.0, 1, 65536, 32768, 2048, 1, 0},
   {"hmx-int8-ub-wdeep-full-x64", HMX_INT8_UB_WDEEP_FULL_X64, "GIOPS", 16777216.0, 1, 2048, 2048, 4096, 1, 0},
   {"hmx-int8-ub-wdeep-full-x256", HMX_INT8_UB_WDEEP_FULL_X256, "GIOPS", 67108864.0, 1, 2048, 2048, 4096, 1, 0},
   {"hmx-fp16-hf-x64", HMX_FP16_HF_X64, "GFLOPS", 4194304.0, 1, 2048, 2048, 2048, 1, 0},
   {"hmx-int4-ub-wn2x-full-x64", HMX_INT4_UB_WN2X_FULL_X64, "probe", 0.0, 1, 2048, 1024, 8192, 1, 73},
};

static double now_ms(void)
{
   struct timespec ts;

   clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
   return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

static uint64_t mix_checksum(uint64_t acc, uint64_t value, uint64_t index)
{
   acc ^= value + 0x9e3779b97f4a7c15ULL + (index << 6) + (index >> 2);
   acc *= 0x100000001b3ULL;
   return acc;
}

static const char *domain_suffix(int domain)
{
   switch (domain) {
   case ADSP_DOMAIN_ID:
      return ADSP_DOMAIN;
   case MDSP_DOMAIN_ID:
      return MDSP_DOMAIN;
   case SDSP_DOMAIN_ID:
      return SDSP_DOMAIN;
   case CDSP_DOMAIN_ID:
      return CDSP_DOMAIN;
   case CDSP1_DOMAIN_ID:
      return CDSP1_DOMAIN;
   default:
      return CDSP_DOMAIN;
   }
}

static const char *domain_name(int domain)
{
   switch (domain) {
   case ADSP_DOMAIN_ID:
      return "adsp";
   case MDSP_DOMAIN_ID:
      return "mdsp";
   case SDSP_DOMAIN_ID:
      return "sdsp";
   case CDSP_DOMAIN_ID:
      return "cdsp";
   case CDSP1_DOMAIN_ID:
      return "cdsp1";
   default:
      return "unknown";
   }
}

static const char *power_mode_name(int mode)
{
   switch (mode) {
   case POWER_NONE:
      return "none";
   case POWER_MAX:
      return "max";
   default:
      return "unknown";
   }
}

static const char *power_step_name(int step)
{
   switch (step) {
   case POWER_STEP_APPTYPE:
      return "apptype";
   case POWER_STEP_DCVS_MAX:
      return "dcvs-max";
   case POWER_STEP_HVX:
      return "hvx";
   case POWER_STEP_HMX:
      return "hmx";
   case POWER_STEP_HMX_V2:
      return "hmx-v2";
   default:
      return "unknown";
   }
}

static const char *mem_engine_name(int engine)
{
   switch (engine) {
   case MEM_ENGINE_AUTO: return "auto";
   case MEM_ENGINE_HVX: return "hvx";
   case MEM_ENGINE_UDMA: return "udma";
   default: return "unknown";
   }
}

static const char *mem_cache_name(int cache)
{
   switch (cache) {
   case MEM_CACHE_AUTO: return "auto";
   case MEM_CACHE_CACHED: return "cached";
   case MEM_CACHE_UNCACHED: return "uncached";
   default: return "unknown";
   }
}

static uint32_t normalize_hexagon_arch(uint32_t arch)
{
   uint32_t low = arch & 0xffu;

   if (arch >= 60 && arch <= 99)
      return arch;
   if (low >= 0x60 && low <= 0x99)
      return ((low >> 4) * 10u) + (low & 0xfu);
   return arch;
}

static const char *skel_arch_suffix(uint32_t arch)
{
   switch (normalize_hexagon_arch(arch)) {
   case 81:
      return "v81";
   case 79:
      return "v79";
   case 75:
      return "v75";
   case 73:
      return "v73";
   case 69:
      return "v69";
   case 68:
      return "v68";
   default:
      break;
   }
   return NULL;
}

static int make_uri(int domain, uint32_t arch, char **uri)
{
   const char *base = getenv("CDSP_PEAK_URI");
   const char *suffix = domain_suffix(domain);
   const char *arch_suffix = skel_arch_suffix(arch);
   size_t len;

   if (base) {
      len = strlen(base) + strlen(suffix) + 1;
      *uri = (char *)malloc(len);
      if (!*uri)
         return -ENOMEM;
      snprintf(*uri, len, "%s%s", base, suffix);
      return 0;
   }

   if (!arch_suffix) {
      terminal_diagnostic(stderr,
              "unsupported Hexagon ARCH_VER 0x%x (normalized v%u);"
              " no exact skel build is available\n",
              arch, normalize_hexagon_arch(arch));
      return -ENOTSUP;
   }

   len = (size_t)snprintf(NULL, 0, CDSP_PEAK_SKEL_URI_FORMAT "%s",
                          arch_suffix, suffix) +
         1u;
   *uri = (char *)malloc(len);
   if (!*uri)
      return -ENOMEM;

   snprintf(*uri, len, CDSP_PEAK_SKEL_URI_FORMAT "%s", arch_suffix, suffix);
   return 0;
}

static int executable_dir(char *dir, size_t dir_size)
{
   ssize_t len;
   char *slash;

   if (!dir || dir_size == 0)
      return -EINVAL;

   len = readlink("/proc/self/exe", dir, dir_size - 1);
   if (len < 0)
      return -errno;
   if (len == 0 || (size_t)len >= dir_size - 1)
      return -ENAMETOOLONG;
   dir[len] = '\0';

   slash = strrchr(dir, '/');
   if (!slash)
      return -EINVAL;
   if (slash == dir)
      slash[1] = '\0';
   else
      *slash = '\0';

   return 0;
}

static bool executable_dir_has_skel(const char *dir)
{
   static const char *skel_names[] = {
      "libcdsp_peak_skel_v4_v68.so",
      "libcdsp_peak_skel_v4_v69.so",
      "libcdsp_peak_skel_v4_v73.so",
      "libcdsp_peak_skel_v4_v75.so",
      "libcdsp_peak_skel_v4_v79.so",
      "libcdsp_peak_skel_v4_v81.so",
   };
   char path[PATH_MAX];
   size_t i;

   for (i = 0; i < ARRAY_SIZE(skel_names); ++i) {
      int needed = snprintf(path, sizeof(path), "%s/%s", dir, skel_names[i]);
      if (needed > 0 && (size_t)needed < sizeof(path) &&
          access(path, R_OK) == 0)
         return true;
   }

   return false;
}

static void set_env_path(const char *name, const char *dir)
{
   if (!dir || !dir[0])
      return;
   (void)setenv(name, dir, 1);
}

static void add_executable_dir_to_dsp_paths(void)
{
   char dir[PATH_MAX];

   if (executable_dir(dir, sizeof(dir)))
      return;
   if (!executable_dir_has_skel(dir))
      return;

   set_env_path("ADSP_LIBRARY_PATH", dir);
   set_env_path("DSP_LIBRARY_PATH", dir);
}

static int enable_unsigned_pd(int domain, int enable)
{
   struct remote_rpc_control_unsigned_module request = {
      .domain = domain,
      .enable = enable,
   };

   return remote_session_control(DSPRPC_CONTROL_UNSIGNED_MODULE, &request,
                                 sizeof(request));
}

static void reset_domain_if_requested(int domain, int reset)
{
   struct remote_rpc_process_clean_params request = {
      .domain = domain,
   };
   int err;

   if (!reset)
      return;

   err = remote_session_control(FASTRPC_REMOTE_PROCESS_KILL, &request,
                                sizeof(request));
   if (err)
      terminal_diagnostic(stderr, "warning: domain reset returned 0x%x\n", err);
}

static int query_dsp_capability(int domain, int attribute, uint32_t *capability)
{
   fastrpc_capability request = {
      .domain = (uint32_t)domain,
      .attribute_ID = (uint32_t)attribute,
      .capability = 0,
   };
   int err = remote_handle_control(DSPRPC_GET_DSP_INFO, &request,
                                   sizeof(request));

   if (!err)
      *capability = request.capability;
   return err;
}

static int apply_power_config(const remote_handle64 *handles, int nthreads,
                              int mode, int *applied_mask_out)
{
   int applied_union = 0;

   *applied_mask_out = 0;
   if (mode == POWER_NONE)
      return 0;

   for (int i = 0; i < nthreads; ++i) {
      int applied_mask = 0;
      int failed_step = 0;
      int failed_error = 0;
      int err = cdsp_peak_set_power(handles[i], mode, &applied_mask,
                                    &failed_step, &failed_error);
      if (err) {
         terminal_diagnostic(stderr, "cdsp_peak_set_power thread %d failed: 0x%x\n", i,
                 err);
         return err;
      }
      applied_union |= applied_mask;
      if (failed_step) {
         terminal_diagnostic(stderr,
                 "cdsp_peak_set_power thread %d failed at %s: 0x%x"
                 " (applied=0x%x)\n",
                 i, power_step_name(failed_step), (unsigned)failed_error,
                 applied_mask);
         return failed_error ? failed_error : AEE_EFAILED;
      }
   }

   *applied_mask_out = applied_union;
   return 0;
}

static void usage(const char *prog)
{
   printf("Usage: %s [--scenario all|name[,name...]] [--size-mib N] [--min-ms N]\n"
          "          [--iterations N] [--threads N]\n"
          "          [--engine auto|hvx|udma] [--cache auto|cached|uncached]\n"
          "          [--prefetch auto|none|l2] [--nt auto|on|off]\n"
          "          [--pmu on|off] [--autotune]\n"
          "          [--domain N] [--unsigned-pd 0|1|optional]"
          " [--power none|max]\n"
          "          [--samples 1..31 (compute/HMX, default 5)] [--reset]\n\n"
          "Scenarios: rpc-null, fp32-vmuladd, fp16-vmpyacc,\n"
          "           qf16-vmpyadd, qf32-vmpyadd,\n"
          "           int8-vrmpyacc, int8-vrmpy-add,\n"
          "           mem-read, mem-write, mem-copy, all\n"
          "HMX: hmx-resource, hmx-cached,\n"
          "           hmx-lock, hmx-int8-ub, hmx-int8-cm-ub, hmx-int8-uh,\n"
          "           hmx-int8-ub-x16, hmx-int8-uh-x16,"
          " hmx-int8-ub-full-x16, hmx-int8-ub-full-x32,"
          " hmx-int8-ub-full-x64, hmx-int8-uh2x2-full-x64,\n"
          "           hmx-int8-ub-adeep32, hmx-int8-ub-wdeep-full-x64,\n"
          "           hmx-int8-ub-wdeep-full-x256, hmx-fp16-hf-x64, hmx-int4-ub-wn2x-full-x64\n"
          "Default thread count is HVX_SUPPORT_128B, falling back to 1.\n"
          "Default power mode is max: compute client, DCVS max, HVX on, HMX on.\n",
          prog);
}

static int parse_int_arg(const char *value, const char *name)
{
   char *end = NULL;
   long parsed = strtol(value, &end, 0);

   if (!value[0] || (end && *end)) {
      terminal_diagnostic(stderr, "invalid %s: %s\n", name, value);
      exit(2);
   }
   return (int)parsed;
}

static int parse_unsigned_pd_arg(const char *value)
{
   if (!strcmp(value, "0") || !strcmp(value, "off") ||
       !strcmp(value, "none"))
      return UNSIGNED_PD_OFF;
   if (!strcmp(value, "1") || !strcmp(value, "on") ||
       !strcmp(value, "required"))
      return UNSIGNED_PD_REQUIRED;
   if (!strcmp(value, "optional") || !strcmp(value, "auto"))
      return UNSIGNED_PD_OPTIONAL;

   terminal_diagnostic(stderr, "invalid --unsigned-pd: %s\n", value);
   exit(2);
}

static int parse_power_arg(const char *value)
{
   if (!strcmp(value, "none") || !strcmp(value, "off") || !strcmp(value, "0"))
      return POWER_NONE;
   if (!strcmp(value, "max") || !strcmp(value, "on") || !strcmp(value, "1"))
      return POWER_MAX;

   terminal_diagnostic(stderr, "invalid --power: %s\n", value);
   exit(2);
}

static int parse_mem_engine_arg(const char *value)
{
   if (!strcmp(value, "auto")) return MEM_ENGINE_AUTO;
   if (!strcmp(value, "hvx")) return MEM_ENGINE_HVX;
   if (!strcmp(value, "udma")) return MEM_ENGINE_UDMA;
   terminal_diagnostic(stderr, "invalid --engine: %s\n", value);
   exit(2);
}

static int parse_mem_cache_arg(const char *value)
{
   if (!strcmp(value, "auto")) return MEM_CACHE_AUTO;
   if (!strcmp(value, "cached")) return MEM_CACHE_CACHED;
   if (!strcmp(value, "uncached")) return MEM_CACHE_UNCACHED;
   terminal_diagnostic(stderr, "invalid --cache: %s\n", value);
   exit(2);
}

static int parse_mem_prefetch_arg(const char *value)
{
   if (!strcmp(value, "auto")) return MEM_PREFETCH_AUTO;
   if (!strcmp(value, "none")) return MEM_PREFETCH_NONE;
   if (!strcmp(value, "l2")) return MEM_PREFETCH_L2;
   terminal_diagnostic(stderr, "invalid --prefetch: %s\n", value);
   exit(2);
}

static int parse_on_off_arg(const char *value, const char *name)
{
   if (!strcmp(value, "on") || !strcmp(value, "1")) return 1;
   if (!strcmp(value, "off") || !strcmp(value, "0")) return 0;
   terminal_diagnostic(stderr, "invalid %s: %s\n", name, value);
   exit(2);
}

static size_t parse_size_arg(const char *value, const char *name)
{
   char *end = NULL;
   unsigned long long parsed = strtoull(value, &end, 0);

   if (!value[0] || (end && *end)) {
      terminal_diagnostic(stderr, "invalid %s: %s\n", name, value);
      exit(2);
   }
   return (size_t)parsed;
}

static void parse_options(int argc, char **argv, struct options *opt)
{
   opt->domain = CDSP_DOMAIN_ID;
   opt->unsigned_pd = UNSIGNED_PD_REQUIRED;
   opt->reset = 0;
   opt->min_ms = 500;
   opt->samples = 5;
   opt->iterations = 0;
   opt->threads = 0;
   opt->threads_auto = 1;
   opt->power_mode = POWER_MAX;
   opt->mem_engine = MEM_ENGINE_AUTO;
   opt->mem_cache = MEM_CACHE_AUTO;
   opt->mem_prefetch = MEM_PREFETCH_AUTO;
   opt->mem_pmu = 1;
   opt->mem_nt = -1;
   opt->autotune = 0;
   opt->prefetch_bytes = 8192;
   opt->prefetch_distance = 2;
   opt->offset_bytes = 0;
   opt->size_mib = 256;
   opt->scenario_filter = "all";

   for (int i = 1; i < argc; ++i) {
      if (!strcmp(argv[i], "--scenario") && i + 1 < argc) {
         opt->scenario_filter = argv[++i];
      } else if (!strcmp(argv[i], "--size-mib") && i + 1 < argc) {
         opt->size_mib = parse_size_arg(argv[++i], "--size-mib");
      } else if (!strcmp(argv[i], "--min-ms") && i + 1 < argc) {
         opt->min_ms = parse_int_arg(argv[++i], "--min-ms");
      } else if (!strcmp(argv[i], "--samples") && i + 1 < argc) {
         opt->samples = parse_int_arg(argv[++i], "--samples");
      } else if (!strcmp(argv[i], "--iterations") && i + 1 < argc) {
         opt->iterations = parse_int_arg(argv[++i], "--iterations");
      } else if (!strcmp(argv[i], "--threads") && i + 1 < argc) {
         opt->threads = parse_int_arg(argv[++i], "--threads");
         opt->threads_auto = opt->threads <= 0;
      } else if (!strcmp(argv[i], "--domain") && i + 1 < argc) {
         opt->domain = parse_int_arg(argv[++i], "--domain");
      } else if (!strcmp(argv[i], "--unsigned-pd") && i + 1 < argc) {
         opt->unsigned_pd = parse_unsigned_pd_arg(argv[++i]);
      } else if (!strcmp(argv[i], "--power") && i + 1 < argc) {
         opt->power_mode = parse_power_arg(argv[++i]);
      } else if (!strcmp(argv[i], "--engine") && i + 1 < argc) {
         opt->mem_engine = parse_mem_engine_arg(argv[++i]);
      } else if (!strcmp(argv[i], "--cache") && i + 1 < argc) {
         opt->mem_cache = parse_mem_cache_arg(argv[++i]);
      } else if (!strcmp(argv[i], "--prefetch") && i + 1 < argc) {
         opt->mem_prefetch = parse_mem_prefetch_arg(argv[++i]);
      } else if (!strcmp(argv[i], "--pmu") && i + 1 < argc) {
         opt->mem_pmu = parse_on_off_arg(argv[++i], "--pmu");
      } else if (!strcmp(argv[i], "--nt") && i + 1 < argc) {
         const char *value = argv[++i];
         opt->mem_nt = !strcmp(value, "auto") ? -1 :
                       parse_on_off_arg(value, "--nt");
      } else if (!strcmp(argv[i], "--prefetch-bytes") && i + 1 < argc) {
         opt->prefetch_bytes = parse_int_arg(argv[++i], "--prefetch-bytes");
      } else if (!strcmp(argv[i], "--prefetch-distance") && i + 1 < argc) {
         opt->prefetch_distance = parse_int_arg(argv[++i], "--prefetch-distance");
      } else if (!strcmp(argv[i], "--offset-kib") && i + 1 < argc) {
         opt->offset_bytes = parse_size_arg(argv[++i], "--offset-kib") * 1024u;
      } else if (!strcmp(argv[i], "--autotune")) {
         opt->autotune = 1;
      } else if (!strcmp(argv[i], "--reset")) {
         opt->reset = 1;
      } else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
         usage(argv[0]);
         exit(0);
      } else {
         usage(argv[0]);
         exit(2);
      }
   }

   if (opt->samples < 1 || opt->samples > 31) {
      terminal_diagnostic(stderr, "--samples must be in 1..31\n");
      exit(2);
   }
   if (opt->min_ms <= 0)
      opt->min_ms = 1;
   if (opt->iterations < 0)
      opt->iterations = 0;
   if (opt->threads > MAX_THREADS)
      opt->threads = MAX_THREADS;
   if (opt->size_mib == 0)
      opt->size_mib = 1;
   if (opt->prefetch_bytes != 2048 && opt->prefetch_bytes != 4096 &&
       opt->prefetch_bytes != 8192)
      opt->prefetch_bytes = 8192;
   if (opt->prefetch_distance != 2 && opt->prefetch_distance != 4 &&
       opt->prefetch_distance != 8)
      opt->prefetch_distance = 2;
   opt->offset_bytes &= ~(size_t)127u;
   if (opt->offset_bytes > 1024u * 1024u)
      opt->offset_bytes = 1024u * 1024u;
}

static void resolve_thread_count(struct options *opt, uint32_t hvx_64b,
                                 uint32_t hvx_128b)
{
   uint32_t auto_threads = hvx_128b ? hvx_128b : hvx_64b;

   if (opt->threads_auto)
      opt->threads = auto_threads > 0 ? (int)auto_threads : 1;
   if (opt->threads <= 0)
      opt->threads = 1;
   if (opt->threads > MAX_THREADS)
      opt->threads = MAX_THREADS;
}

static bool scenario_enabled(const struct options *opt, const char *name)
{
   const char *filter = opt->scenario_filter;
   size_t name_len = strlen(name);

   if (!strcmp(filter, "all"))
      return true;

   while (*filter) {
      const char *comma = strchr(filter, ',');
      size_t len = comma ? (size_t)(comma - filter) : strlen(filter);

      if (len == name_len && !strncmp(filter, name, len))
         return true;
      if (!comma)
         break;
      filter = comma + 1;
   }

   return false;
}

static bool hmx_scenario_enabled(const struct options *opt,
                                 const struct hmx_scenario *scenario,
                                 int arch)
{
   if (!strcmp(opt->scenario_filter, "all")) {
      if (!scenario->default_enabled)
         return false;
      return arch <= 0 || arch >= scenario->default_min_arch;
   }

   return scenario_enabled(opt, scenario->name);
}

static void print_header(void)
{
   terminal_printf("\033[1;36m", "%-30s %7s %12s %12s %14s %14s %12s %18s\n",
          "scenario", "threads", "count", "host_ms", "dsp_cycles", "ops/cycle",
          "score", "checksum");
}

static void print_row(const char *scenario, int threads, uint64_t count,
                      double host_ms, uint64_t cycles, double ops_per_cycle,
                      double score, const char *unit, uint64_t checksum)
{
   printf("%s%-30s%s %7d %12" PRIu64 " %12.3f %14" PRIu64 " %14.3f %s%9.2f %-6s%s 0x%016" PRIx64 "\n",
          terminal_color("\033[36m"), scenario, terminal_color("\033[0m"),
          threads, count, host_ms, cycles, ops_per_cycle,
          terminal_color(!isfinite(score) || !strcmp(unit, "Mpkt/s") ? "\033[33m" : "\033[1m"),
          score, unit, terminal_color("\033[0m"), checksum);
}

struct rpc_thread_arg {
   remote_handle64 handle;
   int calls;
   int err;
   uint64_t checksum;
};

static void *rpc_thread_main(void *data)
{
   struct rpc_thread_arg *arg = (struct rpc_thread_arg *)data;
   int arch = 0;
   int hvx_bytes = 0;
   uint64_t overhead = 0;
   uint64_t current_cycles = 0;

   for (int i = 0; i < arg->calls; ++i) {
      arg->err = cdsp_peak_get_info(arg->handle, &arch, &hvx_bytes, &overhead,
                                    &current_cycles);
      if (arg->err) {
         arg->checksum = 0;
         return NULL;
      }
   }

   arg->checksum = current_cycles ^ overhead ^ (uint64_t)hvx_bytes;
   return NULL;
}

static int measure_rpc_threads(const remote_handle64 *handles, int nthreads,
                               int calls, struct bench_result *result)
{
   struct rpc_thread_arg *args =
      (struct rpc_thread_arg *)calloc((size_t)nthreads, sizeof(*args));
   pthread_t *threads = NULL;
   int err = 0;
   int created = 0;
   double start;

   if (!args)
      return -ENOMEM;
   if (nthreads > 1) {
      threads = (pthread_t *)calloc((size_t)nthreads, sizeof(*threads));
      if (!threads) {
         free(args);
         return -ENOMEM;
      }
   }

   for (int i = 0; i < nthreads; ++i) {
      args[i].handle = handles[i];
      args[i].calls = calls;
   }

   start = now_ms();
   if (nthreads == 1) {
      rpc_thread_main(&args[0]);
   } else {
      for (int i = 0; i < nthreads; ++i) {
         err = pthread_create(&threads[i], NULL, rpc_thread_main, &args[i]);
         if (err)
            break;
         ++created;
      }
      for (int i = 0; i < created; ++i)
         pthread_join(threads[i], NULL);
   }
   result->elapsed_ms = now_ms() - start;

   result->count = (uint64_t)calls * (uint64_t)nthreads;
   result->cycles = 0;
   result->checksum = 0xcbf29ce484222325ULL;

   if (!err) {
      for (int i = 0; i < nthreads; ++i) {
         if (args[i].err) {
            err = args[i].err;
            break;
         }
         result->checksum = mix_checksum(result->checksum, args[i].checksum,
                                         (uint64_t)i);
      }
   }

   free(threads);
   free(args);
   return err;
}

static int run_rpc_null(const remote_handle64 *handles, const struct options *opt)
{
   int calls = 1;
   int err;
   struct bench_result result = {0};

   for (;;) {
      err = measure_rpc_threads(handles, opt->threads, calls, &result);
      if (err)
         return err;

      if (result.elapsed_ms >= (double)opt->min_ms || calls >= (1 << 24))
         break;
      calls *= 2;
   }

   print_row("rpc-null", opt->threads, result.count, result.elapsed_ms, 0, 0.0,
             result.elapsed_ms * 1000.0 / (double)result.count, "us/call",
             result.checksum);
   return 0;
}

static int measure_compute_threads(const remote_handle64 *handles, int nthreads,
                                   const struct compute_scenario *scenario,
                                   int iterations, struct bench_result *result)
{
   double start = now_ms();
   int err = cdsp_peak_bench_compute_parallel(handles[0], scenario->kernel, iterations, nthreads,
                                              &result->cycles, &result->checksum, &result->dsp_us);
   result->elapsed_ms = now_ms() - start;
   result->count = (uint64_t)iterations * (uint64_t)nthreads;
   return err;
}

static void median_sample(struct bench_result *samples, int count, struct bench_result *result)
{
   for (int i = 1; i < count; ++i) {
      struct bench_result value = samples[i];
      int j = i;
      while (j > 0 && (value.dsp_us ? samples[j-1].dsp_us > value.dsp_us :
                                     samples[j-1].elapsed_ms > value.elapsed_ms)) {
         samples[j] = samples[j-1];
         --j;
      }
      samples[j] = value;
   }
   *result = samples[count / 2];
   result->samples = count;
   result->dsp_us_min = samples[0].dsp_us;
   result->dsp_us_max = samples[count-1].dsp_us;
}

static int sample_compute(const remote_handle64 *handles, const struct options *opt,
                           const struct compute_scenario *scenario, int iterations,
                           struct bench_result *result)
{
   struct bench_result samples[31] = {0};
   for (int i = 0; i < opt->samples; ++i) {
      int err = measure_compute_threads(handles, opt->threads, scenario, iterations, &samples[i]);
      if (err) return err;
      if (i && samples[i].checksum != samples[0].checksum) return -EIO;
   }
   median_sample(samples, opt->samples, result);
   return 0;
}

static int validate_compute_reference(remote_handle64 handle, const struct compute_scenario *scenario)
{
   const int counts[] = {1, 2, 17};
   for (unsigned int i = 0; i < ARRAY_SIZE(counts); ++i) {
      uint64_t cycles = 0, checksum = 0, timing[4] = {0};
      int err = cdsp_peak_bench_compute(handle, scenario->kernel, counts[i], &cycles, &checksum, timing, 4);
      if (err) {
         terminal_diagnostic(stderr, "%s scalar reference failed at iterations=%d: 0x%x\n", scenario->name, counts[i], err);
         return err;
      }
   }
   terminal_printf("\033[32m", "  validation %s: PASS scalar-reference iterations=1,2,17; timed-output-checked\n", scenario->name);
   return 0;
}

static void print_compute_result(const struct compute_scenario *scenario,
                                 int nthreads, const struct bench_result *result)
{
   double ops = scenario->ops_per_iter * (double)result->count;
   double score = ops / (result->elapsed_ms / 1000.0) / 1.0e9;
   double ops_per_cycle = result->cycles ? ops / (double)result->cycles : 0.0;

   printf("  compute-detail dsp_ms=%.3f dsp_ms_range=%.3f..%.3f samples=%d"
          " host_score=%.3f %s timing=gated-dsp-workers timing_valid=%d\n",
          result->dsp_us / 1000.0, result->dsp_us_min / 1000.0, result->dsp_us_max / 1000.0,
          result->samples, score, scenario->unit, result->dsp_us >= 1000);
   score = result->dsp_us >= 1000 ? ops / (double)result->dsp_us / 1000.0 : NAN;
   print_row(scenario->name, nthreads, result->count, result->elapsed_ms,
             result->cycles, ops_per_cycle, score, scenario->unit,
             result->checksum);
}

static int run_compute(const remote_handle64 *handles, const struct options *opt,
                       const struct compute_scenario *scenario)
{
   int iterations = opt->iterations > 0 ? opt->iterations : scenario->start_iterations;
   int err;
   struct bench_result result = {0};

   err = validate_compute_reference(handles[0], scenario);
   if (err) return err;
   for (;;) {
      err = measure_compute_threads(handles, opt->threads, scenario, iterations,
                                    &result);
      if (err)
         return err;

      if (opt->iterations > 0 || result.dsp_us >= (uint64_t)opt->min_ms * 1000u ||
          iterations > MAX_COMPUTE_ITERATIONS)
         break;
      iterations *= 2;
   }

   err = sample_compute(handles, opt, scenario, iterations, &result);
   if (err) return err;
   print_compute_result(scenario, opt->threads, &result);
   return 0;
}

static int choose_group_start_iterations(const struct options *opt, int group)
{
   int iterations = opt->iterations > 0 ? opt->iterations : 0;

   if (iterations > 0)
      return iterations;

   for (unsigned i = 0; i < ARRAY_SIZE(compute_scenarios); ++i) {
      if (compute_scenarios[i].iteration_group != group)
         continue;
      if (!scenario_enabled(opt, compute_scenarios[i].name))
         continue;
      if (compute_scenarios[i].start_iterations > iterations)
         iterations = compute_scenarios[i].start_iterations;
   }

   return iterations;
}

static int run_compute_group(const remote_handle64 *handles,
                             const struct options *opt,
                             int group)
{
   struct bench_result results[ARRAY_SIZE(compute_scenarios)] = {0};
   int iterations = choose_group_start_iterations(opt, group);
   int err;

   if (iterations <= 0)
      return 0;

   for (;;) {
      double min_elapsed = 1.0e300;
      unsigned measured = 0;

      for (unsigned i = 0; i < ARRAY_SIZE(compute_scenarios); ++i) {
         if (compute_scenarios[i].iteration_group != group)
            continue;
         if (!scenario_enabled(opt, compute_scenarios[i].name))
            continue;

         err = measure_compute_threads(handles, opt->threads,
                                       &compute_scenarios[i], iterations,
                                       &results[i]);
         if (err)
            return err;
         if ((results[i].dsp_us / 1000.0) < min_elapsed)
            min_elapsed = (results[i].dsp_us / 1000.0);
         ++measured;
      }

      if (!measured || opt->iterations > 0 || min_elapsed >= (double)opt->min_ms ||
          iterations > MAX_COMPUTE_ITERATIONS)
         break;
      iterations *= 2;
   }

   for (unsigned i = 0; i < ARRAY_SIZE(compute_scenarios); ++i) {
      if (compute_scenarios[i].iteration_group != group)
         continue;
      if (!scenario_enabled(opt, compute_scenarios[i].name))
         continue;
      err = validate_compute_reference(handles[0], &compute_scenarios[i]);
      if (err) return err;
      err = sample_compute(handles, opt, &compute_scenarios[i], iterations, &results[i]);
      if (err) return err;
      print_compute_result(&compute_scenarios[i], opt->threads, &results[i]);
   }

   return 0;
}

#include "compute_validation.h"

static void fill_hmx_fp16_tile(uint8_t *data, size_t bytes)
{
   for (size_t i = 0; i + 1 < bytes; i += 2) {
      data[i] = 0x00;
      data[i + 1] = 0x3c;
   }
}

static void fill_hmx_inputs(int mode, uint8_t *activation, uint8_t *weight,
                            uint8_t *output, size_t activation_bytes,
                            size_t weight_bytes, size_t output_bytes)
{
   if (mode == HMX_FP16_HF_X64) {
      fill_hmx_fp16_tile(activation, activation_bytes);
      fill_hmx_fp16_tile(weight, weight_bytes);
   } else {
      memset(activation, 1, activation_bytes);
      memset(weight, mode == HMX_INT4_UB_WN2X_FULL_X64 ? 0x11 : 1, weight_bytes);
   }
   memset(output, 0, output_bytes);
}

static int measure_hmx(remote_handle64 handle, const struct hmx_scenario *scenario,
                        uint8_t *activation, uint8_t *weight, uint8_t *output,
                        int repeats, struct bench_result *result)
{
   fill_hmx_inputs(scenario->mode, activation, weight, output,
                   scenario->activation_bytes, scenario->weight_bytes, scenario->output_bytes);
   double start = now_ms();
   int err = cdsp_peak_bench_hmx_int8(handle, activation, (int)scenario->activation_bytes,
                                      weight, (int)scenario->weight_bytes, output, (int)scenario->output_bytes,
                                      scenario->mode, repeats, &result->cycles, &result->checksum, &result->dsp_us);
   result->elapsed_ms = now_ms() - start;
   result->count = (uint64_t)repeats;
   if (err) return err;
   return validate_hmx_sample(scenario, output);
}

static int run_hmx_int8(remote_handle64 handle, const struct options *opt,
                        const struct hmx_scenario *scenario,
                        uint8_t *activation, uint8_t *weight, uint8_t *output)
{
   int repeats = opt->iterations > 0 ? opt->iterations : scenario->start_repeats;
   struct bench_result result = {0}, samples[31] = {0};
   int err = validate_hmx_reference(handle, scenario, activation, weight, output);
   if (err) return err;
   int resource = scenario->mode >= HMX_PROBE_RESOURCE;
   for (;;) {
      err = measure_hmx(handle, scenario, activation, weight, output, repeats, &result);
      if (err) return err;
      if (resource || opt->iterations > 0 || result.dsp_us >= (uint64_t)opt->min_ms * 1000u ||
          repeats >= MAX_HMX_REPEATS) break;
      repeats *= 2;
   }
   for (int i = 0; i < opt->samples; ++i) {
      err = measure_hmx(handle, scenario, activation, weight, output, repeats, &samples[i]);
      if (err) return err;
      if (i && scenario->ops_per_repeat && samples[i].checksum != samples[0].checksum) return -EIO;
   }
   median_sample(samples, opt->samples, &result);
   if (resource) {
      print_row(scenario->name, 1, 1, result.elapsed_ms, 0, 0,
                result.elapsed_ms * 1000.0, "us/call", result.checksum);
      return 0;
   }
   printf("  hmx-detail dsp_ms=%.3f dsp_ms_range=%.3f..%.3f samples=%d verified=%d timing_valid=%d\n",
          result.dsp_us / 1000.0, result.dsp_us_min / 1000.0, result.dsp_us_max / 1000.0,
          result.samples, scenario->ops_per_repeat > 0, result.dsp_us >= 1000);
   if (!scenario->ops_per_repeat) {
      // A known instruction count is not a proven mathematical MAC count.
      unsigned int packets = scenario->mode == HMX_INT8_CM_UB ? 2 :
                             scenario->mode == HMX_INT8_UH_X16 ? 16 :
                             scenario->mode >= HMX_INT8_UH2X2_FULL_X64 &&
                             scenario->mode != HMX_INT8_UB_ADEEP32 ? 64 : 1;
      double total = packets * (double)result.count;
      terminal_printf("\033[33m", "  instruction-probe: MAC shape/output semantics unverified; no TOPS reported\n");
      print_row(scenario->name, 1, result.count, result.elapsed_ms, result.cycles, NAN,
                result.dsp_us >= 1000 ? total / (double)result.dsp_us : NAN, "Mpkt/s", result.checksum);
      return 0;
   }
   double ops = scenario->ops_per_repeat * (double)result.count;
   printf("  host-throughput %.3f %s; score below uses DSP time, MAC=2\n",
          ops / result.elapsed_ms / 1.0e6, scenario->unit);
   print_row(scenario->name, 1, result.count, result.elapsed_ms, result.cycles,
             result.cycles ? ops / (double)result.cycles : 0,
             result.dsp_us >= 1000 ? ops / (double)result.dsp_us / 1000.0 : NAN,
             scenario->unit, result.checksum);
   return 0;
}

static int fill_source(uint8_t *src, size_t bytes)
{
   for (size_t i = 0; i < bytes; ++i)
      src[i] = (uint8_t)((i * 131u + 17u) & 0xffu);
   return 0;
}

static int verify_copy(const uint8_t *src, const uint8_t *dst, size_t bytes)
{
   return memcmp(src, dst, bytes) == 0 ? 0 : -1;
}

static int verify_write(const uint8_t *dst, size_t bytes)
{
   for (size_t i = 0; i < bytes; ++i)
      if (dst[i] != 0x5a)
         return -1;
   return 0;
}

static int measure_mem(remote_handle64 handle, int workers,
                       const struct mem_scenario *scenario,
                       uint8_t *src, uint8_t *dst, size_t bytes,
                       int repeats, int engine, int flags,
                       int prefetch_bytes, int prefetch_distance,
                       struct bench_result *result)
{
   int err;
   double start = now_ms();

   if (scenario->kind == 0) {
      err = cdsp_peak_bench_mem_read_v2(
         handle, src, (int)bytes, repeats, workers, engine, flags,
         prefetch_bytes, prefetch_distance, &result->cycles, &result->dsp_us,
         &result->checksum, &result->axi_read_bytes,
         &result->axi_write_bytes, &result->pmu_valid, &result->engine_used);
   } else if (scenario->kind == 1) {
      err = cdsp_peak_bench_mem_write_v2(
         handle, dst, (int)bytes, repeats, workers, engine, flags,
         &result->cycles, &result->dsp_us, &result->checksum,
         &result->axi_read_bytes, &result->axi_write_bytes,
         &result->pmu_valid, &result->engine_used);
   } else {
      err = cdsp_peak_bench_mem_copy_v2(
         handle, src, (int)bytes, dst, (int)bytes, repeats, workers, engine,
         flags, prefetch_bytes, prefetch_distance, &result->cycles,
         &result->dsp_us, &result->checksum, &result->axi_read_bytes,
         &result->axi_write_bytes, &result->pmu_valid, &result->engine_used);
   }
   result->elapsed_ms = now_ms() - start;
   result->count = (uint64_t)repeats;
   result->logical_bytes = (uint64_t)bytes * (uint64_t)repeats;

   if (!err) {
      if (scenario->kind == 2 && verify_copy(src, dst, bytes))
         return AEE_EFAILED;
      if (scenario->kind == 1 && verify_write(dst, bytes))
         return AEE_EFAILED;
   }
   return err;
}

static int run_mem(const remote_handle64 *handles, const struct options *opt,
                   const struct mem_scenario *scenario, uint8_t **srcs,
                   uint8_t **dsts, size_t bytes, double *score_out)
{
   int repeats = 1;
   int err;
   /* UDMA uses one descriptor engine, independently of the HVX worker count. */
   int workers = opt->mem_engine == MEM_ENGINE_UDMA ||
                 opt->mem_engine == MEM_ENGINE_AUTO ? 1 : opt->threads;
   int batch_target_ms = opt->min_ms < 20 ? opt->min_ms : 20;
   const size_t max_rpc_window = 31u * 1024u * 1024u;
   size_t work_bytes = bytes < max_rpc_window ? bytes : max_rpc_window;
   size_t windows = (bytes + work_bytes - 1) / work_bytes;
   int flags = opt->mem_nt == 0 ? 0 : MEM_FLAG_NONTEMPORAL;
   struct bench_result result = {0};

   if (opt->autotune) {
      static const int worker_choices[] = {1, 2, 4, 8};
      static const int prefetch_bytes[] = {2048, 4096, 8192};
      static const int distances[] = {2, 4, 8};
      struct options best = *opt;
      double best_score = -1.0;
      int best_found = 0;

      printf("autotune: scenario=%s cache=%s, each candidate warmup + >=%d ms\n",
             scenario->name, mem_cache_name(opt->mem_cache), opt->min_ms);
      for (unsigned wi = 0;
           opt->mem_engine != MEM_ENGINE_UDMA &&
           wi < ARRAY_SIZE(worker_choices); ++wi) {
         int workers = worker_choices[wi];
         if (workers > opt->threads)
            continue;
         for (int nt = 0; nt <= 1; ++nt) {
            int prefetch_cases = scenario->kind == 1 ? 1 : 10;
            for (int pi = 0; pi < prefetch_cases; ++pi) {
               struct options candidate = *opt;
               double candidate_score = 0.0;
               candidate.autotune = 0;
               candidate.threads = workers;
               candidate.mem_engine = MEM_ENGINE_HVX;
               candidate.mem_nt = nt;
               candidate.mem_prefetch = pi == 0 ? MEM_PREFETCH_NONE :
                                           MEM_PREFETCH_L2;
               if (pi > 0) {
                  int index = pi - 1;
                  candidate.prefetch_bytes = prefetch_bytes[index / 3];
                  candidate.prefetch_distance = distances[index % 3];
               }
               err = run_mem(handles, &candidate, scenario, srcs, dsts,
                             bytes, &candidate_score);
               if (err)
                  return err;
               if (!best_found || candidate_score > best_score) {
                  best = candidate;
                  best_score = candidate_score;
                  best_found = 1;
               }
            }
         }
      }
      if (opt->mem_engine == MEM_ENGINE_AUTO ||
          opt->mem_engine == MEM_ENGINE_UDMA) {
         struct options candidate = *opt;
         double candidate_score = 0.0;
         candidate.autotune = 0;
         candidate.threads = 1;
         candidate.mem_engine = MEM_ENGINE_UDMA;
         candidate.mem_prefetch = MEM_PREFETCH_NONE;
         err = run_mem(handles, &candidate, scenario, srcs, dsts, bytes,
                       &candidate_score);
         if (!err && (!best_found || candidate_score > best_score)) {
            best = candidate;
            best_score = candidate_score;
            best_found = 1;
         }
      }
      if (!best_found)
         return AEE_EFAILED;

      static const size_t offsets[] = {
         0, 128, 4096, 64u * 1024u, 1024u * 1024u
      };
      for (unsigned oi = 0; oi < ARRAY_SIZE(offsets); ++oi) {
         struct options candidate = best;
         double candidate_score = 0.0;
         candidate.offset_bytes = offsets[oi];
         err = run_mem(handles, &candidate, scenario, srcs, dsts, bytes,
                       &candidate_score);
         if (!err && candidate_score > best_score) {
            best = candidate;
            best_score = candidate_score;
         }
      }

      double samples[5];
      double sum = 0.0;
      for (int i = 0; i < 5; ++i) {
         err = run_mem(handles, &best, scenario, srcs, dsts, bytes,
                       &samples[i]);
         if (err)
            return err;
         sum += samples[i];
      }
      for (int i = 1; i < 5; ++i) {
         double value = samples[i];
         int j = i;
         while (j > 0 && samples[j - 1] > value) {
            samples[j] = samples[j - 1];
            --j;
         }
         samples[j] = value;
      }
      double mean = sum / 5.0;
      double variance = 0.0;
      for (int i = 0; i < 5; ++i) {
         double delta = samples[i] - mean;
         variance += delta * delta;
      }
      double stddev = sqrt(variance / 5.0);
      printf("autotune-best scenario=%s engine=%s workers=%d nt=%s"
             " prefetch=%s/%dB/x%d offset=%zuKiB"
             " median=%.2f GB/s best=%.2f GB/s"
             " stddev=%.2f CV=%.2f%% stable=%d\n",
             scenario->name, mem_engine_name(best.mem_engine), best.threads,
             best.mem_nt ? "on" : "off",
             best.mem_prefetch == MEM_PREFETCH_L2 ? "l2" : "none",
             best.prefetch_bytes, best.prefetch_distance,
             best.offset_bytes / 1024u, samples[2],
             samples[4], stddev, mean > 0.0 ? stddev / mean * 100.0 : 0.0,
             mean > 0.0 && stddev / mean <= 0.05);
      if (score_out)
         *score_out = samples[2];
      return 0;
   }

   if (opt->mem_pmu)
      flags |= MEM_FLAG_PMU;
   if (opt->mem_cache != MEM_CACHE_CACHED)
      flags |= MEM_FLAG_DMA_BYPASS;
   if (opt->mem_prefetch == MEM_PREFETCH_L2)
      flags |= MEM_FLAG_L2FETCH;

   /* Unreported warmup keeps code, mappings, and power state out of the sample. */
   err = measure_mem(handles[0], workers, scenario,
                     srcs[0] + opt->offset_bytes,
                     dsts[0] + opt->offset_bytes,
                     work_bytes, 1, opt->mem_engine, flags, opt->prefetch_bytes,
                     opt->prefetch_distance, &result);
   if (err)
      return err;

   for (;;) {
      memset(&result, 0, sizeof(result));
      err = measure_mem(handles[0], workers, scenario,
                        srcs[0] + opt->offset_bytes,
                        dsts[0] + opt->offset_bytes,
                        work_bytes, repeats, opt->mem_engine, flags,
                        opt->prefetch_bytes, opt->prefetch_distance, &result);
      if (err)
         return err;

      if ((double)result.dsp_us / 1000.0 >= (double)batch_target_ms ||
          repeats > (1 << 24))
         break;
      repeats *= 2;
   }

   for (size_t window = 1;
        window < windows ||
        (double)result.dsp_us / 1000.0 < (double)opt->min_ms;
        ++window) {
      struct bench_result next = {0};
      size_t window_index = window % windows;
      size_t offset = window_index * work_bytes;
      size_t window_bytes = bytes - offset < work_bytes ?
                            bytes - offset : work_bytes;
      err = measure_mem(handles[0], workers, scenario,
                        srcs[window_index] + opt->offset_bytes,
                        dsts[window_index] + opt->offset_bytes,
                        window_bytes, repeats, opt->mem_engine, flags,
                        opt->prefetch_bytes, opt->prefetch_distance, &next);
      if (err)
         return err;
      result.count += next.count;
      result.cycles += next.cycles;
      result.dsp_us += next.dsp_us;
      result.elapsed_ms += next.elapsed_ms;
      result.axi_read_bytes += next.axi_read_bytes;
      result.axi_write_bytes += next.axi_write_bytes;
      result.logical_bytes += next.logical_bytes;
      result.checksum ^= next.checksum;
      result.pmu_valid = result.pmu_valid && next.pmu_valid;
   }

   double seconds = (double)result.dsp_us / 1000000.0;
   double transferred = (double)result.logical_bytes * scenario->bytes_scale;
   double score = seconds > 0.0 ? transferred / seconds / 1.0e9 : 0.0;
   double bytes_per_cycle = result.cycles ? transferred / (double)result.cycles : 0.0;
   double axi_read_gbs = result.pmu_valid && seconds > 0.0 ?
      (double)result.axi_read_bytes / seconds / 1.0e9 : 0.0;
   double axi_write_gbs = result.pmu_valid && seconds > 0.0 ?
      (double)result.axi_write_bytes / seconds / 1.0e9 : 0.0;
   double observed_gbs = scenario->kind == 0 ? axi_read_gbs :
                         scenario->kind == 1 ? axi_write_gbs :
                         axi_read_gbs + axi_write_gbs;
   int pmu_verified = result.pmu_valid && score > 0.0 &&
                      observed_gbs >= score * 0.75 &&
                      observed_gbs <= score * 1.25;

   print_row(scenario->name, workers, result.count, result.elapsed_ms,
             result.cycles, bytes_per_cycle, score, "GB/s", result.checksum);
   printf("  memory-detail engine=%s dsp_ms=%.3f pmu_valid=%d"
          " axi_read=%.2f GB/s axi_write=%.2f GB/s axi_total=%.2f GB/s"
          " pmu_verified=%d window=%zuMiB offset=%zuKiB"
          " prefetch=%s/%dB/x%d nt=%s\n",
          mem_engine_name(result.engine_used), (double)result.dsp_us / 1000.0,
          result.pmu_valid, axi_read_gbs, axi_write_gbs,
          axi_read_gbs + axi_write_gbs,
          pmu_verified,
          work_bytes / (1024u * 1024u),
          opt->offset_bytes / 1024u,
          (flags & MEM_FLAG_L2FETCH) ? "l2" : "none",
          opt->prefetch_bytes, opt->prefetch_distance,
          (flags & MEM_FLAG_NONTEMPORAL) ? "on" : "off");
   if (score_out)
      *score_out = (!opt->mem_pmu || pmu_verified) ? score : -1.0;
   return 0;
}

static bool any_mem_scenario_enabled(const struct options *opt)
{
   for (unsigned i = 0; i < ARRAY_SIZE(mem_scenarios); ++i) {
      if (scenario_enabled(opt, mem_scenarios[i].name))
         return true;
   }

   return false;
}

static bool any_hmx_scenario_enabled(const struct options *opt)
{
   for (unsigned i = 0; i < ARRAY_SIZE(hmx_scenarios); ++i) {
      if (hmx_scenario_enabled(opt, &hmx_scenarios[i], 0))
         return true;
   }

   return false;
}

static size_t max_enabled_hmx_output_bytes(const struct options *opt, int arch)
{
   size_t bytes = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(hmx_scenarios); ++i) {
      if (!hmx_scenario_enabled(opt, &hmx_scenarios[i], arch))
         continue;
      if (hmx_scenarios[i].output_bytes > bytes)
         bytes = hmx_scenarios[i].output_bytes;
   }

   return bytes;
}

static size_t max_enabled_hmx_activation_bytes(const struct options *opt,
                                               int arch)
{
   size_t bytes = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(hmx_scenarios); ++i) {
      if (!hmx_scenario_enabled(opt, &hmx_scenarios[i], arch))
         continue;
      if (hmx_scenarios[i].activation_bytes > bytes)
         bytes = hmx_scenarios[i].activation_bytes;
   }

   return bytes;
}

static size_t max_enabled_hmx_weight_bytes(const struct options *opt, int arch)
{
   size_t bytes = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(hmx_scenarios); ++i) {
      if (!hmx_scenario_enabled(opt, &hmx_scenarios[i], arch))
         continue;
      if (hmx_scenarios[i].weight_bytes > bytes)
         bytes = hmx_scenarios[i].weight_bytes;
   }

   return bytes;
}

int main(int argc, char **argv)
{
   struct options opt;
   char *uri = NULL;
   remote_handle64 *handles = NULL;
   int err = 0;
   int arch = 0;
   int hvx_bytes = 0;
   uint32_t arch_capability = 68;
   uint64_t timer_overhead = 0;
   uint64_t current_cycles = 0;
   uint32_t hvx_64b = 0;
   uint32_t hvx_128b = 0;
   uint32_t unsigned_pd_support = UINT32_MAX;
   uint32_t vtcm_page = 0;
   uint32_t vtcm_count = 0;
   uint32_t hmx_depth = 0;
   uint32_t hmx_spatial = 0;
   int power_applied_mask = 0;
   int mem_max_workers = 0;
   int udma_supported = 0;
   int pmu_supported = 0;
   const char *skel_suffix;
   uint8_t **srcs = NULL;
   uint8_t **dsts = NULL;
   uint8_t *hmx_activation = NULL;
   uint8_t *hmx_weight = NULL;
   uint8_t *hmx_output = NULL;
   size_t bytes;
   size_t mem_windows = 0;
   bool need_mem;
   bool need_hmx;

   terminal_stdout_color = terminal_supports_color(stdout);
   terminal_stderr_color = terminal_supports_color(stderr);
   parse_options(argc, argv, &opt);
   need_mem = any_mem_scenario_enabled(&opt);
   need_hmx = any_hmx_scenario_enabled(&opt);
   add_executable_dir_to_dsp_paths();

   bytes = opt.size_mib * 1024u * 1024u;
   bytes &= ~(size_t)127u;
   if (bytes > (size_t)INT32_MAX) {
      terminal_diagnostic(stderr, "--size-mib is too large for this QAIC v1 interface\n");
      return 2;
   }

   reset_domain_if_requested(opt.domain, opt.reset);

   (void)query_dsp_capability(opt.domain, UNSIGNED_PD_SUPPORT,
                              &unsigned_pd_support);

   if (opt.unsigned_pd != UNSIGNED_PD_OFF) {
      err = enable_unsigned_pd(opt.domain, 1);
      if (err) {
         if (opt.unsigned_pd == UNSIGNED_PD_REQUIRED) {
            if (unsigned_pd_support != UINT32_MAX)
               terminal_diagnostic(stderr,
                       "unsigned PD enable failed: 0x%x"
                       " (UNSIGNED_PD_SUPPORT=%u)\n",
                       err, unsigned_pd_support);
            else
               terminal_diagnostic(stderr, "unsigned PD enable failed: 0x%x\n", err);
            return 1;
         }
         if (unsigned_pd_support != UINT32_MAX)
            terminal_diagnostic(stderr,
                    "warning: unsigned PD enable failed: 0x%x"
                    " (UNSIGNED_PD_SUPPORT=%u); continuing\n",
                    err, unsigned_pd_support);
         else
            terminal_diagnostic(stderr,
                    "warning: unsigned PD enable failed: 0x%x; continuing\n",
                    err);
      }
   }

   (void)query_dsp_capability(opt.domain, ARCH_VER, &arch_capability);
   (void)query_dsp_capability(opt.domain, HVX_SUPPORT_64B, &hvx_64b);
   (void)query_dsp_capability(opt.domain, HVX_SUPPORT_128B, &hvx_128b);
   resolve_thread_count(&opt, hvx_64b, hvx_128b);

   err = make_uri(opt.domain, arch_capability, &uri);
   if (err) {
      if (err != -ENOTSUP)
         terminal_diagnostic(stderr, "make_uri failed: %d\n", err);
      return 1;
   }
   skel_suffix = skel_arch_suffix(arch_capability);
   if (!skel_suffix)
      skel_suffix = "custom";

   handles = (remote_handle64 *)calloc((size_t)opt.threads, sizeof(*handles));
   if (!handles) {
      err = -ENOMEM;
      goto out;
   }

   for (int i = 0; i < opt.threads; ++i) {
      err = cdsp_peak_open(uri, &handles[i]);
      if (err) {
         terminal_diagnostic(stderr, "cdsp_peak_open thread %d failed: 0x%x (uri=%s)\n",
                 i, err, uri);
#ifdef _WIN32
         if (err == AEE_EUNABLETOLOAD || (uint32_t)err == 0x80000406u)
            terminal_diagnostic(stderr,
                    "on Windows this usually means the DSP skel was not found "
                    "or its catalog signature was not accepted\n");
#endif
         goto out;
      }
   }

   err = apply_power_config(handles, opt.threads, opt.power_mode,
                            &power_applied_mask);
   if (err)
      goto out;

   err = cdsp_peak_get_info(handles[0], &arch, &hvx_bytes, &timer_overhead,
                            &current_cycles);
   if (err) {
      terminal_diagnostic(stderr, "cdsp_peak_get_info failed: 0x%x\n", err);
      goto out;
   }
   err = cdsp_peak_get_mem_caps(handles[0], &mem_max_workers,
                                &udma_supported, &pmu_supported);
   if (err) {
      terminal_diagnostic(stderr, "cdsp_peak_get_mem_caps failed: 0x%x\n", err);
      goto out;
   }
   if (need_mem && opt.threads > mem_max_workers) {
      terminal_diagnostic(stderr, "memory --threads=%d exceeds DSP HVX contexts=%d\n",
              opt.threads, mem_max_workers);
      err = AEE_EBADPARM;
      goto out;
   }
   if (need_mem && opt.mem_engine == MEM_ENGINE_UDMA && !udma_supported) {
      terminal_diagnostic(stderr, "UDMA is not available in this DSP process domain\n");
      err = AEE_ENOSUCH;
      goto out;
   }
   if (need_mem && opt.mem_pmu && !pmu_supported) {
      terminal_diagnostic(stderr, "warning: AXI PMU byte counters are unavailable on v%d"
              " in this DSP process; continuing with logical bandwidth\n",
              arch);
      opt.mem_pmu = 0;
   }

   (void)query_dsp_capability(opt.domain, VTCM_PAGE, &vtcm_page);
   (void)query_dsp_capability(opt.domain, VTCM_COUNT, &vtcm_count);
   (void)query_dsp_capability(opt.domain, HMX_SUPPORT_DEPTH, &hmx_depth);
   (void)query_dsp_capability(opt.domain, HMX_SUPPORT_SPATIAL, &hmx_spatial);

   printf("cdsp_peak domain=%s arch=v%d skel=%s hvx=%dB hvx64=%u hvx128=%u"
          " timer_overhead=%" PRIu64
          " cycles threads=%d buffer=%zu MiB-total vtcm_page=%u"
          " vtcm_count=%u hmx_depth=%u hmx_spatial=%u power=%s"
          " power_mask=0x%x mem_engine=%s mem_cache=%s"
          " mem_workers=%d udma=%d pmu=%d\n",
          domain_name(opt.domain), arch, skel_suffix, hvx_bytes, hvx_64b,
          hvx_128b, timer_overhead, opt.threads, bytes / (1024u * 1024u),
          vtcm_page, vtcm_count, hmx_depth, hmx_spatial,
          power_mode_name(opt.power_mode), power_applied_mask,
          mem_engine_name(opt.mem_engine), mem_cache_name(opt.mem_cache),
          mem_max_workers, udma_supported, pmu_supported);

   if (need_mem) {
      const size_t max_rpc_window = 31u * 1024u * 1024u;
      size_t mem_window_bytes = bytes < max_rpc_window ? bytes : max_rpc_window;
      uint32_t rpcmem_flags = opt.mem_cache != MEM_CACHE_CACHED ?
                             RPCMEM_FLAG_UNCACHED : RPCMEM_DEFAULT_FLAGS;
      mem_windows = (bytes + mem_window_bytes - 1) / mem_window_bytes;
      srcs = (uint8_t **)calloc(mem_windows, sizeof(*srcs));
      dsts = (uint8_t **)calloc(mem_windows, sizeof(*dsts));
      if (!srcs || !dsts) {
         err = -ENOMEM;
         goto out;
      }

      for (size_t i = 0; i < mem_windows; ++i) {
         size_t offset = i * mem_window_bytes;
         size_t chunk = bytes - offset < mem_window_bytes ?
                        bytes - offset : mem_window_bytes;
         srcs[i] = (uint8_t *)rpcmem_alloc(RPCMEM_HEAP_ID_SYSTEM,
                                           rpcmem_flags,
                                           chunk + 1024u * 1024u);
         dsts[i] = (uint8_t *)rpcmem_alloc(RPCMEM_HEAP_ID_SYSTEM,
                                           rpcmem_flags,
                                           chunk + 1024u * 1024u);
         if (!srcs[i] || !dsts[i]) {
            terminal_diagnostic(stderr, "rpcmem_alloc failed for memory window %zu\n", i);
            err = -ENOMEM;
            goto out;
         }
         fill_source(srcs[i], chunk + 1024u * 1024u);
         memset(dsts[i], 0, chunk + 1024u * 1024u);
      }
   }

   if (need_hmx && opt.threads > 1)
      terminal_diagnostic(stderr, "warning: HMX scenarios use one FastRPC handle; --threads is ignored for HMX rows\n");

   print_header();

   if (scenario_enabled(&opt, "rpc-null")) {
      err = run_rpc_null(handles, &opt);
      if (err)
         goto out;
   }

   unsigned completed_groups = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(compute_scenarios); ++i) {
      if (!scenario_enabled(&opt, compute_scenarios[i].name))
         continue;

      if (arch < 79 && (compute_scenarios[i].kernel == KERNEL_FP32 ||
                        compute_scenarios[i].kernel == KERNEL_FP16)) {
         terminal_printf("\033[33m", "  SKIP %s: native IEEE HVX arithmetic requires v79+; "
                         "v%d uses QFloat (qf16-vmpyadd / qf32-vmpyadd). No score reported.\n",
                         compute_scenarios[i].name, arch);
         continue;
      }

      if (compute_scenarios[i].iteration_group != ITERATION_GROUP_NONE) {
         unsigned group_bit = 1u << compute_scenarios[i].iteration_group;

         if (completed_groups & group_bit)
            continue;
         err = run_compute_group(handles, &opt,
                                 compute_scenarios[i].iteration_group);
         completed_groups |= group_bit;
      } else {
         err = run_compute(handles, &opt, &compute_scenarios[i]);
      }
      if (err) {
         terminal_diagnostic(stderr, "%s failed: 0x%x\n", compute_scenarios[i].name, err);
         goto out;
      }
   }

   for (unsigned i = 0; i < ARRAY_SIZE(hmx_scenarios); ++i) {
      if (!hmx_scenario_enabled(&opt, &hmx_scenarios[i], arch))
         continue;
      if (!hmx_activation) {
         size_t hmx_activation_bytes =
            max_enabled_hmx_activation_bytes(&opt, arch);
         size_t hmx_weight_bytes = max_enabled_hmx_weight_bytes(&opt, arch);
         size_t hmx_output_bytes = max_enabled_hmx_output_bytes(&opt, arch);
         hmx_activation = (uint8_t *)rpcmem_alloc(RPCMEM_HEAP_ID_SYSTEM,
                                                  RPCMEM_DEFAULT_FLAGS,
                                                  hmx_activation_bytes);
         hmx_weight = (uint8_t *)rpcmem_alloc(RPCMEM_HEAP_ID_SYSTEM,
                                              RPCMEM_DEFAULT_FLAGS,
                                              hmx_weight_bytes);
         hmx_output = (uint8_t *)rpcmem_alloc(RPCMEM_HEAP_ID_SYSTEM,
                                              RPCMEM_DEFAULT_FLAGS,
                                              hmx_output_bytes);
         if (!hmx_activation || !hmx_weight || !hmx_output) {
            terminal_diagnostic(stderr, "rpcmem_alloc failed for HMX probe buffers\n");
            err = -ENOMEM;
            goto out;
         }
      }

      err = run_hmx_int8(handles[0], &opt, &hmx_scenarios[i], hmx_activation,
                         hmx_weight, hmx_output);
      if (err) {
         terminal_diagnostic(stderr, "%s failed: 0x%x\n", hmx_scenarios[i].name, err);
         goto out;
      }
   }

   for (unsigned i = 0; i < ARRAY_SIZE(mem_scenarios); ++i) {
      if (!scenario_enabled(&opt, mem_scenarios[i].name))
         continue;
      err = run_mem(handles, &opt, &mem_scenarios[i], srcs, dsts, bytes, NULL);
      if (err) {
         terminal_diagnostic(stderr, "%s failed: 0x%x\n", mem_scenarios[i].name, err);
         goto out;
      }
   }

out:
   if (srcs) {
      for (size_t i = 0; i < mem_windows; ++i)
         if (srcs[i])
            rpcmem_free(srcs[i]);
   }
   if (dsts) {
      for (size_t i = 0; i < mem_windows; ++i)
         if (dsts[i])
            rpcmem_free(dsts[i]);
   }
   if (hmx_activation)
      rpcmem_free(hmx_activation);
   if (hmx_weight)
      rpcmem_free(hmx_weight);
   if (hmx_output)
      rpcmem_free(hmx_output);
   if (handles) {
      for (int i = 0; i < opt.threads; ++i) {
         if (handles[i])
            cdsp_peak_close(handles[i]);
      }
   }
   free(srcs);
   free(dsts);
   free(handles);
   free(uri);

   return err ? 1 : 0;
}
