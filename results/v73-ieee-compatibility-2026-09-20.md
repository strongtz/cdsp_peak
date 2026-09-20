# X1E78100 / v73 浮点测试兼容性修复

## 故障与原因

远端 Windows 设备为 Snapdragon X Elite X1E78100，Hexagon v73、4 个 HVX 128B 上下文。
`fp32-vmuladd` 和 `fp16-vmpyacc` 在 iterations=1 的参考验证返回 `0x80000401`。
SDK 的 `AEEStdErr.h` 将它定义为 DSP 侧 `AEE_EFAILED`，不是异常退出码。
远端原 exe 和 v73 skeleton 的 SHA-256 与本机修复前文件一致，排除了版本混装。

独立诊断版本读到首个不匹配元素：

| 测试 | 期望位模式 | 实际位模式 |
| --- | --- | --- |
| FP32 | `0x3f800000`（1.0） | `0x00000000` |
| FP16 | `0xbc00`（-1.0） | `0x0000` |

构建原先对所有架构无条件传入 `-mhvx-ieee-fp`，生成了直接输出 sf/hf 的算术指令。
该配置不能用在本次验证的 v73 设备上。编译器接受某个指令选项，不等于目标设备会正确执行。
[v73 HVX 手册](https://docs.qualcomm.com/doc/80-N2040-54/80-N2040-54_REV_AB_Qualcomm_Hexagon_V73_HVX_Programmers_Reference_Manual.pdf)
第 29、145、154 页描述了 QFloat 格式及以 IEEE 数值为输入、QFloat 为结果的乘法。
SDK 内 v79 HVX 手册（80-N2040-61 AB）第 9 页则明确记录了浮点计算向 IEEE-754 兼容的变化。

## 修复

- CMake 和 Makefile 仅对 v79/v81 启用 `-mhvx-ieee-fp`。
- 旧架构不编译这两项原生 IEEE 内核；DSP 接口直接调用会返回 `AEE_EUNSUPPORTED`。
- host 在旧架构上显示黄色 `SKIP`、说明原因，不给出算力分数，并继续其他测试。
- QFloat 测试仍单独命名；没有把它们改名冒充 IEEE FP32/FP16。
- HMX FP16 是独立路径，继续运行并验证。

这是本项目采用的架构支持边界，不是对所有尚未实测的旧芯片逐一做出的硬件能力判定。
诊断版本临时暴露了不匹配位模式；这些诊断改动没有进入正式程序，正式版本保留失败时拒绝成绩的逻辑。

## 验证与部署

六个目标架构重新构建成功。远端正式目录 `C:\Users\strongtz\Downloads\cdsp_peak\build-windows`
已更新 exe、六个 v4 skeleton 和签名 catalog；替换前文件保存在同目录 `before-v73-ieee-fix`。
独立诊断程序保留在 `fp-diagnostic`，不作为正式运行入口。

- [原 FP32 报错](2026-09-20-x1e78-v73/before-fp32.txt)
- [远端完整 compute/HMX 回归](2026-09-20-x1e78-v73/remote-validation.txt)：100 ms 最低采样时长、3 次采样，退出码 0；2 项跳过，12 组参考验证通过。未运行 memory。
- [本机 v81 浮点回归](2026-09-20-x1e78-v73/v81-regression.txt)：FP32、FP16、QFloat16、QFloat32 全部通过。
- [部署文件与修复源码哈希](2026-09-20-x1e78-v73/metadata.json)：远端三个关键文件的哈希已与本机构建逐一核对。

本次远端 HMX FP16 为约 10.97 TFLOPS，INT8 weight-deep x256 为约 45.48 TOPS。
这些是该 v73 设备的合成微基准结果，沿用 DSP 时间和 MAC=2 的计数口径。
