# cdsp_peak

Small FastRPC/QAIC benchmark for Hexagon v68+ CDSP.

This project is intentionally small and local-machine oriented. It assumes the
FastRPC runtime, DSP firmware, and CDSP dynamic libraries are already installed
on the target machine.

It measures a narrow first set of synthetic limits:

- `rpc-null`: host-visible FastRPC call overhead.
- `fp32-vmuladd`: HVX FP32 vector multiply plus add.
- `fp16-vmpyacc`: HVX FP16 vector multiply-accumulate.
- `qf16-vmpyadd`, `qf32-vmpyadd`: HVX qfloat multiply plus add.
- `int8-vrmpyacc`, `int8-vrmpy-add`: fixed-input diagnostic variants for
  comparing mathematically equivalent int8 accumulation forms.
- `mem-read`, `mem-write`, `mem-copy`: shared `rpcmem` DDR bandwidth.
- `hmx-resource`, `hmx-cached`, `hmx-lock`: experimental v68 HMX resource
  probes for VTCM acquire, cached acquire, and HMX lock.
- `hmx-int8-ub`, `hmx-int8-cm-ub`, `hmx-int8-uh`, and the `hmx-int8-*-x*`
  burst variants: experimental v68 HMX int8 tile instruction probes, included
  in the default `all` scenario.
- `hmx-int8-uh2x2-full-x64`: experimental v69+ HMX int8 probe that stores the
  wider `acc:2x2` unsigned-half accumulator shape. It is included in `all`
  only when the detected DSP architecture is v69 or newer.
- `hmx-int8-ub-adeep32`: experimental activation-deep instruction probe.
- `hmx-int8-ub-wdeep-full-x64`, `hmx-int8-ub-wdeep-full-x256`: validated
  dense A8W8 weight-deep tile tests using both accumulator banks.
- `hmx-fp16-hf-x64`: experimental HMX FP16 tile probe using the same
  `activation.hf`/`weight.hf` issue pattern as llama.cpp, with HMX output scale
  set to 1.0.
- `hmx-int4-ub-wn2x-full-x64`: experimental v73+ HMX probe for
  `activation.ub` with `weight.n:2x`. It is included in `all` only when the
  detected DSP architecture is v73 or newer.

## Requirements

Default paths assume this sibling directory layout:

```text
hexagon-experiment/
  QAIC/
  Hexagon_open_access.Core.19.0.02.Linux-ARM64/
  cdsp_peak/
```

Required host pieces:

- FastRPC headers and libraries, normally under `/usr/include/fastrpc` and
  linkable as `-lcdsprpc`.
- `rpcmem` support and working CDSP FastRPC access.
- QAIC built from the open-source Qualcomm QAIC repository.
- LLVM/clang for the AArch64 host build.
- Hexagon Open Access tools for `hexagon-clang` and Hexagon target headers.
- `libbsd` for the generated QAIC host stub link.
- Optional Android push/run targets require `adb` and an arm64 Android device
  whose shell user can use FastRPC/CDSP.

The build does not require Hexagon SDK headers. The small subset of
`HAP_power_set` ABI declarations used for power voting lives in this tree.
The Android build targets do not require the Android NDK; they use clang's
`aarch64-linux-android` target plus a small local bionic entry point. By
default they generate local bionic linker stubs and copy the Hexagon SDK
Android `libcdsprpc.so` into `build/android/sysroot`; no root access is needed
for the build. Runtime access still depends on Android device permissions and
SELinux policy.

The Makefile variables can be overridden if your tree differs:

```sh
make -C cdsp_peak \
  QAIC=/path/to/qaic \
  HEXAGON_TOOLS_ROOT=/path/to/Hexagon_open_access.Core.19.0.02.Linux-ARM64 \
  FASTRPC_INC=/path/to/fastrpc/include
```

## Build

```sh
make -C cdsp_peak
```

## Windows ARM64 / Windows on Snapdragon

The original `Makefile` is still the Linux/Android path. On native Windows
ARM64, use the CMake path instead; it follows the llama.cpp Snapdragon backend
model:

- host code is built with Visual Studio/LLVM `clang-cl` for Windows ARM64;
- QAIC is the Hexagon SDK `ipc/fastrpc/qaic/WinNT/qaic.exe` and uses `-mdll`;
- `libcdsprpc.dll` is loaded at runtime from the Qualcomm driver package, not
  linked from the SDK;
- Hexagon skels remain DSP-side ELF `.so` files and are copied beside
  `cdsp_peak.exe`.

With Hexagon SDK installed at `C:\Qualcomm\Hexagon_SDK\6.6.0.0`:

```powershell
cd C:\data\cdsp_peak
.\scripts\build_windows.ps1
```

The direct command sequence is:

```powershell
$cmd = 'call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat" arm64 && "C:\Qualcomm\Hexagon_SDK\6.6.0.0\tools\cmake-3.28.3-windows-arm64\bin\cmake.exe" -S . -B build-windows -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER="C:/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/Llvm/ARM64/bin/clang-cl.exe" -DCDSP_PEAK_SDK_ROOT="C:/Qualcomm/Hexagon_SDK/6.6.0.0" -DHEXAGON_TOOLS_ROOT="C:/Qualcomm/Hexagon_SDK/6.6.0.0/tools/HEXAGON_Tools/19.0.07" && "C:\Qualcomm\Hexagon_SDK\6.6.0.0\tools\cmake-3.28.3-windows-arm64\bin\cmake.exe" --build build-windows -j 4'
cmd.exe /d /s /c $cmd
```

Run a small probe from the build directory:

```powershell
.\build-windows\cdsp_peak.exe --scenario rpc-null --min-ms 1 --power none --unsigned-pd optional
```

If `remote_handle_open` fails with `0x80000406`, the host executable compiled
and reached the Windows FastRPC driver, but the DSP skel was not loadable. On
Windows this commonly means the `.so` files need a signed catalog accepted by
the NPU driver. Create/import a test-signing certificate as described in
llama.cpp `docs/backend/snapdragon/windows.md`, install the Windows Driver Kit
so `inf2cat.exe` is available, set `HEXAGON_HTP_CERT` to the `.pfx`, enable
Windows test-signing if needed, then rebuild:

```powershell
$env:HEXAGON_HTP_CERT="C:\Users\you\Certs\ggml-htp-v1.pfx"
$env:HEXAGON_HTP_CERT_PASSWORD="optional-pfx-password"
.\scripts\build_windows.ps1
```

The signed build emits `cdsp_peak_skel.cat` beside `cdsp_peak.exe` and the
`libcdsp_peak_skel_v4_v*.so` files. The v4 filename is intentional: it avoids
reusing a persistent CDSP module that was previously opened with the 0.1 IDL.

### Memory bandwidth benchmark

The memory methods introduced in IDL 0.2.0 are unchanged in IDL 0.3.0. Memory scenarios use one FastRPC call and
`--threads` DSP workers, not one host FastRPC session per worker. `--size-mib`
is the total source/destination pool size. Windows FastRPC cannot reliably map
a single allocation larger than 32 MiB on the tested driver, so pools are made
from stable 31 MiB windows (plus up to 1 MiB offset padding) and rotated during
long samples.

```powershell
.\build-windows\cdsp_peak.exe --scenario mem-read,mem-write,mem-copy `
  --size-mib 256 --min-ms 500 --power max

.\build-windows\cdsp_peak.exe --scenario mem-copy --engine udma `
  --cache uncached --size-mib 256 --min-ms 500 --pmu on

.\build-windows\cdsp_peak.exe --scenario mem-read --engine hvx `
  --cache cached --threads 8 --prefetch auto --autotune
```

Options include `--engine auto|hvx|udma`,
`--cache auto|cached|uncached`, `--prefetch auto|none|l2`,
`--nt auto|on|off`, `--pmu on|off`, `--offset-kib`, and `--autotune`.
`auto` uses UDMA with uncached/bypass mappings when it is available; explicit
`hvx` exposes the worker/L2FETCH tuning space. Directional UDMA tests request
VTCM through the v2 compute-resource API and use the actual allocation size,
with progressively smaller single-page requests as a compatibility fallback.
This supports both v81's 8 MiB page and v68 systems with 4 MiB pages.

Every write/copy timing includes completion synchronization. Output separates
logical bandwidth from PMU-observed AXI read/write/total bandwidth and marks
`pmu_verified=1` only when observed traffic agrees with the requested bytes.
Long samples are accumulated from watchdog-safe DSP sub-batches; `dsp_ms` is
the accumulated timed DSP duration and excludes FastRPC mapping overhead.
The tested v68 Windows FastRPC user process cannot safely reconfigure the
cluster-global AXI PMU events even though the v68 hardware has eight PMU
counters. On that target `--pmu on` prints a warning and continues with logical
bandwidth (`pmu_valid=0`); autotune remains usable but is not PMU-verified.

Install the runnable files into one directory:

```sh
make -C cdsp_peak install
./cdsp_peak/install/cdsp_peak --scenario all
```

The install directory can be overridden:

```sh
make -C cdsp_peak install INSTALL_DIR=/tmp/cdsp_peak
/tmp/cdsp_peak/cdsp_peak --scenario all
```

Build and push an Android shell runnable package:

```sh
make -C cdsp_peak android-prepare-sysroot
make -C cdsp_peak android-install
make -C cdsp_peak android-push
make -C cdsp_peak android-run RUN_ARGS="--iterations 1 --size-mib 1"
```

`android-prepare-sysroot` does not contact the device. It creates small local
link-time stubs for `libc.so`, `libdl.so`, `libm.so`, `liblog.so`, and
`ANDROID_FASTRPC_NAME`. The FastRPC stub is only for linking; by default it is
not installed or pushed, so the binary uses the device's real
`/vendor/lib64/libcdsprpc.so` at runtime. `android-install` then places
`cdsp_peak`, `libcdsp_peak_stub.so`, and all generated
`libcdsp_peak_skel_v*.so` files in `build/android/install`.
`android-push` copies that directory to `/data/local/tmp/cdsp_peak` by default.
`android-run` uses `--unsigned-pd optional` by default: it tries to enable
unsigned PD and continues to `remote_handle_open` if the control call is not
supported by that device. Override `ADB=...`, `ANDROID_API=...`,
`ANDROID_FASTRPC_NAME=...`, `ANDROID_UNSIGNED_PD=0|1|optional`, or
`ANDROID_PUSH_DIR=...` if needed. If the Android dynamic linker cannot see the
device FastRPC library, provide a real device library and explicitly bundle it:

```sh
adb pull /vendor/lib64/libcdsprpc.so /tmp/libcdsprpc.so
make -C cdsp_peak android-run \
  ANDROID_FASTRPC_LIB=/tmp/libcdsprpc.so \
  ANDROID_BUNDLE_FASTRPC=1 \
  RUN_ARGS="--iterations 1 --size-mib 1"
```

Do not bundle the small Hexagon SDK Android FastRPC library unless you have
confirmed it is a real implementation on your SDK version; some SDK packages
ship a stub that returns failure from the FastRPC entry points.

`make android-fetch-sysroot` is also available as an explicit device-pull
variant, but it may require root or permissive SELinux rules on production
devices and is not used by the default Android build.

The `run` target accepts make/environment variables:

```sh
make -C cdsp_peak run
THREADS=1 make -C cdsp_peak run
SCENARIO=qf32-vmpyadd THREADS=2 RUN_ARGS="--min-ms 100 --size-mib 1" make -C cdsp_peak run
```

Useful options:

```sh
./cdsp_peak/build/host/cdsp_peak --scenario fp16-vmpyacc,qf16-vmpyadd,int8-vrmpyacc --min-ms 500
./cdsp_peak/build/host/cdsp_peak --scenario int8-vrmpyacc,int8-vrmpy-add --iterations 1000000
./cdsp_peak/build/host/cdsp_peak --scenario qf32-vmpyadd,int8-vrmpy-add --threads 2
./cdsp_peak/build/host/cdsp_peak --scenario mem-copy --size-mib 128
./cdsp_peak/build/host/cdsp_peak --scenario hmx-resource,hmx-cached,hmx-lock --iterations 1
timeout 10s ./cdsp_peak/build/host/cdsp_peak --scenario hmx-int8-cm-ub --iterations 1
timeout 60s ./cdsp_peak/build/host/cdsp_peak --scenario hmx-int8-ub-full-x64 --min-ms 300 --size-mib 1
timeout 60s ./cdsp_peak/build/host/cdsp_peak --scenario hmx-int8-uh2x2-full-x64 --min-ms 300 --size-mib 1
timeout 60s ./cdsp_peak/build/host/cdsp_peak --scenario hmx-int8-ub-adeep32,hmx-int8-ub-wdeep-full-x64 --min-ms 300 --size-mib 1
timeout 60s ./cdsp_peak/build/host/cdsp_peak --scenario hmx-fp16-hf-x64,hmx-int4-ub-wn2x-full-x64 --min-ms 300 --size-mib 1
./cdsp_peak/build/host/cdsp_peak --scenario all --power none
./cdsp_peak/build/host/cdsp_peak --reset
```

`make install` copies `cdsp_peak`, `libcdsp_peak_stub.so`, and
all generated `libcdsp_peak_skel_v*.so` files into `INSTALL_DIR`. The
executable has `$ORIGIN` rpath for the host stub, and at startup it sets
`ADSP_LIBRARY_PATH` and `DSP_LIBRARY_PATH` to its own directory when skel
libraries are installed beside the executable. This avoids FastRPC multi-path
lookup quirks.

`make clean` removes generated QAIC sources, objects, binaries, and DSP shared
objects under `build/`. It does not remove `INSTALL_DIR`.

## Notes

The build emits v68, v69, v73, v75, v79, and v81 DSP skel libraries by default.
At startup, the host uses `DSPRPC_GET_DSP_INFO`/`ARCH_VER` to select only an
exactly matching skel architecture; unsupported intermediate or newer
architectures fail instead of falling back to a nearby skel. HMX scenarios that
need newer HMX encodings can declare a minimum default architecture, so
`--scenario all` skips `hmx-int8-uh2x2-full-x64` on v68 while still allowing it
to be requested explicitly. `mem-copy` reports touched bytes as read plus
written bytes, so its GB/s number is twice the copied payload size. When
`--threads` is omitted,
`cdsp_peak` uses the FastRPC-reported `HVX_SUPPORT_128B` count as the default
thread count. For memory scenarios it is the number of DSP workers inside one
call; compute scenarios also use one RPC with gated DSP workers. The
`count` column is total calls for `rpc-null`, total iterations for compute
scenarios, and total repeats for memory scenarios. Enabled int8 scenarios share
one per-thread iteration count so their checksums are directly comparable. Use
`--threads` inside one `cdsp_peak` process; running multiple benchmark
processes against the same CDSP domain concurrently can leave FastRPC open calls
blocked until the domain recovers or is reset externally.

The banner prints FastRPC-reported capability fields such as VTCM page/count and
HMX depth/spatial support. These are advisory capability values, not proof that
every HMX tile instruction sequence is usable.

The default power mode is `--power max`, matching the llama.cpp Hexagon path:
the DSP code votes for compute client class, DCVS performance mode with max
core and bus corners, sleep disable, HVX power-up, and HMX power-up. Use
`--power none` for baseline runs without these HAP power votes. The banner
prints `power=` and `power_mask=` so results record which votes were applied.

## Compute / HMX validation and reporting

Run `scripts/validate_compute.ps1` on Windows after `scripts/build_windows.ps1`.
It explicitly excludes memory, saves raw output and binary SHA-256 hashes, and
runs all vector/HMX scenarios with `--min-ms 100 --samples 5`. SDK 6.6.0.0 /
compiler 19.0.07 builds v68/v69/v73/v75/v79/v81; current device validation covers
v81, plus the v73 subset described in [the v73 compatibility report](results/v73-ieee-compatibility-2026-09-20.md). See [the initial review](results/old/vector-hmx-review-2026-09-20.md).
Historical result files describe older binaries and are not evidence for this
implementation. ABI 0.3.0 uses the v4 skeleton filename to avoid stale modules.

Compute and mathematical HMX scores use DSP elapsed microseconds, with one MAC
counted as two operations. Calibration is followed by independent samples; the
median duration determines the score. DSP duration ranges and host time are
reported separately. Samples shorter than 1 ms report `nan` throughput. Vector
threads run within one RPC; timing spans the earliest worker start through the
latest worker finish, including any scheduling gaps. These are synthetic
resident-data instruction/tile rates, not whole-model or whole-NPU throughput.

Native IEEE HVX scenarios (`fp32-vmuladd` and `fp16-vmpyacc`) are enabled only
for v79/v81 builds. Older architectures print `SKIP` with no score; use the
separately labeled QFloat scenarios there. Do not force `-mhvx-ieee-fp` on
v68/v69/v73/v75. On X1E78100/v73, those forced IEEE instructions returned zero
for nonzero reference cases. HMX FP16 is a separate path and passes validation
on that device.

Each vector scenario first checks scalar references at 1, 2, and 17 iterations.
Timed FP16 results stay finite by using `a += a * -2`, which changes only the
sign. INT8 checks use defined modulo-32-bit accumulation. FP32 checks account
for separate multiply/add rounding. QFloat outputs are converted in registers
before calls or stores: v79/v81 keep extended state outside ordinary vector
memory. Short QFloat checks allow 4% relative error; long runs check finite,
positive outputs. QFloat rows remain separately named and should not be
presented as generic IEEE FP16/FP32 results.

`hmx-fp16-hf-x64` is a validated FP16 tile test: 64 products of
32 x 32 by 32 x 32, totaling 4,194,304 operations per repeat. All VTCM tile
bases and the output are 2 KB aligned. Scale is 1.0, and the all-one output
is 2048 in every FP16 element.

`hmx-int8-ub`, `hmx-int8-ub-x16`, and `hmx-int8-ub-full-x16/x32/x64`
validate U8 activation by signed INT8 weight products with a 64 x 32 by
32 x 32 shape. Each activation/weight pair represents 131,072 operations;
burst length multiplies this count. One `after:sat.ub` store writes the full
2 KB output. The historical `full` names are retained for CLI compatibility;
`ub-x16` and `ub-full-x16` are now equivalent, not different compute capacity.
Output scale compensates for burst accumulation and avoids saturation for
benchmark inputs. Before reporting throughput, nine FP16 / ten INT8 input patterns (including
random values, signed weights, full-width INT8 values, and edge-element impulses) are compared against
a scalar matrix reference at every output element. Every timed output is also
checked against its expected value. Any failure aborts the scenario.

`hmx-int8-ub-wdeep-full-x64/x256` uses a 64 x 32 activation matrix and
32 x 64 weight matrix. Two distinct 32-column weight tiles feed two accumulator
banks; two consecutive `after:sat.ub` stores retrieve both banks into 4 KB.
Twelve scalar-reference cases check all 4096 output elements, including separate
activation of each weight bank. The x256 variant executes 16 hardware-loop
iterations containing 16 activation/weight pairs each. Its count is
`64 * 32 * 64 * 256 * 2 = 67,108,864 ops/repeat`. Bias scaling compensates for
the burst length. On X2E94100/v81 it measured **80.45 dense INT8 TOPS** with
nine independent samples of approximately 875 ms each. Timed operands are
all ones (no zero weights or activations); no sparse instruction form is used.
See [the 80 TOPS validation report](results/int8-80tops-validation-2026-09-20.md).

The `cm`, `uh`, `uh2x2`, activation-deep, and INT4 rows remain
instruction probes. They report activation/weight packet rate in `Mpkt/s`,
`verified=0`, and no TOPS: their mathematical output mapping is not established.
Changing the store width or using `acc:2x2` does not establish twice the MACs.
The INT4 probe is A8W4 (`activation.ub` with `weight.n:2x`), not A4W4;
there is currently no validated INT4 TOPS result.

Resource/cached/lock rows report host microseconds per call. Resource requests
use the SDK's official `HAP_compute_res.h` types and a supported contiguous
VTCM page size. Layout bounds and an output-tail guard are checked. Successful
resource acquisition or a stable checksum alone does not validate arithmetic.

The currently generated HMX instruction packets can be inspected with:

```sh
make -C cdsp_peak inspect INSPECT_ARCH=v68
../Hexagon_open_access.Core.19.0.02.Linux-ARM64/Tools/bin/hexagon-llvm-objdump \
  -d --mcpu=hexagonv68 --mattr=+hmx,+hmxv68 \
  cdsp_peak/build/dsp/v68/cdsp_peak_hmx.o
```

For newer output use `INSPECT_ARCH=v73`, `v75`, `v79`, or `v81`; the 2x2 path
should disassemble to
`mxmem(...):before:retain:sat.uh = acc:2x2` and
`mxmem(...):after:sat.uh = acc:2x2` stores.
The PRM-aligned experiments should show `activation.ub = mxmem(...):deep` and
`weight.b = mxmem(...):deep` packets. The FP16 and int4 probes should show
`activation.hf = mxmem(...)`/`weight.hf = mxmem(...)` packets and
`weight.n = mxmem(...):2x`, respectively.
