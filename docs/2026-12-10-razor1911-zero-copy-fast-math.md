# 2026-12-10：Razor1911 demo 性能 —— 零拷贝 DComp 快路径 + 着色器 fast math

日期：2026-12-10（JST）。主机 btspc01h，GPU RX 9070（RADV 26.3.1，GFX1201）。
本文记录当天的测试方法、结果、改动和未解决的问题，供后续窗口继续工作。

## 1. 结果摘要

测试对象：64K demo `Razor1911.exe`，1920x1080，不限帧（`MIME_PRESENT_UNCAPPED=1` / DXVK `syncInterval=0`）。
统计窗口：从第一帧开始的 25 秒。1% low = 最慢 1% 帧的平均帧时间换算成 FPS。

| 版本 | 平均 FPS | 1% low | 0.1% low | p99 帧时间 |
|---|---|---|---|---|
| Proton（DWProton 11.0-18，DXVK 3.1.1），当天重测 2 次 | 112.5 / 112.6 | 97.9 / 95.0 | 48.8 / 43.9 | 9.25 ms |
| Mime，零拷贝之前（12-09 数据） | 105.4 / 108.8 | 77.6 / 93.5 | 49.9 / 51.3 | 9.8–11.9 ms |
| Mime，零拷贝 dcflip（build `858f08e06e`） | 109.1 / 109.6 | 95.4 / 96.5 | 60.0 / 62.6 | 9.7 ms |
| **Mime，零拷贝 + fast math（build `296d0c73a0`）** | **185.3 / 187.9** | **149.3 / 153.4** | **84.7 / 88.0** | **5.8 ms** |

结论：Mime 现在平均快 Proton 约 66%，1% low 快约 57%。

## 2. 测试方法

### 2.1 启动与结束

- Mime：
  - 启动：`~/.local/bin/mime run cmd /c "cd /d C:\Users\Public\razor1911&&set MIME_PRESENT_UNCAPPED=1&&Razor1911.exe"`
  - 结束：`~/.local/bin/mime run taskkill /im Razor1911.exe /f`
  - Mime 对 DPI 不感知的程序总是拉伸，所以 demo 在 Mime 里是 1920x1080。
- Proton：
  - 启动：`setsid -f /tmp/razor/run-proton-shim.sh`（前缀 `~/.local/share/razor-proton/pfx`，dcomp.dll shim 在 `/tmp/razor/shim/`）。
  - 结束：`kill -TERM $(pgrep -f '[C]:.razor1911.Razor1911.exe')`，然后按进程名结束 `wineserver`、`xalia.exe`（用 `pgrep -x`）。
  - 为了让 Proton 也是 1080p，测试前缀里设置了 Wine DPI 虚拟化：`HKCU\Control Panel\Desktop\LogPixels = 0xC0`，`HKLM\...\Hardware Profiles\Current\Software\Fonts\LogPixels = 0xC0`。**现在仍是这个值。** 恢复方法：删除 HKCU 的值，HKLM 改回 0x60。检查：shim.log 中有 `dummy 1920x1080`，DXVK 日志中有 `Buffer size: 1920x1080`。

### 2.2 帧时间采集

- 两个 root 权限的监视器把每帧间隔写到 `<时间戳>-present-ms.txt`，把每秒数据写到 `-samples.csv`：
  - Mime：`/tmp/mime-perf/monitor.py --out /tmp/mime-perf`。它用 perf uprobe 挂在 `mvk_wsi_present` 上（宿主二进制）。Mime 重启后要重启这个监视器（它启动时读取 `result` 路径）。
  - Proton：`/tmp/proton-perf/monitor.py --out /tmp/proton-perf --game Razor1911.exe`。它用 uprobe 挂在 winevulkan 的 `thunk64_vkQueuePresentKHR` 上。默认 `--game` 是 `PetitPlanet.exe`，测完要用默认参数重启。
- 两边都在宿主的 vkQueuePresent 位置测量，所以可以直接比较。
- `/tmp` 在重启后会清空。监视器脚本和数据也在 `/tmp` 里。

### 2.3 脚本（持久位置）

目录：`~/.gemini/antigravity-cli/brain/667392cd-e262-45a1-899b-7cab1e0fcadb/scratch/`

- `gap.py 25 <present-ms.txt>...`：计算 25 秒窗口的平均 FPS、1%/0.1% low、p99、最大帧时间。
- `run-demo.sh mime|proton <tag> [秒]`：跑一次 demo。它在第 12 秒截图（`/tmp/cmp/run-<tag>.png`），同时运行 `gpuclients.py`，最后打印 present-ms 文件路径。
- `gpuclients.py <秒> <间隔>`（root）：从 DRM fdinfo 读每个进程在 9070 上的 gfx 引擎时间。用它判断合成器的开销。
- `mime-restart.sh [layer]`：`mime down/up`，并重启 Mime 监视器。参数 `layer` 加载下面的计时层。
- 注意：脚本里不要用 `pgrep -f` 匹配 `wineserver` 之类的词。它会匹配到调用者自己的 shell 命令行，然后把调用者杀掉。

### 2.4 单个着色器的离线测试（最有效的方法）

- DXVK 导出的 DXBC/SPIR-V：`/tmp/gpugap/dxvk/`（220 个 DXBC）。最重的像素着色器是 `fs.5044a390b29f2612bc60422b1135ad9e`，它在 Proton 里占每帧约 7.1 ms（共约 8.6 ms）。
- Mime 编译器的本机副本：`/tmp/gpugap/mimec3/`（用仓库 `guest/lib/dxbc/*.c` 编译，环境变量 `FM=1` 打开 fast math）。命令：`./mimec 2 <in.dxbc> <out.spv>`。
- GPU 计时和像素对比：`/tmp/gpugap/vk/vkbench`
  - `vkbench time NAME=O:<spv> ...`：O 表示 Mime 的 shader object 布局，D 表示 DXVK 的布局。
  - `vkbench cmp ...`：多组输入参数，逐位比较输出。

### 2.5 逐 pass GPU 计时层（部分可用）

- Vulkan 层：`~/.cache/gpugap-layer/`（`layer.c`；Proton 用 `libgpugap.so`，Mime 用 `mime/` 子目录）。Proton 的逐 pass 结果：`~/.cache/gpugap-layer/proton-1080p.tsv`。
- 在 Mime 中：mime-vmm 会创建多个 VkDevice，demo 用第 1 个（`GPUGAP_DEVICE=1`）。层已经能拿到 Begin 和 End 的钩子，但大部分 command buffer 的 draw 没有被计时，原因没查清。所以 Mime 的逐 pass 数据还不可用，只有每个 command buffer 的总时间。

## 3. 分析结论

1. **合成器不是瓶颈。** 测试中 Hyprland 只用 20–50 ms/s 的 GPU 时间，Mime 和 Proton 差不多。
2. **两边 GPU 都是满载**（gpu_busy 约 100%）。差距在 demo 本身的 GPU 工作量上。
3. **瓶颈是 fs.5044。** 这个着色器里有 `frc(round_*(x))`：x 是有限值时结果恒为 0，后面跟着大量乘这个 0 的 `mad`。Mime 输出 `SignedZeroInfNanPreserve`，DXVK 只保留 NaN/Inf，所以两边的驱动都不能把这些死代码删掉。
4. **D3D 的规则允许删除。** 着色器声明了 `refactoringAllowed`（dcl_globalFlags 第 0 位），指令也没有 `precise` 时，驱动可以忽略 NaN/Inf 和零的符号。Windows 驱动本来就这样做。
5. **单测结果：** fs.5044 每次 draw 从 4.86 ms 降到 2.51 ms（DXVK 是 5.07 ms）。
   - 不允许乘加融合时，改动前后的输出逐位相同，包括 inf/nan 输入参数（N0 对 N7：所有参数下差异为 0）。
   - 允许融合（正常情况）时，约 38% 的分量不同（最大 0.27）。原因是删除死代码后，NIR 融合乘加的方式变了。这个着色器对舍入很敏感：Mime 和 DXVK 本来就有约 75% 的分量不同（最大 0.46）。
   - 截图对比（只看了画面）：颜色和几何都和 Proton 一致，没有 NaN 黑点。

## 4. 改动（`~/Code/mime`，未提交）

### 4.1 fast math（今天新增）

- `guest/lib/dxbc/dxbc.h`：`DxbcCompileOptions` 新增 `int fast_math`。
- `guest/lib/dxbc/compile.c`：
  - `decorate_precise()`：`precise` 指令照旧加 `NoContraction`。非 precise 的 `add/mul/mad/frc/dp2/dp3/dp4` 在满足两个条件时加 `FPFastMathMode NotNaN|NotInf|NSZ|AllowContract`：`options->fast_math` 为真，且着色器有 `refactoringAllowed`。同时声明 `FloatControls2` 能力和 `SPV_KHR_float_controls2` 扩展。
  - 只在 `build()` 成功后才写入扩展和调用 `spv_finish`。
- `guest/d3d11/vkprofile.c/.h`：启用 `VK_KHR_shader_float_controls2`，并检查 `shaderFloatControls2` 特性，结果写到 `has_float_controls2`。
- `guest/d3d11/d3d11_private.h`、`device.c`：把 `has_float_controls2` 复制到设备。
- `guest/d3d11/shader.c`：三处编译入口都设置 `options.fast_math`。
- D3D12 和 DXIL 没改。

### 4.2 零拷贝 DComp 快路径（Codex 12-09 写的，今天验证）

- `swapchain.c`、`dcomp/compose.c`、`dcomp/visual.c`、`dcomp_private.h`、`dxgi_mime.h`、`warp.c`、`resource.c`、`d3d11_private.h`。
- 整个窗口只有一个全屏、无变换、不透明度为 1 的交换链时，dcomp 调用 `Attach`。程序直接画进宿主翻转的 WSI 图像，每帧两次全屏拷贝都去掉了。树变化时调用 `Detach`，回到合成路径。
- 合成输出交换链加了 `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING`（`ensure_output`）。这修复了新合成输出的第一帧是黑的问题。
- 新测试：`tests/compat/dcomp-direct-flip.c`（未跟踪文件），已加入 `tests/compat/run.py`。编译产物：`build/compat-tests/dcomp-direct-flip-{x64,x86}.exe`。

## 5. 构建与部署

- 备份：`~/Code/mime-backups/20261210-112308-fastmath/`
- 构建：`nix build .#default --out-link result-fastmath`
- 部署：`/nix/store/hiv3wm67wxygkx1khziz7rmlf09cwk6m-mime-0.2.0-xiryn-zerocopy`
  - Build ID：`296d0c73a086efd7f1089e5c39dd413a1a0c948e`
  - `bin/mime` SHA256：`4de2db64ff18a8b5323fe1be94d459378f9f1a0b7dce4e4d6e0e904a10eab559`
- 回滚：上一个版本是 `/nix/store/8avd9rjcr7m2ji4zfx0rlkwyxkgqjqmm-mime-0.2.0-xiryn-zerocopy`（dcflip，没有 fast math）。把 `result` 指回去，然后 `mime down/up`，再重启 Mime 监视器。

## 6. 回归测试

- `dcomp-direct-flip-x64.exe`：**REGRESSION PASS**。12-09 的 6 项失败（新合成输出的第一帧是黑的；窗口放大后新区域是黑的）全部通过。
- 全部 220 个 demo 着色器用 fast math 编译成功，`spirv-val --target-env vulkan1.3` 全部通过。
- 没有测：原神等其他 D3D11 程序在 fast math 下的画面；notepad 以外使用 DComp 的普通程序。

## 7. 未解决的问题

1. **x86 DComp 测试崩溃**：`dcomp-direct-flip-x86.exe` 在 Present 之后、创建 DComp 树时以 `0xC0000602`（fail fast，`int 0x29`）退出。崩溃地址 `0x766B1011` 在一个 x86 模块里，异常从 64 位 rip `0x7FFD077A7401` 抛出（WOW64 层）。看起来和零拷贝无关，还没查。
2. **`mime run` 不返回**：程序在 Mime 里退出后，宿主的 `mime run` 客户端不退出，也不响应 SIGTERM，只能用 SIGKILL 结束。脚本里请用 `timeout -s KILL`。
3. **fast math 的兼容风险**：依赖非 precise 运算产生 NaN/Inf 的程序（例如用 `x != x` 检测 NaN）可能会变。这符合 D3D 的规则，但和 DXVK 的行为不同。如果有程序出问题，可以加一个按程序关闭的开关，或者把指令范围缩小到 `frc` 和 `mad`。
4. **计时层在 Mime 中不完整**：draw 没有被计时（见 2.5）。如果要做下一步逐 pass 优化，需要先修好这个层。
5. **Proton 测试前缀的 LogPixels 仍是 192**（见 2.1）。
6. 12-09 的分析还提到另外两个着色器 Mime 比 DXVK 差：`fs.61be969d`（指令多约 10%，多 16 条 VMEM）、`cs.d804acb9`（8 条 VMEM，DXVK 只有 1 条）。还没处理。
