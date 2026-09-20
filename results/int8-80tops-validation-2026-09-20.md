# 本机 dense INT8 80 TOPS 验证

本机 X2E94100 / Hexagon v81 已实测达到 **80.453 TOPS dense A8W8**。此前的 40.89 TOPS 是 32 个输出通道路径的实现结果，不是本机 INT8 NPU 上限。

## 可复现命令与结果

```powershell
.\scripts\build_windows.ps1
.\build-windows\cdsp_peak.exe --scenario hmx-int8-ub-wdeep-full-x256 --min-ms 500 --samples 9
```

| 测试 | 已验证矩阵形状 M×K×N | 每批指令对 | DSP 实测 |
|---|---|---:|---:|
| hmx-int8-ub-full-x64 | 64×32×32 | 64 | 40.894 TOPS |
| hmx-int8-ub-wdeep-full-x64 | 64×32×64 | 64 | 76.696 TOPS |
| hmx-int8-ub-wdeep-full-x256 | 64×32×64 | 256 | **80.453 TOPS** |

最终 x256 长测：每样本 1,048,576 次 repeat，DSP 中位耗时 874.654 ms，9 次范围 874.653–874.654 ms；同一中位样本的 host 吞吐约 80.420 TOPS。短测约 109 ms、5 次中位结果为 80.453 TOPS，结论一致。

- [长测原始日志](2026-09-20-x2e94-wdeep/long-500ms-9samples.txt)
- [全部 23 项 vector/HMX 回归日志](2026-09-20-x2e94-wdeep/compute-hmx.txt)
- [环境、二进制及源码哈希](2026-09-20-x2e94-wdeep/metadata.json)
- [x256 最终机器码反汇编](2026-09-20-x2e94-wdeep/hmx_int8_tile_ub_wdeep_full_x256.asm.txt)

SDK 6.6.0.0 / Hexagon Tools 19.0.07，Release，默认 `--power max`，`power_mask=0x1f`。host 和 DSP 二进制须成套更新。构建覆盖 v68/v69/v73/v75/v79/v81，实际硬件验证仅限本机 v81。

## 为什么这次可以计算 80 TOPS

### 多出来的计算来自第二份独立权重及第二个累加器

普通 `weight.b` 测试输入 A 为 64×32、W 为 32×32。`weight.b:deep` 可以读取两块独立的 1 KB 权重，形成 W[32][64]，分别产生 0–31 和 32–63 输出通道的结果。

之前 weight-deep 实现只读一个累加器，尚不能为第二份结果建立数学计数。通过权重前后半区单点输入实验，确认第二半权重的结果保存在另一累加器中。现在使用连续两次 `after:sat.ub`，每次转换、清除并切换当前累加器，分别写出两块 2 KB 输出。

这与旧 UH2x2 的 `before:retain` + `after` 写法不同：不能把 before/after 当成两个新增的计算半块。两次正确写回也不是倍增算力的依据；依据是两份独立权重、实际 :deep 计算以及完整矩阵参考验证。

每对 activation/weight 指令计算：

```
A[64][32] × W[32][64]
64 × 32 × 64 MAC = 131072 MAC = 262144 ops
```

x256 每 repeat 的计算量为：

```
262144 × 256 = 67108864 ops
TOPS = 67108864 × repeats / DSP_seconds / 1e12
```

反汇编确认硬件循环执行 16 次，循环体有 16 对 activation.ub / weight.b:deep，合计 256 对；循环外有一次清零、两次输出写回。没有根据结果目标任意乘二，也没有累计 HVX、HMX 或不同测试的吞吐。

x64 已达到约 76.7 TOPS；x256 通过摊薄每批清零和两次写回等固定开销达到约 80.45 TOPS。没有更改系统时钟或超频，沿用现有 max 性能请求。

### 布局与正确性

A、W、output 都驻留 VTCM。当前映射中 r=0..63、k=0..31、c=0..63：

```
A_byte_offset = (r/4)*128 + k*4 + (r%4)
W_byte_offset = (c/32)*1024 + (k/4)*128 + (c%32)*4 + (k%4)
C_byte_offset = (c/32)*2048 + (r/4)*128 + (c%32)*4 + (r%4)
```

这里 `/` 是整数除法。A 为 U8，W 为 S8。输出是经过缩放和饱和转换的 U8；输出位宽不用于决定 MAC 数量。x64 和 x256 分别设置补偿 burst 累加的 scale，使同一输入的预期输出一致。

两种 weight-deep 测试各有 **12 组、每组全部 4096 元素** 的 CPU 标量参考验证：全 1、行/列模式、单位矩阵、随机数、负权重、首末元素单点、8-bit 高位输入/权重，以及前后权重半区分别激活。后两项专门排除“重复读取同一累加器”导致的虚假翻倍。每次定时运行也检查全部输出，失败不报告算力。

定时输入 A/W 全为 1，没有零元素；使用普通 :deep INT8 指令，没有稀疏或 INT4 指令。每次指令仍实际执行完整乘加。全 1 输入属于合成峰值微基准，并不意味着实际模型也会保持该吞吐。

## UH2x2 与 QNN 的研究结果

UH2x2 做了 43 组探索性 dump（全 1、activation/weight 单点位置扫描）。原有参数下把输出直接解释为连续 uint16 矩阵不能通过参考检查：全 1 时前 4 KB 为零，后半只有部分位置非零；部分单点输入在该读法下消失。因此未把这个路径重新标记成已验证 INT8 算力，也没有采用原先接近 80 的错误计数。完整 UH2x2 数学解释仍未完成，本次达到目标采用的是已验证 weight-deep UB 路径。

另用 QAIRT 2.50.40.260831 的 QNN C API 建立 dense U8 量化 MatMul、静态权重、max CPU/bus/HMX 性能请求。非零随机量化数据与 256 个分布采样输出做标量参考比较，最大输出量化误差不超过 1。部分形状在 BASIC profiling 的加速器执行时间下约 60–64 TOPS，证明原 41 TOPS 实现不是硬件上限；host 端吞吐更低，不能混用两种时间口径。该交叉检查不是最终 80 TOPS 数据来源。DETAILED profiling 在本机返回 6006，改用 BASIC；没有将失败样本作为有效成绩。

QNN 运行库中的 weight-deep 路径与双累加器转换序列提供了研究线索，最终计数仍以本项目的独立参考测试和机器码为依据。没有把厂商库内核代码复制进项目。

## 对外表述

推荐：**“在 Snapdragon X2 Elite Extreme X2E94100 上，cdsp_peak 的 VTCM 驻留矩阵微基准实测 dense INT8（A8W8）80.45 TOPS；MAC=2 ops，9 次约 875 ms 样本的中位数，完整输出参考验证通过。”**

可以取两位有效数字表述为“实测约 80 TOPS INT8”。这一结果与标称 80 TOPS 相符，但不是声称复现了高通内部未公开的测试方法，也不是完整模型的端到端吞吐。没有由此推导 INT4、稀疏 TOPS 或 FP16 倍率。

memory 测试未运行、实现未修改；原有 FP16、vector、INT4 探针等项目已做明确列举的 compute/HMX 回归。旧结果目录保留作为前一实现的记录，不覆盖其原始数据。
