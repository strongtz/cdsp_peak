# Snapdragon X2 Elite Extreme NPU memory-bandwidth study

Date: 2026-09-13  
Target: X2E-94-100 / Hexagon v81 / 8 HVX-128 contexts  
SDK: `C:\Qualcomm\Hexagon_SDK\6.6.0.0`, Hexagon Tools 19.0.07

## Result

The best stable, correctness-checked and PMU-verified result is **158.10 GB/s
median** for UDMA system-memory copy with uncached/bypass mappings. The best of
five runs was **160.67 GB/s**. This is copy traffic (read + write); the median
directional traffic was 79.05 GB/s read and 79.05 GB/s write.

The advertised 228 GB/s is the whole-SoC theoretical LPDDR5x bandwidth
(9523 MT/s, 192-bit), not an NPU guarantee. The measured UDMA copy total is
69.3% of that number; each direction is 34.7%. Comparing a bidirectional copy
sum with a theoretical memory-interface number is useful for utilization, but
it must not be read as 155 GB/s of payload copied per second.

Official references:

- [Snapdragon X2 Elite product page](https://www.qualcomm.com/laptops/products/snapdragon-x2-elite)
- [Snapdragon X2 Elite Product Brief](https://www.qualcomm.com/content/dam/qcomm-martech/dm-assets/documents/Snapdragon-X2-Elite-Product-Brief.pdf)
- Local v81 HVX PRM: `C:\Qualcomm\Hexagon_SDK\6.6.0.0\tools\HEXAGON_Tools\19.0.07\Documents\PDF_Documents\80-N2040-63_AA_Hexagon_v81_HVX_PRM.pdf`
- Local v81 Processor PRM: `C:\Qualcomm\Hexagon_SDK\6.6.0.0\tools\HEXAGON_Tools\19.0.07\Documents\PDF_Documents\80-N2040-64_AA_Hexagon_v81_PRM.pdf`
- [ggml-hexagon ION mempool analysis](https://github.com/ggml-hexagon/ggml-hexagon/blob/self-build-jz/docs/backend/jz-ggml-hexagon/ion-mempool-vs-perbuffer-analysis-20260713.md)

## What changed

- IDL 0.2.0 adds v2 read/write/copy calls with worker, engine, tuning, DSP-time,
  checksum and PMU byte results. Legacy methods remain and route to one-worker
  corrected implementations.
- A versioned `libcdsp_peak_skel_v3_v*.so` module name prevents a persistent Windows
  CDSP process from reusing the old 0.1 method table.
- HVX hot loops are handwritten assembly. Read rotates v0-v7 without arithmetic
  or vector stack spills. Copy pipelines a load with the preceding store in the
  same packet. Normal and `:nt` paths are available.
- One FastRPC invocation creates 1/2/4/8 QuRT DSP workers, gives each a distinct
  contiguous range, locks one HVX-128 context per worker, synchronizes start,
  and joins after completion.
- Write and copy execute `syncht` before their end timestamp. Full copy `memcmp`
  and full write-pattern verification execute after timing.
- UDMA is protected by `qurt_user_dma_dmsyncht()` capability probing. Type-0
  descriptors use aligned 1 MiB transfers, ordered chains and explicit
  completion. DDR-to-8 MiB-VTCM and VTCM-to-DDR implement directional read and
  write; DDR-to-DDR implements copy. Cached/coherent and uncached/bypass modes
  are selectable.
- Only the small QuRT PMU and user-DMA syscall objects are linked into the skel.
  Linking the complete `libqurt.a` incorrectly replaced the device thread
  runtime and was rejected during validation.
- Windows FastRPC on this driver hangs when one rpcmem allocation exceeds about
  32 MiB. A 64-512 MiB total pool is therefore built from stable 31 MiB windows
  with 1 MiB offset padding. Long samples rotate through all windows.
- DSP calls longer than roughly 50-100 ms are not reliable on this Windows CDSP
  session. A reported >=500 ms sample accumulates watchdog-safe ~20 ms DSP
  sub-batches. PMU and completion synchronization are applied to every batch;
  host mapping time is excluded.

## PMU measurement

The v81 AXI request events are counted and converted to actual bus bytes:

| Direction | Request size | Event |
|---|---:|---:|
| read | 32 / 64 / 128 / 256 B | 0x41 / 0xce / 0x3f / 0xcd |
| write | 32 / 64 / 128 / 256 B | 0x43 / 0xcf / 0x46 / 0x55 |

`pmu_verified=1` requires the directionally relevant AXI byte rate to be within
25% of logical traffic. Autotune candidates that fail this check cannot win.
This rejected L2FETCH cases whose extra speculative reads made logical and bus
traffic diverge. If counters are unavailable, logical throughput is still
shown but is not described as verified DDR bandwidth.

## Final 256 MiB sustained copy runs

Configuration: UDMA, uncached RPCMEM, source/destination bypass enabled,
1 DMA engine, 31 MiB stable windows, total pool 256 MiB, `--power max`, five
samples, each at least 500 ms accumulated DSP time, full comparison after every
sub-batch.

| Run | DSP time (ms) | Logical/AXI total GB/s | AXI read GB/s | AXI write GB/s |
|---:|---:|---:|---:|---:|
| 1 | 505.409 | 160.67 | 80.33 | 80.33 |
| 2 | 513.622 | 158.10 | 79.05 | 79.05 |
| 3 | 516.443 | 157.23 | 78.62 | 78.62 |
| 4 | 516.308 | 157.27 | 78.64 | 78.64 |
| 5 | 509.377 | 159.41 | 79.71 | 79.71 |

- Median: **158.10 GB/s**
- Best: **160.67 GB/s**
- Mean: 158.54 GB/s
- Population standard deviation: 1.33 GB/s
- CV: **0.84%** (stable; threshold 5%)
- Correctness: pass
- PMU linearity/traffic agreement: pass

## Directional UDMA and HVX results

The directional UDMA paths use the 8 MiB VTCM page reported by the platform.
The table includes five sustained 256 MiB-pool runs (>=500 ms DSP time) plus
the best short directional probe observed during tuning:

| Path | Logical GB/s | AXI read GB/s | AXI write GB/s | Verified |
|---|---:|---:|---:|:---:|
| DDR -> VTCM read, sustained median / best | 125.78 / 128.88 | same as logical | 0.00 | yes |
| VTCM -> DDR write, sustained median / best | 118.23 / 121.07 | 0.00 | same as logical | yes |
| DDR -> VTCM read, short tuning best | 145.12 | 145.12 | 0.00 | yes |
| VTCM -> DDR write, short probe best | 129.47 | 0.00 | 129.47 | yes |
| DDR -> DDR copy, uncached | 153-160 | half total | half total | yes |
| DDR -> DDR copy, cached | 56.95-57.80 | half total | half total | yes |

Sustained directional statistics:

| Scenario | Runs (GB/s) | Median | Best | CV |
|---|---|---:|---:|---:|
| DDR -> VTCM read | 128.88, 128.81, 125.78, 124.58, 124.68 | 125.78 | 128.88 | 1.52% |
| VTCM -> DDR write | 121.07, 120.15, 118.23, 117.08, 116.74 | 118.23 | 121.07 | 1.43% |
| DDR -> DDR copy (read+write) | 160.67, 158.10, 157.23, 157.27, 159.41 | 158.10 | 160.67 | 0.84% |

The best stable explicit HVX configuration was 8 workers, `:nt`, no L2FETCH.
For a 64 MiB total pool, five >=500 ms samples produced:

| Scenario | Runs (GB/s) | Median | Best | CV |
|---|---|---:|---:|---:|
| read | 36.48, 36.92, 36.08, 35.94, 36.40 | 36.40 | 36.92 | 0.94% |
| write | 70.85, 70.88, 70.85, 70.83, 70.85 | 70.85 | 70.88 | 0.02% |
| copy (read+write) | 36.85, 36.02, 37.00, 36.94, 36.52 | 36.85 | 37.00 | 0.99% |

Selected 64 MiB comparisons:

| Scenario/configuration | GB/s | PMU observation |
|---|---:|---|
| HVX read, cached, NT, no prefetch | 36.84 | 36.84 read |
| HVX read, uncached, NT, no prefetch | 37.58 | 37.58 read |
| HVX write, cached, NT | 70.91 | 70.91 write |
| HVX write, cached, normal | 52.51 | 51.50 write |
| HVX copy, cached, NT, no prefetch | 37.73 | 18.87 read + 18.87 write |
| HVX copy, uncached, NT, no prefetch | 36.94 | 18.47 read + 18.47 write |
| UDMA copy, uncached/bypass | 158.03 | 79.01 read + 79.01 write |

## Baseline comparison

| Scenario | Original GB/s | Corrected stable result GB/s | Improvement |
|---|---:|---:|---:|
| read | 16.61 | 125.78 UDMA sustained median | 7.57x |
| write | 53.34 | 118.23 UDMA sustained median | 2.22x |
| copy (read+write) | 21.39 | 158.10 UDMA sustained median | 7.39x |

The former 53-134 GB/s write figures did not include a final `syncht` and could
represent L2/write-buffer acceptance. All corrected figures include completion
before the timer ends. HVX-only comparisons remain available to separate core
load/store behavior from UDMA.

## Disassembly acceptance

The v81 signed skel disassembly shows:

- read hot loop: eight consecutive `vN = vmem(...):nt` loads and no stack VMEM
  store;
- copy hot loop: packetized `vN = vmem(...)` with `vmem(...) = vN-1`;
- no checksum accumulation or per-vector spill in the unrolled hot blocks;
- `syncht` before the worker records end cycles/time;
- UDMA path calls protected `qurt_user_dma_dmsyncht` and does not execute raw
  DMA when the probe is unsupported.

## Reproduction

```powershell
cd C:\data\cdsp_peak
.\scripts\build_windows.ps1

# Validated defaults: UDMA + uncached/bypass when supported.
.\build-windows\cdsp_peak.exe --scenario mem-read,mem-write,mem-copy `
  --size-mib 256 --min-ms 500 --power max --pmu on

# Explicit HVX matrix.
.\build-windows\cdsp_peak.exe --scenario mem-read --engine hvx `
  --cache uncached --threads 8 --size-mib 64 --min-ms 100 `
  --prefetch auto --pmu on --autotune
```

Run on AC power in Windows Best performance mode. Do not run multiple CDSP
benchmarks concurrently because PMU counters are cluster-global.
