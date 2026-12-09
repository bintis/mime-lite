# Mime ↔ dwproton 性能特性对齐计划

> 状态：draft，供 AI 执行  
> 日期：2026-12-07  
> 范围：只对齐“能提高性能”的能力，不以功能/兼容性覆盖率为目标  
> 目标读者：负责改 Mime 图形栈的 AI agent / 人类 reviewer

## 0. 先给执行 AI 的摘要

这个文档不是“把 Proton 抄进 Mime”的清单，而是把 Mime 和 **DXVK + VKD3D-Proton + Proton** 的**性能相关能力**逐项对齐。

执行时遵守三条：

1. **不要换掉 Mime 的架构。** Mime 跑微软原版用户态 DLL + 自己的 NT 内核，这是它相对 Wine 的优势。
2. **不要移植 Wine 的 ntdll/kernel32/user32/wineserver。** 只借鉴测试、workaround、缓存、图形后端和宿主集成。
3. **每个任务必须带前后性能数据。** 没有测量的“优化”不算完成。

本文件把 `dwproton` 定义为：

```text
DXVK              D3D9/10/11 + DXGI 的 Vulkan 翻译层
VKD3D-Proton      D3D12 的 Vulkan 翻译层
Proton            DXVK/VKD3D-Proton 的集成、缓存、per-game fix 和 Steam 管线
```

如果 `dwproton` 指的是别的项目，只需替换名称；下面的任务结构、验收方式和代码入口仍然适用。

---

## 1. 非目标

以下事情不要在这个计划里做：

- 不把微软的 `ntdll.dll` / `kernel32.dll` / `user32.dll` 换成 Wine 实现。
- 不移植 `wineserver`、Wine 的 `unixlib`、Wine 的 PE loader。
- 不重写 Mime 的 NT 内核、win32k、D3D12 COM ABI。
- 不改变任何 D3D12/DXGI 结构体布局、COM vtable 顺序、导出序号。
- 不为了“支持新特性”而虚报 `CheckFeatureSupport`。
- 不破坏零拷贝 present、frame latency、HDR、多窗口 surface 路径。
- 不在热路径加全局锁。
- 不引入 GPL 代码；引入 DXVK/VKD3D-Proton 前先做许可证确认。

---

## 2. 当前架构

图形路径大致是：

```text
Windows 游戏
  → 微软 user32 / gdi32
  → Mime d3d11.dll / d3d12.dll
  → Mime dxgi.dll
  → Mime vulkan-1.dll
  → mvk ring（guest 编码，host 解码）
  → host/vulkan + RADV
  → host/vulkan/vkwsi.c
  → Wayland + DMA-BUF direct scanout
```

关键代码：

| 层 | 文件 | 作用 |
|---|---|---|
| D3D12 设备 | `guest/d3d12/device.c` | 设备、feature、pipeline cache、residency |
| D3D12 PSO | `guest/d3d12/pipeline.c` | DXBC/DXIL → SPIR-V，Vulkan pipeline |
| D3D12 命令 | `guest/d3d12/command.c` | command list、barrier、render pass、draw/dispatch |
| D3D12 资源 | `guest/d3d12/resource.c` | heap、placed/committed、sparse、layout |
| D3D12 队列 | `guest/d3d12/queue.c` | DIRECT/COMPUTE/COPY、timeline、submit |
| D3D12 swapchain | `guest/d3d12/swapchain.c` | present、frame latency、HDR |
| DXGI | `guest/dxgi/` | factory、adapter、output、budget、duplication |
| Guest Vulkan | `guest/vulkan-1/` | 编码 Vulkan 调用到 mvk ring |
| Host Vulkan | `host/vulkan/vulkan.c` | 解码、线程池、pipeline 创建 |
| Host WSI | `host/vulkan/vkwsi.c` | 零拷贝 DMA-BUF、Wayland direct scanout |
| D3D11 | `guest/d3d11/` | D3D11 翻译层 |
| Shader 编译器 | `guest/lib/dxbc/`、`guest/lib/dxil/` | DXBC/DXIL → SPIR-V |

---

## 3. 不能回退的现有能力

这些是 Mime 已经做对、并且可能是它相对 Proton 的优势，改动时必须保留：

- 零拷贝 present：`host/vulkan/vkwsi.c` 的 DMA-BUF + `wp_linux_drm_syncobj_v1` + viewporter + tearing control。
- 每个 guest 窗口一个 Wayland surface/subsurface，按 paint order 堆叠。
- `VK_EXT_descriptor_buffer`：`guest/d3d12/descriptor.c`、`guest/d3d12/command.c`。
- dynamic rendering：`vkCmdBeginRendering` / `vkCmdEndRendering`。
- host 侧异步 pipeline 创建线程池：`host/vulkan/vulkan.c` 的 `create_pipelines_aside` / `mime-pipelines`。
- `DXGI_FRAME_LATENCY_WAITABLE_OBJECT`、`SetMaximumFrameLatency`。
- HDR / 10-bit / scRGB 路径：`guest/d3d12/swapchain.c`。
- `VK_EXT_memory_budget` 查询：`guest/dxgi/adapter.c` 的 `memory_info`。
- sparse / reserved / tiled resource。
- D3D11 的 `Flush` 合并、命令列表优化。
- KVM 调优：vCPU topology/affinity、THP、idle handling、io_uring。

---

## 4. 差距矩阵

性能影响用 P0/P1/P2 表示：

- **P0**：直接造成卡顿、重复编译、明显 CPU/GPU 开销，先做。
- **P1**：对特定负载影响大，或影响 1% low / 显存压力。
- **P2**：长期优化、需要大改或需要先做 POC。

| ID | 能力 | dwproton 的做法 | Mime 当前 | 影响 | 优先级 |
|---|---|---|---|---|---|
| DXP-01 | `VkPipelineCache` 持久化 | DXVK/VKD3D-Proton 缓存 pipeline/PSO | 创建空 cache，不落盘 | 重复编译、首次卡顿 | P0 |
| DXP-02 | SPIR-V 缓存 | shader cache/state cache | 每次 PSO 现编译 DXBC/DXIL | CPU 编译开销 | P0 |
| DXP-03 | `CachedPSO` | 游戏可传回缓存 blob | `GetCachedBlob` 返回假 `"D12S"` | 游戏缓存失效 | P0 |
| DXP-04 | `ID3D12PipelineLibrary` | 支持 load/save pipeline library | 直接 `DXGI_ERROR_UNSUPPORTED` | 游戏走同步编译 fallback | P0 |
| DXP-05 | `ID3D12ShaderCacheSession` | 支持游戏自管缓存 | 返回 `DXGI_ERROR_NOT_CURRENTLY_AVAILABLE` | Win11/Agility SDK 游戏无法缓存 | P0 |
| DXP-06 | 预编译/预热工具 | Steam/Fossilize 预缓存 | 无 capture/prewarm 模式 | 首次进场景 stutter | P0 |
| DXP-07 | per-resource image layout | optimal layout + 状态跟踪 | D3D12 资源常驻 `VK_IMAGE_LAYOUT_GENERAL` | 压缩/带宽/fast clear 优化受限 | P1 |
| DXP-08 | 精确 barrier | per-resource/split barrier | 所有 resource barrier 折成全局 `VkMemoryBarrier2` | 过度同步、async compute 重叠差 | P1 |
| DXP-09 | residency/eviction | 预算、priority、eviction | `MakeResident`/`SetResidencyPriority` 基本 no-op | 大 VRAM 游戏压力大时卡顿/OOM | P1 |
| DXP-10 | 显存分配器 | 子分配、优先级、defrag | 64 MiB internal heap + 简单子分配 | 碎片、分配延迟 | P1 |
| DXP-11 | D3D11 state cache/deferred context | DXVK 成熟缓存与批处理 | 自研 D3D11 | D3D11 游戏 CPU 开销 | P1 |
| DXP-12 | 翻译器成熟度/feature 报告 | 大量游戏验证 | 自研 D3D11/D3D12 | fallback/慢路径 | P1 |
| DXP-13 | shader 代码质量 | `dxil-spirv` 等成熟后端 | 自研 DXBC/DXIL→SPIR-V | 指令选择/寄存器压力 | P1 |
| DXP-14 | 异步/延迟编译 | pipeline cache control、async compile | host 异步，guest 同步翻译 | PSO 首次使用阻塞 | P1 |
| DXP-15 | frame pacing/latency | present_wait、maintenance1、latency 调优 | 有 frame latency，但缺更细控制 | 顺滑度/输入延迟 | P2 |
| DXP-16 | VM/mvk 固定开销 | 进程内 Vulkan，无 VM exit | ring 编解码 + KVM exit | CPU-bound/高帧率 | P1 |
| DXP-17 | per-game fix 层 | Proton/protonfixes | 基本没有 | 单游戏提升明显 | P2 |
| DXP-18 | DXVK/VKD3D-Proton 后端 POC | 成熟后端 | 自研 | 可能大幅提升，但风险高 | P2 |
| DXP-19 | GPU-driven/indirect/mesh/RT tier | 按硬件报告并优化 | 部分条件支持 | 游戏可能走 CPU fallback | P2 |
| DXP-20 | profiling/计数器 | 成熟工具链 | 有零拷贝 bench，缺图形指标 | 无法定位瓶颈 | P0 |

---

## 5. 任务卡

### DXP-01：持久化 `VkPipelineCache`

**现状**

- `guest/d3d12/device.c` 的 `D12Device` 初始化里创建 `VkPipelineCache`，`VkPipelineCacheCreateInfo` 为空。
- 设备销毁时只 `vkDestroyPipelineCache`，从不 `vkGetPipelineCacheData`。
- `guest/vulkan-1/device.c` 已实现 `vkGetPipelineCacheData`。
- `host/vulkan/vulkan.c` 已处理 `MVK_OP_GET_PIPELINE_CACHE_DATA`。

**要做**

1. 定义 cache key：

   ```text
   SHA-256(
     "MIME-D3D12-PIPELINE-CACHE-v1" ||
     Vulkan device UUID ||
     driver UUID + driver version ||
     Mesa/RADV version ||
     Mime build id ||
     game exe hash 或 profile id
   )
   ```

2. cache 路径：

   ```text
   C:\ProgramData\Mime\D3D12Cache\<key>\pipeline-cache.bin
   ```

   MVP 先用 guest 可见的 C: 盘；后续再考虑 host cache。

3. 设备创建时读取文件，作为 `VkPipelineCacheCreateInfo.pInitialData`。
4. 以下时机保存：
   - 设备销毁；
   - 每 N 次 PSO 创建；
   - 游戏退出前；
   - `MIME_D3D12_CACHE_FLUSH=1` 时。
5. 写入必须原子：临时文件 + rename；校验 magic/version/key/length/checksum。
6. 文件损坏、版本不匹配、GPU/driver 改变时直接丢弃，不阻塞启动。
7. 加大小上限和 LRU；默认上限例如 256 MiB。

**验收**

- 同一游戏、同一 GPU/driver：
  - 第一次运行生成 cache；
  - 第二次运行 `vkCreateGraphicsPipelines` 总耗时明显下降；
  - 画面无差异。
- 换 Mesa/RADV 版本后 cache 自动失效，不崩溃。
- 损坏 cache 文件不会导致启动失败。

**风险**

- pipeline cache 是 driver blob，不可跨 GPU/driver 复用；key 必须严格。
- 不要把 cache 文件当可信输入；校验长度和 magic。

---

### DXP-02：SPIR-V 缓存

**现状**

- `guest/d3d12/pipeline.c` 的 `compile_stage` 在 `CreatePipelineState` 路径上同步调用 `dxil_compile` / `dxbc_compile`。
- 没有按 shader hash 缓存 SPIR-V。

**要做**

1. 定义 shader key：

   ```text
   SHA-256(
     "MIME-D3D12-SPIRV-v1" ||
     shader bytecode bytes ||
     root signature hash ||
     DxbcCompileOptions ||
     shader compiler version ||
     stage
   )
   ```

2. 在 `compile_stage` 前查缓存：
   - hit：直接读 SPIR-V；
   - miss：编译后写入。
3. cache 路径：

   ```text
   C:\ProgramData\Mime\D3D12Cache\<profile>\spirv\<key>.spv
   ```

4. SPIR-V 可以跨 Vulkan driver 复用，但 key 必须包含 Mime shader compiler 版本和 compile options。
5. 写入原子化，限制总大小，支持 disable。

**验收**

- 同一 shader 第二次编译命中缓存。
- 编译失败不写缓存。
- shader 输出与未缓存路径逐字节一致。

---

### DXP-03：实现真正的 `CachedPSO`

**现状**

- `guest/d3d12/pipeline.c` 的 `pipeline_get_cached_blob` 返回固定 `"D12S"` 标签。
- 游戏传入 `D3D12_CACHED_PIPELINE_STATE` 时不会真正复用。

**要做**

1. 定义 Mime 自有格式：

   ```text
   magic "M12C"
   version
   key length + key
   PSO state hash
   可选：内嵌 SPIR-V 或引用 SPIR-V key
   可选：Vulkan pipeline cache 子 blob
   checksum
   ```

2. `GetCachedBlob` 返回可被 `CreatePipelineState` 重新解析的 blob。
3. `CreatePipelineState` 读取 `CachedPSO`：
   - key 匹配：跳过 shader 翻译和部分状态转换；
   - 不匹配：忽略并正常编译。
4. 不要把 Vulkan pipeline handle 直接暴露给游戏；handle 不跨进程。

**验收**

- 单元测试：序列化 → 反序列化 → 生成相同 PSO。
- 游戏第二次启动时 `CachedPSO` 命中。
- 不匹配 blob 不崩溃。

---

### DXP-04：实现 `ID3D12PipelineLibrary`

**现状**

- `guest/d3d12/device.c` 的 `device_create_pipeline_library` 返回 `DXGI_ERROR_UNSUPPORTED`。
- `D3D12_FEATURE_SHADER_CACHE` 只报 `SINGLE_PSO`。

**要做**

1. 实现 `ID3D12PipelineLibrary` / `ID3D12PipelineLibrary1` 的最小可用子集：
   - `StorePipeline`
   - `LoadGraphicsPipeline`
   - `LoadComputePipeline`
   - `GetSerializedSize`
   - `Serialize`
   - `GetSerializedSize` / `Serialize` 与 `CreatePipelineLibrary` 往返。
2. 内部复用 DXP-03 的 blob 格式。
3. 只有实现并测试通过后，才把 `D3D12_FEATURE_SHADER_CACHE` 改成报告：

   ```c
   D3D12_SHADER_CACHE_SUPPORT_LIBRARY |
   D3D12_SHADER_CACHE_SUPPORT_AUTOMATIC_DISK_CACHE
   ```

4. 加 env 开关，允许回退到旧行为。

**验收**

- 游戏能 save/load pipeline library。
- 第二次启动时 PSO 创建次数/耗时下降。
- 关闭开关后行为与当前一致。

---

### DXP-05：实现 `ID3D12ShaderCacheSession`

**现状**

- `guest/d3d12/device.c` 的 `device_create_shader_cache_session` 返回 `DXGI_ERROR_NOT_CURRENTLY_AVAILABLE`。
- `device_shader_cache_control` 同样不可用。

**要做**

1. 实现一个文件后端：
   - `Open`
   - `FindValue`
   - `StoreValue`
   - `SetDeleteOnDestroy`
   - `GetDesc`
2. 文件放在 `C:\ProgramData\Mime\D3D12Cache\<profile>\shadercache\`。
3. `SetShaderCacheControl` 支持 enable/disable/clear。
4. 只有实现完成后再报告对应 feature。

**验收**

- Win11/Agility SDK demo 能创建 session。
- store/find 往返正确。
- clear 后 cache 为空。

---

### DXP-06：预编译 / capture / prewarm

**目标**

让用户可以对一个游戏做：

```text
第一次：capture + 编译
第二次：直接命中缓存，不再首次卡顿
```

**要做**

1. 新增环境变量：

   ```text
   MIME_D3D12_CACHE_CAPTURE=1
   MIME_D3D12_CACHE_PREWARM=1
   MIME_D3D12_CACHE_DISABLE=1
   MIME_D3D12_CACHE_PATH=<path>
   ```

2. capture 模式记录：
   - PSO desc 的规范化 hash；
   - shader bytecode hash；
   - root signature；
   - 实际用到的 render target formats / sample count；
   - 创建次数。
3. 退出时批量编译并写入 cache。
4. prewarm 模式启动时加载 cache，并在后台线程预创建 PSO。
5. 加一个 CLI：

   ```text
   mime cache warm <exe>
   mime cache clear <exe>
   mime cache stats <exe>
   ```

6. 先做最小版本：只记录/重放 `CreateGraphicsPipelineState` 和 `CreateComputePipelineState`。

**验收**

- 第一次 capture 运行可完成；
- 第二次运行 PSO 首次创建耗时下降；
- stats 能看到 hit/miss/compile ms。

---

### DXP-07：per-resource image layout

**现状**

- `guest/d3d12/resource.c` 注释明确：texture 从第一条命令开始常驻 `VK_IMAGE_LAYOUT_GENERAL`。
- `guest/d3d12/command.c` 的 render target / depth / copy / clear 全部使用 `GENERAL`。

**为什么重要**

`GENERAL` 简化了 aliasing 和 barrier，但可能牺牲：

- DCC / 压缩；
- fast clear；
- layout 专用优化；
- render pass 的 tile 行为；
- cache 局部性。

这不是“一定变慢”，但会让 RADV 少很多优化空间。

**分阶段做**

1. **阶段 A：状态跟踪**
   - 给 `D12Resource` 加 `current_layout`、`last_write_stage/access`、`subresource` 状态。
   - 只跟踪，不改变行为。
2. **阶段 B：render target / depth**
   - 首次作为 RTV/DSV 时从 `UNDEFINED` 转到 `COLOR_ATTACHMENT_OPTIMAL` / `DEPTH_STENCIL_ATTACHMENT_OPTIMAL`。
   - render 结束转回 `GENERAL` 或下一状态。
3. **阶段 C：sampled texture**
   - 从 `GENERAL` / `TRANSFER_DST` 转到 `SHADER_READ_ONLY_OPTIMAL`。
4. **阶段 D：UAV / storage**
   - 需要写时用 `GENERAL`，读时按需转 `SHADER_READ_ONLY_OPTIMAL`。
5. **阶段 E：copy / resolve / blit**
   - 用 `TRANSFER_SRC_OPTIMAL` / `TRANSFER_DST_OPTIMAL`。
6. 保留 `MIME_D3D12_FORCE_GENERAL_LAYOUT=1` 作为回退开关。

**验收**

- Vulkan validation 无 layout 错误。
- 渲染结果逐像素一致。
- barrier 数量和 GPU 时间有改善。
- 关闭优化时行为与当前一致。

**风险**

- aliasing / sparse / reserved resource 的 layout 跟踪复杂。
- 共享资源 / 跨进程 / DComp surface 需要单独处理。
- 不要一次改完；按阶段提交。

---

### DXP-08：精确 barrier

**现状**

- `guest/d3d12/command.c` 的 `list_resource_barrier` 把一次调用的所有 barrier 合并成一个全局 `VkMemoryBarrier2`。
- `list_barrier` 把 enhanced barrier 也折成 global memory barrier。
- `D3D12_FEATURE_DATA_D3D12_OPTIONS12` 报告 `EnhancedBarriersSupported = TRUE`，但实现没有拿到精确 barrier 的收益。

**要做**

1. 先加 barrier 统计：
   - 每次 `list_resource_barrier` / `list_barrier` 的 barrier 数；
   - 合并后 global barrier 数；
   - `ALL_COMMANDS` / `MEMORY_WRITE` 出现次数。
2. 逐步改成：
   - per-image `VkImageMemoryBarrier2`；
   - per-buffer `VkBufferMemoryBarrier2`；
   - split barrier（`BEGIN_ONLY` / `END_ONLY`）；
   - 只在必要处使用 global barrier。
3. 保留 `MIME_D3D12_GLOBAL_BARRIERS=1` 回退。
4. 与 DXP-07 一起做，避免 layout 和 barrier 互相不一致。

**验收**

- 渲染正确。
- barrier 的 stage/access 不再无谓扩大。
- async compute / transfer 重叠测试有改善。
- validation 无错误。

---

### DXP-09：residency / eviction / priority

**现状**

- `guest/d3d12/device.c` 注释：“residency is the host driver's: everything stays resident.”
- `MakeResident` / `EnqueueMakeResident` / `SetResidencyPriority` 基本 no-op。
- `guest/dxgi/adapter.c` 已用 `VK_EXT_memory_budget` 报 budget。

**要做**

1. 建立 residency set：
   - resident / evicted 状态；
   - priority；
   - 引用计数；
   - 与 `ID3D12Pageable` 对象关联。
2. `MakeResident`：
   - 标记 resident；
   - 必要时触发 eviction；
   - 返回正确 HRESULT。
3. `Evict`：
   - 标记 evicted；
   - 不立即释放 Vulkan memory，除非安全。
4. `SetResidencyPriority`：
   - 记录 priority；
   - 在预算压力下按 priority 选择 eviction 候选。
5. 结合 `VK_EXT_memory_budget`：
   - 低预算时优先 evict 低优先级；
   - 不要等 OOM 才处理。

**验收**

- 大 VRAM 压力测试不 OOM。
- `QueryVideoMemoryInfo` 与真实 budget 趋势一致。
- 游戏显存压力下 p99 frame time 改善。

---

### DXP-10：显存分配器

**现状**

- `guest/d3d12/resource.c` 使用 64 MiB internal heap + range 子分配。
- 已有 placed/committed/sparse。
- 可能缺 size class、defrag、large dedicated allocation、memory priority。

**要做**

1. 统计分配：
   - 分配次数；
   - 平均/最大 size；
   - internal heap 使用率；
   - 碎片率。
2. 加 size class / free list。
3. 大资源走 dedicated allocation。
4. 需要时加 `VK_EXT_memory_priority`。
5. 不要改变 D3D12 heap/placed 语义。

**验收**

- 分配耗时下降。
- 长时间运行碎片不增长。
- 画面/行为不变。

---

### DXP-11：D3D11 state cache / deferred context / batching

**现状**

- Mime D3D11 是自研，约 22k 行。
- 已有 `Flush` 合并、command list 优化。
- 缺 DXVK 级别的 state cache、deferred context、命令批处理。

**要做**

1. 先做 profile：D3D11 游戏的 CPU 时间花在哪。
2. 加 state cache：
   - blend/depth/rasterizer/sampler/input layout；
   - 相同状态不重复绑定。
3. 优化 deferred context：
   - 命令录制；
   - 批处理；
   - 减少 immediate context 往返。
4. 参考 DXVK 的设计，不直接复制代码（除非许可证确认）。

**验收**

- D3D11 基准 draw call 场景 CPU 时间下降。
- 游戏帧数/1% low 改善。

---

### DXP-12：D3D12 feature 报告与翻译器成熟度

**原则**

**不要虚报。** 报 FALSE 会让游戏走 fallback，报 TRUE 但实现不完整会让游戏崩溃或走更慢路径。

**要做**

1. 盘点所有 `D3D12_FEATURE_DATA_*`：
   - 哪些真正支持；
   - 哪些只是 API 存在但实现保守；
   - 哪些会导致游戏 fallback。
2. 优先看性能相关：
   - `D3D12_FEATURE_SHADER_CACHE`
   - `D3D12_FEATURE_D3D12_OPTIONS5`（RT / render pass tier）
   - `D3D12_FEATURE_D3D12_OPTIONS7`（mesh / sampler feedback）
   - `D3D12_FEATURE_D3D12_OPTIONS9`（64-bit atomics、mesh stats）
   - `D3D12_FEATURE_D3D12_OPTIONS12`（enhanced barriers）
   - `D3D12_FEATURE_D3D12_OPTIONS19/20/21`（work graphs / execute indirect tier，若头文件有）
3. 每项加测试，确认游戏实际走哪条路径。
4. 对已知游戏加 per-game override，不要为了一个游戏改全局默认。

**验收**

- 每个 feature 都有“支持/不支持/仅 API”的记录。
- 不出现“报支持但崩溃”的回归。

---

### DXP-13：`dxil-spirv` / shader 代码质量

**现状**

- `guest/lib/dxil` 约 9.5k 行，自研 DXIL 解析/转换。
- `guest/lib/dxbc` 约 6.4k 行，自研 DXBC → SPIR-V。
- 与 VKD3D-Proton 使用的 `dxil-spirv` 相比，边界处理/代码质量可能不足。

**建议**

1. 先做 A/B：
   - 同一批 DXIL shader，比较 Mime 编译器 vs `dxil-spirv`：
     - 编译成功率；
     - SPIR-V 指令数；
     - 寄存器压力；
     - 游戏帧数。
2. 如果 `dxil-spirv` 明显更好：
   - 作为可选后端接入；
   - 保留 Mime 后端作为 fallback；
   - 用 env 切换。
3. 许可证确认后再决定静态链接/动态加载。

**验收**

- shader 编译成功率不下降。
- 渲染正确。
- 至少一个 benchmark 有正向收益。

---

### DXP-14：异步 / 延迟编译

**现状**

- host 端 `create_pipelines_aside` 已经把 `vkCreateGraphicsPipelines` 放到 `mime-pipelines` 线程池。
- guest 端 DXBC/DXIL→SPIR-V 仍在 PSO 创建路径同步执行。
- 没有 `VK_EXT_pipeline_creation_cache_control`。
- 没有 SPIR-V/pipeline cache 时，首次使用会阻塞。

**要做**

1. guest 端 shader 翻译也放到 worker：
   - PSO 创建时先占位；
   - 首次 bind/draw 时等待完成；
   - 或提前在 level load 时编译。
2. 支持 `VK_EXT_pipeline_creation_cache_control`：
   - `VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT`；
   - 让游戏/驱动决定是否延迟。
3. 与 DXP-01/02 联动，避免重复编译。

**验收**

- PSO 创建不阻塞主线程（在可行范围内）。
- 首次使用等待时间下降。
- 游戏 loading 时间/卡顿改善。

---

### DXP-15：frame pacing / latency

**现状**

- `guest/d3d12/swapchain.c` 已支持 frame latency waitable object、mailbox/fifo/immediate、HDR。
- `host/vulkan/vkwsi.c` 已零拷贝 direct scanout。
- 可能缺：`VK_KHR_present_wait` / `present_id`、`VK_EXT_swapchain_maintenance1`、incremental present、更细 latency 控制。

**要做**

1. 先测量：
   - present-to-present；
   - input-to-photon（如可测）；
   - p99 frame time；
   - dropped frames。
2. 按需接：
   - `VK_KHR_present_wait` / `VK_KHR_present_id`；
   - `VK_EXT_swapchain_maintenance1`；
   - `VK_KHR_incremental_present`；
   - low-latency present mode。
3. 不改变 DXGI 语义。

**验收**

- 帧时间更稳。
- 输入延迟不退化。
- 不引入 tearing（除非用户开启）。

---

### DXP-16：VM / mvk 固定开销

**现状**

- Proton 在进程内直接调 Vulkan。
- Mime 每个 Vulkan 调用要编码进 mvk ring，host 线程解码；syscall/page fault/IO 还要 KVM exit。
- host pipeline 创建已异步，但 command 路径仍有编码/解码。

**要做**

1. 加计数器：
   - 每秒 mvk 调用数；
   - 每秒 hypercall 数；
   - ring 字节数；
   - 每次 submit 的 command buffer 数；
   - query/wait 次数；
   - vCPU exit 原因。
2. 找热点：
   - 小调用合并；
   - void 调用不回 reply；
   - 参数块共享内存；
   - 减少 fence/query round-trip；
   - ring 无锁化/批量 kick。
3. KVM：
   - vCPU pinning / isolcpus；
   - IRQ affinity；
   - THP / TLB shootdown 合并；
   - idle 策略；
   - io_uring SQPOLL。
4. 不要牺牲零拷贝 present。

**验收**

- CPU-bound benchmark 的 CPU 时间下降。
- mvk/hypercall 次数下降。
- 帧数/1% low 改善。

---

### DXP-17：`mimefixes` per-game fix 层

**目标**

像 Proton 的 `protonfixes` 一样，不改内核就能针对游戏做性能/兼容修复。

**要做**

1. 按 exe 名字/hash/profile 匹配 fix。
2. fix 类型：
   - 注册表默认值；
   - DLL override；
   - Windows 版本伪装；
   - GPU vendor/device ID 伪装；
   - 环境变量；
   - shader cache 路径；
   - frame latency / present mode；
   - 禁用某个慢特性。
3. 配置放在：

   ```text
   C:\ProgramData\Mime\fixes\<profile>.toml
   ```

4. 加 `mime fixes list/show/apply` CLI。
5. 先接 2-3 个已知游戏，不要做通用规则引擎。

**验收**

- 至少两个游戏在不改代码的情况下有性能/稳定性收益。
- fix 可开关、可审计。

---

### DXP-18：DXVK / VKD3D-Proton 后端 POC

**这是 P2，不要一上来做。**

**为什么难**

- Mime 的 `guest/dxgi/factory.c` 向设备要私有接口 `IID_IMimeDXGIPresenter`。
- Mime 自己的 D3D11/D3D12 实现这个接口。
- DXVK/VKD3D-Proton 的设备不会实现它，所以直接替换 `d3d11.dll`/`d3d12.dll` 会在 swapchain 创建失败。
- 还有 DComp / composition / shared resource / frame latency 的耦合。

**建议顺序**

1. **DXVK 先行**：`d3d11.dll` + `dxgi.dll`，zlib 许可证，官方支持 Windows。
2. 用 Mime 的 `vulkan-1.dll` 的 `vkCreateWin32SurfaceKHR` + `vkCreateSwapchainKHR`。
3. 跑简单 D3D11 demo → composition swapchain → 真实游戏。
4. 再评估 VKD3D-Proton；它与 Wine 的 DXGI/WineVulkan 依赖更深，风险更高。
5. 所有后端用 env 切换：

   ```text
   MIME_D3D11_BACKEND=mime|dxvk
   MIME_D3D12_BACKEND=mime|vkd3d-proton
   ```

**验收**

- POC 可以回退。
- 不破坏现有 Mime 后端。
- 有明确的性能/兼容性收益数据。

---

### DXP-19：GPU-driven / indirect / mesh / RT tier

**要做**

1. 盘点 `ExecuteIndirect`、`DispatchMesh`、`DispatchRays`、VRS、work graphs 的实际实现程度。
2. 对每个 tier，确认：
   - 真实支持；
   - 游戏是否使用；
   - 不走支持路径时的 fallback 成本。
3. 优先优化 `ExecuteIndirect` / multi-draw，因为大量游戏依赖。
4. 不要虚报 tier。

**验收**

- GPU-driven benchmark 的 CPU 提交开销下降。
- 游戏不因 tier 误报走崩溃路径。

---

### DXP-20：profiling / 计数器

**要做**

1. 在 guest 侧加：
   - PSO 创建次数/耗时；
   - shader 编译次数/耗时；
   - cache hit/miss；
   - barrier 数；
   - command buffer / submit 数；
   - residency/eviction 次数。
2. 在 host 侧加：
   - mvk 调用数/字节数；
   - pipeline job 队列长度/等待时间；
   - present 时间；
   - GPU submit 时间。
3. 输出格式：
   - `MIME_D3D12_STATS=1` 打日志；
   - 或 `mime stats` 读共享内存。
4. 复用 `tests/bench_zero_copy.c` 的离线 benchmark 风格。

**验收**

- 能回答“这个游戏为什么慢”：CPU / GPU / shader / barrier / present / VM。
- 每个 P0/P1 任务都有前后数据。

---

## 6. 里程碑

目标数字是初始建议，按实测校准。

### M1：缓存基础设施

任务：DXP-01、02、03、06  
目标：

- 第二次运行 PSO 创建耗时降低 50%+；
- 首次进场景的 shader/pipeline stutter 次数明显下降；
- 不改变画面。

### M2：DX12 缓存 API 完整

任务：DXP-04、05、14  
目标：

- 依赖 pipeline library / shader cache session 的游戏能走缓存路径；
- 游戏加载时间下降；
- feature 报告不虚报。

### M3：同步与布局

任务：DXP-07、08  
目标：

- barrier 数下降；
- GPU-bound benchmark 有正向收益；
- async compute/transfer 重叠改善；
- validation 无错误。

### M4：显存与延迟

任务：DXP-09、10、15  
目标：

- 大 VRAM 压力不 OOM；
- p99 frame time 改善；
- present latency 不退化。

### M5：翻译器与 CPU 开销

任务：DXP-11、12、13、16、17  
目标：

- D3D11/D3D12 游戏 CPU 开销下降；
- 至少一个 shader 后端 A/B 有结论；
- 至少两个 per-game fix 有效。

### M6：后端 POC（可选）

任务：DXP-18、19  
目标：

- DXVK 或 VKD3D-Proton POC 有明确数据；
- 决定是否继续投入。

---

## 7. 测量协议

### 7.1 环境

固定：

- 同一台机器；
- 同一 GPU（RX 9070）；
- 同一 Mesa/RADV 版本；
- 同一内核；
- 同一电源/性能模式；
- 同一 vCPU pinning / governor；
- 同一游戏版本、分辨率、画质、API。

### 7.2 冷/热

每种配置跑：

```text
cold 1：清 cache，第一次运行
cold 2：清 cache，第二次运行（验证可重复）
warm 1：保留 cache，第一次运行
warm 2：保留 cache，第二次运行
```

### 7.3 指标

- 平均 FPS；
- 1% low / 0.1% low；
- frame time p50/p95/p99；
- PSO 创建次数/总耗时；
- shader 编译次数/总耗时；
- cache hit/miss；
- barrier 数；
- submit 数；
- mvk 调用数/字节数；
- hypercall / VM exit 数；
- 显存分配/eviction 次数；
- GPU busy / CPU per frame。

### 7.4 工具

- `MANGOHUD=1` / `MANGOHUD_CONFIG=...`
- `perf stat` / `perf record -g`
- `MIME_D3D12_STATS=1`（新增）
- `MIME_VK_DUMP_SPIRV=1`（已有）
- Vulkan validation layer（debug）
- `tests/bench_zero_copy.c`（host 侧零拷贝/IO benchmark）

### 7.5 对比基线

- Mime 当前 `main`；
- Proton Experimental + VKD3D-Proton（同游戏、同 GPU、同 Mesa）；
- 如果 DXVK/VKD3D-Proton POC 可用，也作为基线。

---

## 8. 验收标准（Definition of Done）

一个任务完成必须满足：

1. 有对应 DXP ID 的 commit，提交信息用：

   ```text
   perf(d3d12): DXP-01 persist VkPipelineCache
   ```

2. `cmake -B build -G Ninja && cmake --build build` 通过。
3. 受影响的架构（x64，必要时 x86）都编译通过。
4. 有单元测试或可重复 benchmark。
5. 有 before/after 数据，写在 commit message 或 `docs/` 报告里。
6. 不破坏零拷贝 present、frame latency、HDR、多窗口。
7. 不改变 ABI/结构体/vtable/导出序号。
8. feature 报告与实际支持一致。
9. 有回退开关（env 或配置）。
10. 更新本文件的“状态”表。

---

## 9. 执行规则（给 AI）

1. **一次只做一个 DXP 任务。** 不要在一个 commit 里混多个大改。
2. **先测量，再改。** 没有 baseline 不做优化。
3. **先加开关，再改默认。** 新路径默认关闭，验证后再开。
4. **先保证正确，再保证快。** 用 validation layer、渲染对比、单元测试。
5. **不要改 ABI。** 尤其是 `guest/include/mime/win32/*.h` 的公开结构体。
6. **不要引入新的全局锁。** 热路径用已有锁/无锁结构。
7. **不要复制 Wine 用户态。** 只借鉴测试、workaround、缓存设计。
8. **许可证先确认。** DXVK zlib；VKD3D-Proton LGPL-2.1；Wine LGPL-2.1+。静态链接 LGPL 要满足可重链接/源码要求。
9. **保持 C23 风格。** 不引入 C++。
10. **改完更新文档。** 在本文件的状态表里写清楚：done / in progress / blocked。

---

## 10. 状态表

执行 AI 每完成一项就更新这里。

| ID | 状态 | Owner | Commit | 备注 |
|---|---|---|---|---|
| DXP-01 | todo | | | |
| DXP-02 | todo | | | |
| DXP-03 | todo | | | |
| DXP-04 | todo | | | |
| DXP-05 | todo | | | |
| DXP-06 | todo | | | |
| DXP-07 | todo | | | |
| DXP-08 | todo | | | |
| DXP-09 | todo | | | |
| DXP-10 | todo | | | |
| DXP-11 | todo | | | |
| DXP-12 | todo | | | |
| DXP-13 | todo | | | |
| DXP-14 | todo | | | |
| DXP-15 | todo | | | |
| DXP-16 | todo | | | |
| DXP-17 | todo | | | |
| DXP-18 | todo | | | |
| DXP-19 | todo | | | |
| DXP-20 | todo | | | |

---

## 11. 风险与开放问题

### 风险

- **正确性风险**：layout/barrier 改动最容易引入画面错误或 GPU hang；必须分阶段、可回退。
- **性能回归**：per-resource barrier 可能增加 barrier 数量；要用测量决定，不要假设“更精确一定更快”。
- **缓存污染**：错误的 key 会导致跨 driver/GPU 复用，轻则慢，重则崩溃。
- **许可证**：DXVK/VKD3D-Proton/Wine 的许可证不同，静态/动态链接要求不同。
- **维护成本**：同时维护 Mime 后端和 DXVK/VKD3D-Proton 后端会翻倍。
- **游戏差异**：一个大改可能修好一个游戏、弄坏另一个；必须有 per-game override。

### 开放问题

1. `dwproton` 具体指哪个项目/版本？本文按 DXVK + VKD3D-Proton + Proton 理解。
2. 目标游戏/benchmark 列表是什么？没有列表就无法定验收。
3. cache 放 guest C: 盘还是 host `~/.cache`？MVP 建议 guest，后续再优化。
4. 是否允许 vendor DXVK/VKD3D-Proton 源码？需要许可证确认。
5. 是否接受 per-resource layout 大改？如果不接受，DXP-07/08 只能做局部优化。
6. 目标 GPU/driver 矩阵：只 RX 9070 + RADV，还是更广？
7. 是否要求 32 位 x86 guest 也支持这些缓存/feature？
8. 是否要把 Steam/Fossilize 的 cache 格式兼容进来，还是只做 Mime 自有格式？

---

## 12. 参考代码地图

```text
guest/d3d12/device.c          D3D12 设备、feature、pipeline cache、residency
guest/d3d12/pipeline.c        PSO、DXBC/DXIL 编译、CachedPSO
guest/d3d12/command.c         command list、barrier、render、draw/dispatch
guest/d3d12/resource.c        heap、resource、layout、sparse
guest/d3d12/queue.c           queue、fence、submit
guest/d3d12/swapchain.c       present、frame latency、HDR
guest/d3d12/descriptor.c      descriptor heap / descriptor buffer
guest/d3d12/stateobject.c     ray tracing state object
guest/d3d12/raytracing.c      acceleration structure

guest/dxgi/factory.c          swapchain 创建、IMimeDXGIPresenter
guest/dxgi/adapter.c          memory budget、adapter
guest/dxgi/output.c           output、HDR、color space

guest/d3d11/                  D3D11 翻译层
guest/lib/dxbc/               DXBC → SPIR-V
guest/lib/dxil/               DXIL → SPIR-V

guest/vulkan-1/device.c       vkGetPipelineCacheData、Vulkan 调用编码
guest/vulkan-1/wsi.c          vkCreateWin32SurfaceKHR、vkCreateSwapchainKHR

host/vulkan/vulkan.c          mvk 解码、pipeline 线程池、pipeline cache data
host/vulkan/vkwsi.c           零拷贝 WSI、DMA-BUF、direct scanout
host/vulkan/budget.c          memory budget
host/linux/ui.c               Wayland surface、窗口 present
host/linux/gpu.c              host GPU/GL 路径

tests/bench_zero_copy.c       零拷贝/IO benchmark 风格参考
```

---

## 13. 参考资料

- Mime 上游：<https://code.vexcited.com/mime/mime>
- Mime GitHub 镜像：<https://github.com/vexcited/mime>
- DXVK：<https://github.com/doitsujin/dxvk>（zlib/libpng）
- VKD3D-Proton：<https://github.com/HansKristian-Work/vkd3d-proton>（LGPL-2.1）
- Wine：<https://www.winehq.org/>（LGPL-2.1+）
- Proton：<https://github.com/ValveSoftware/Proton>
- Fossilize：Steam 的 Vulkan pipeline capture/replay 思路
- Vulkan 规范：pipeline cache、`VK_EXT_graphics_pipeline_library`、`VK_KHR_pipeline_binary`、`VK_KHR_present_wait`

---

## 14. 一句话

> **先做缓存（DXP-01..06），再做精确同步（DXP-07/08），然后处理显存和 VM 开销；DXVK/VKD3D-Proton 后端是最后的选择，不是第一步。**
