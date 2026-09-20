# Vector / HMX 首次本机复核与修复

**后续更新：已验证 weight-deep 的两个累加器布局，并新增 x256 测试，实测 dense A8W8 80.45 TOPS。见 [80 TOPS 后续验证报告](../int8-80tops-validation-2026-09-20.md)。以下保留首次修复阶段的 40.89 TOPS 结果；其中 weight-deep“未验证”的状态已被后续结论取代。**

本报告替代前一版仅静态审查的结论。没有使用旧 results 跑分作为本次结论依据，也没有修改或运行 memory 测试。

## 本次环境与可复现结果

- 本机：Snapdragon X2 Elite Extreme X2E94100，Windows 11 企业版；DSP v81，8 个 128-byte HVX 上下文。
- SDK：C:/Qualcomm/Hexagon_SDK/6.6.0.0；Hexagon Tools 19.0.07；Release 构建，默认 `--power max`。
- 源码基线提交及实际 exe / 各架构 skeleton SHA-256 见 [metadata.json](2026-09-20-x2e94/metadata.json)。源码包含本次未提交修改；不能只凭基线提交复现。
- [最终原始日志](2026-09-20-x2e94/compute-hmx.txt)：22 项 vector/HMX；DSP 时间校准到至少 100 ms，随后固定次数独立采样 5 次，报告中位数。
- [复测脚本](../../scripts/validate_compute.ps1)：先执行 `scripts/build_windows.ps1`，然后执行 `scripts/validate_compute.ps1 -OutputDirectory results/compute-current`。脚本明确列出 compute/HMX 项目，不使用 `--scenario all`。
- 所有支持的 v68/v69/v73/v75/v79/v81 构建通过；只有 v81 做了实际硬件运行。其他架构不应复用本机的通过结论。

| 精度/路径 | 测试项 | 本机 DSP 吞吐 | 对外使用范围 |
|---|---|---:|---|
| FP16 HMX | hmx-fp16-hf-x64 | 18.829 TFLOPS | 已通过矩阵参考验证的 FP16 驻留 tile 微基准 |
| INT8 HMX | hmx-int8-ub-full-x64 | 40.894 TOPS | U8 activation × S8 weight，即 A8W8；输出经过缩放和 U8 饱和转换 |
| INT4 HMX | hmx-int4-ub-wn2x-full-x64 | 无有效 TOPS | A8W4 指令探针，仅报告 312.00 Mpkt/s；不是 A4W4 |
| FP16 HVX | fp16-vmpyacc | 0.541 TFLOPS | 有限值向量乘加微基准，8 个 DSP worker |
| FP32 HVX | fp32-vmuladd | 0.288 TFLOPS | 分别舍入的乘法、加法微基准 |
| INT8 HVX | int8-vrmpyacc | 2.163 TOPS | U8×S8 点积累加形式 |
| INT8 HVX | int8-vrmpy-add | 4.325 TOPS | 同样数学运算的独立点积再相加形式 |
| QF16 / QF32 HVX | qf16-vmpyadd / qf32-vmpyadd | 0.961 / 0.481 TFLOPS | 单列 QFloat 路径，不替代普通 FP16/FP32 项 |

这些是分别运行的微基准结果，不能将 HVX 与 HMX 或同类测试项相加。HMX 计时包括 tile 指令、累加器清零和输出写回；不包括 FastRPC、资源获取、主机数据搬运、参考验证。日志单列 host 吞吐。没有测试结构化稀疏加速，也没有测量端到端模型推理速度或证明整颗 NPU 的理论峰值。

可采用的表述：**“在 Snapdragon X2 Elite Extreme X2E94100、默认最高性能请求下，cdsp_peak 的 VTCM 驻留矩阵微基准实测 FP16 18.83 TFLOPS、A8W8 40.89 TOPS，MAC 按 2 ops 计，5 次采样中位数。”** INT4 目前没有可随之发布的有效 TOPS 数据。

## 上次提出的问题逐项核实

### 1. HMX 运算量与输出宽度混淆：确认，已修复计数和输出

旧普通 UB 输入只准备 1 KB activation，输出写回/解释不完整。实际验证当前 UB 路径为 `A[64][32] × W[32][32]`，A 2 KB、W 1 KB、输出 2 KB；每对 activation/weight 为 `64×32×32×2 = 131072 ops`。

`before` 与 `after` 不能解释为两个独立的矩阵半块。本机旧 before 路径没有给出预期的新结果；修复后的普通 UB 系列只用一次 `after:sat.ub` 写回完整输出。x16/x32/x64 按实际发出的 16/32/64 对指令乘计数，不能因增加 store 或变成 16-bit output 就翻倍 MAC。`ub-x16` 与 `ub-full-x16` 现在等价，保留名字只为兼容 CLI。

INT8 scale 每次显式初始化：本机该转换路径的有效比例包含 1/512，采用 half 编码 `0x6000`，再按 burst 长度调整为 512/burst。因此全 1 输入各输出为 32，避免长 burst 饱和到 255。此规则已被参考测试验证，并非仅根据 checksum 推断。

UH、UH2x2、CM、adeep、wdeep 和 weight.n:2x 尚缺完整输出布局/运算量证明。其错误的 TOPS 口径已移除，统一标记 `verified=0`，只报告已知指令对的吞吐 `Mpkt/s`。尤其不能把此前 UH2x2 / INT4 数字机械除以二后当作已修正算力。

### 2. 有 checksum、无正确性验证：确认，已补齐有效算力路径

重新构建旧实现并在本机运行，普通 UB 再次出现零输出指纹；FP16 也未得到完整预期 tile。由此确认问题不只是旧 results 过时。

修复后 FP16 全 1 输入：每个元素为 2048，完整 1024 元素 hash 为 `0x19ded341c433e325`。INT8 全 1 输入：完整 2048 元素为 32，hash 为 `0x0a6dd1a982a6c325`。

验证不以这些 hash 为充分依据：

- FP16 9 组、每种有效 INT8 模式 10 组矩阵测试，逐元素对照独立标量矩阵乘法。
- 包含全 1、行/列模式、单位矩阵、随机输入、负权重、首末元素单点测试；FP16 另测负 activation。
- INT8 另测 127/-64 权重及 200/100 activation，确认高位和符号，避免只用小数值掩盖位宽错误。
- 每次定时运行后还逐元素检查固定输入的预期输出；错误直接返回失败，不能继续报告吞吐。
- VTCM 输出尾部 2 KB 哨兵检查越界；该检查也用于未确认语义的指令探针。但哨兵通过不代表这些探针数学正确。

参考测试覆盖当前矩阵映射和合成输入；不是穷举所有 FP16 舍入、异常值及任意量化 scale 的数值认证。

### 3. VTCM 申请页大小与对齐：确认，已修复

使用 SDK 官方 `HAP_compute_res.h` 类型/函数声明，删除手写接口结构。连续页申请在合法的 4 KB、16 KB、64 KB、256 KB…档位中向上选择；检查实际返回范围，cache_mode 使用实际请求值。

activation、weight、bias、output 现在显式 2 KB 对齐。旧 FP16 output 位于 base+5376；本机将其改为 2 KB 对齐后，写回才覆盖全部预期结果。这是本次实机验证确认的故障，不再只是根据其他指令的对齐契约推测。最终 HMX 写回后，在 DSP 计时区间内对实际输出地址执行 volatile 标量读取，再记录结束时间。

### 4. HVX FP16 溢出、QFloat 输出状态：确认并修正上次描述

FP16 旧输入的 `a += a*b` 随迭代增长，无法代表稳定有限输入。现在 `b=-2`，每次恰好切换 a 的符号，保持 8 条独立累加链。标量参考按迭代奇偶校验所有元素。编译产物仍保留计算循环；intrinsic 可能被编译器展开成多条指令，因此该行是此实现吞吐，不宣称单条原生 FMA 的理论峰值。

上次用 v73 文档概括所有 QFloat 架构不严谨：v79/v81 的 QFloat 有普通内存不能保存的寄存器扩展状态。将 accumulator 先写入普通数组、再转换的实测检查失败；修复为循环结束后、任何普通存储/函数调用前立即转回 hf/sf，检查通过。末尾 8 条转换包含在时间里，不额外计入 MAC。

所有向量项目先做 1/2/17 次标量参考检查。FP16、FP32、INT8 每次长跑也检查所有元素；INT8 按 uint32 模加校验。QFloat 短测允许 4% 相对误差加小绝对误差，长测只检查有限且为正；不得将它描述成对长序列完整高精度参考验证。

### 5. 计时区间、并行及单样本：确认，已修复

新增 DSP 微秒时间回传。主 score 使用 DSP 时间，单列 host 时间/吞吐。小于 1 ms 的样本标记 `timing_valid=0`，score 为 nan。资源类探针改报 host us/call；中位数按 host 时间排序。

旧 host 多 RPC worker 的相对 cycles 最大值不能代表整组实际用时，而且本机存在显著错峰。现在一次 RPC 创建独立栈的 DSP worker，用 semaphore gate 放行，按共享 DSP 时钟的最早开始至最晚结束计算；启动偏差、调度空洞都计入实际跨度。不是把各线程局部速率直接相加。每个 worker 显式获取 HVX 上下文，参考验证在计时区间外。

补测 1/2/8 worker 的 FP16 为约 67.58/135.17/540.66 GFLOPS，INT8 独立乘加为约 540.67/1081.31/4325.22 GIOPS，扩展关系符合该机器的实际并行能力。新增 `--samples`，校准后独立采样并报告中位数与 min/max DSP 时间。ABI 升到 0.3.0，skeleton 改为 v4，避免装载旧模块。

## 测试项是否有实际意义

- FP32、FP16、QFloat、两种 INT8 vector：比较编译器生成代码、累加依赖和实际吞吐，有意义；不是完整 AI 模型。
- HMX 普通 UB、FP16：现在既有参考结果，也有计数依据，可以报告限定条件下的矩阵微基准吞吐。
- x16/x32/x64：观察固定开销摊薄及吞吐收敛，有意义；当前多个 burst 同平台性能近似不是多份可累加算力。
- resource/cached/lock：接口可用性及调用开销诊断，不表示 AI 算力。
- CM/UH/UH2x2/deep/INT4：保留为指令探针有研究意义，目前没有经过验证的数学算力含义。INT4 权重填充从 byte 0x01 改为 0x11，使两个 nibble 都是 1；这仍不足以证明符号、排列及整个 A8W4 矩阵形状，更不等于 A4W4 或稀疏加速。

## 检查范围与材料

- 最终构建与 v81 指令检查见 [build-checks.txt](2026-09-20-x2e94/build-checks.txt)。HMX UB 的 1/16/32/64 对指令及 FP16 的 64 对均与计数一致；每个有效 tile 函数仅一次结果 store。
- worker 1/2、短样本拒绝算力、非法 samples 拒绝输入的日志在同一结果目录。
- DSP memory 实现从 `MEM_KIND_READ` 至文件末尾与基线逐字一致；memory 未运行、未审核。本次公共 IDL/skeleton 的版本变更需要 host 和 DSP 一同更新。
- SDK `docs/pdf/80-N2040-62_AA_Qualcomm_Hexagon_v81_HMX_PRM.pdf`：FP16 HMX；该文档不提供完整整数模式数学映射。
- SDK `tools/HEXAGON_Tools/19.0.07/Documents/PDF_Documents/80-N2040-63_AA_Hexagon_v81_HVX_PRM.pdf`：第 6 章扩展浮点寄存器状态。
- SDK `incs/HAP_compute_res.h`：资源接口类型及合法页大小；各架构 `hmx_hexagon_protos.h` / HVX 头文件用于确认 intrinsic 编码。

剩余限制明确保留：其他架构仅构建通过；INT4 与特殊 HMX 变体尚未成为已验证算力测试。已修复确认的实现/报告问题，没有用猜测的 TOPS 填补这些空白。
