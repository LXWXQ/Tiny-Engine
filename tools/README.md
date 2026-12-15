# Tiny Engine 依赖与验证工具

## 一条命令

从仓库根目录执行：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/Validate.ps1
```

默认行为：

1. 运行 `tools/SetupDependencies.ps1`，检查/下载固定版本的第三方依赖；
2. 执行 TD-08 dead-file guard（废弃 shader / Descriptor 旧系统 / 源目录 `.spv` 不得回归）；
   `tools/DocCheck.ps1` 检查文档系统一致性（根目录只留 `README.md`、front-matter、父索引覆盖、相对链接、体量上限）。规则见 `docs/00-meta/doc-rules.md`；
3. 删除旧 `build/`，执行全新 configure + Debug build；
4. 跑 `--jobtest`；
5. 跑 `--config-test`（TD-09 配置 v0->v2 迁移、备份、损坏/未来版本保护）；
6. 跑四种 `--selftest 120` 组合（Bloom / SSAO 开关）；
7. 跑 `--selftest 120 --cross-queue-test`（TD-02 跨队列回归，至少 20 帧）；
8. 跑 `--selftest 20 --compute-test`（TD-07 compute probe 独立回归）；
9. 跑 `--selftest 120 --resize-test`（TD-03 窗口缩放 / 动态分辨率 / 最小化恢复）；
10. 跑 `--selftest 120 --render-scale 0.5`（TD-03 启动即降分辨率）；
11. 跑 `--selftest 150 --material-stress`（TD-04 材质槽位延迟回收压力测试）；
12. 跑 `--selftest 20 --subresource-test`（TD-05 mip/layer + buffer 区间正向探针）；
13. 跑 `--subresource-error-test`（TD-05 写 mip0 后读 mip1 的反例检查）；
14. 每次运行都要求退出码为 0、stderr 字节数为 0。

任意一步失败都会返回非零退出码。日志在 `build/validation/<timestamp>/`。

## P0 调试 / 剖析基础设施

Validate.ps1 额外覆盖 3 项 P0 用例；并会对所有会创建 Vulkan 设备的用例追加一条全局断言：
stdout 必须出现 `[Validation] errors=0 warnings=0`（验证层消息不再写 stderr，改由 diag 模块统计）。

| 测试 | 目的 |
|---|---|
| `p0-build-info` | `--build-info`：报告本二进制编译进的 & 本次开启的调试能力 |
| `p0-diagnostics-selftest` | 诊断管线自检（合成消息 -> 计数 + JSONL 落盘） |
| `p0-gpu-timing` | 每 pass GPU 计时 -> `gpu_timing.csv` |

### 调试包：tools/Profile.ps1

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/Profile.ps1 -Frames 300
```

一次调用产出 `build/profiles/<timestamp>/`：

- `env.txt`：`vulkaninfo --summary` 环境快照（优先 SDK 版 `vulkaninfoSDK.exe`）
- `gpu_timing.csv`：每 pass GPU 时间
- `run.stdout.log` / `run.stderr.log`（stderr 必须 0 字节）
- `manifest.json`：会话元数据 + 每 pass 平均 GPU 时间

可选开关：`-ValidationSync`（本次额外开同步校验）、`-SkipGpuTiming`（关闭 GPU 计时）。

### 引擎侧调试 flag（随用随开，默认关）

| flag | 作用 |
|---|---|
| `--build-info` | 打印能力清单后退出（不创建窗口）|
| `--gpu-timing` / `--gpu-timing-csv <path>` | 每 pass GPU 计时并写 CSV |
| `--validation-features bp,sync` | 启用验证层 best-practices / 同步校验 |
| `--validation-jsonl <path>` | 验证层消息写 JSONL（默认不落盘）|
| `--diagnostics-test [path]` | 诊断管线自检（合成消息）|

编译期开关见根 `CMakeLists.txt` 的 `TINY_ENABLE_*`；设计原则见 `DEBUG_PROFILE_PLAN.md` §1.5。

## P1 调试 / 剖析基础设施

Validate.ps1 现已覆盖 17 项（新增 `p1-screenshot`）。

### 无头截图 + 视觉回归（P8-4 起为全分辨率比对）

```powershell
# 预设截图（8 个：p6-2m-plain / p6-2m-preview / p6-2m-replace / p6-2m-replace-elevated /
# p6-2m-lod2 / p6-2m-lodbase8 / p6-multi-replace / p6-empty-teapot）
powershell -NoProfile -ExecutionPolicy Bypass -File tools/Screenshot.ps1 -ListPresets
powershell -NoProfile -ExecutionPolicy Bypass -File tools/Screenshot.ps1 -Preset p6-2m-replace -BuildDir build-ninja -Config Release -Frame 40 -Out build-ninja/shots/replace.png

# 与金标比对（退出码非 0 = 回归）
powershell -NoProfile -ExecutionPolicy Bypass -File tools/Screenshot.ps1 -Preset p6-2m-replace -BuildDir build-ninja -Config Release -Frame 40 -Out build-ninja/shots/replace.png -Golden tools/golden/p6-2m-replace.png -MaxMeanDiff 0.5 -MaxOver8Percent 0.5 -DiffImage build-ninja/shots/replace.diff.png

# 直接比两张已有的图
python tools/image_diff.py --baseline a.png --current b.png --diff d.png --max-mean 2.0

# 校验套件里的那项
powershell -NoProfile -ExecutionPolicy Bypass -File tools/Validate.ps1 -Only p8-golden-diff -NoBuild -BuildDir build-ninja -Config Release
```

- `-Mode runtime`（缺省）：走真实运行时路径，并追加 `--set r.ui.panels=false` 关掉 ImGui 面板 ——
  纯 3D、1920×1080、两次运行逐位一致。金标用这条（决策 134）。
- `-Mode viewport`：走 `--editor --screenshot-viewport`（1135×756）。也可复现，但编辑器是在场景装载前初始化的，
  采到的是 meshlet 预览臂（没有材质槽位、`lodBase` 不参与选择），**不能**用来验证替换绘制（决策 134）。
- `image_diff.py` 输出 `mean` / `mean_diff` / `max_diff` / `diff_px` / `over8` / `hole_like` / `bbox`；
  `hole_like` = 变了且当前帧接近黑色，即真缺陷（决策 126 的单像素针孔属于这一类）。
- 金标 6 张：`p6-2m-replace` / `p6-2m-plain` / `p6-multi-replace` / `p6-empty-teapot` /
  `p6-2m-lod2`（`lodBase=8192`，强制全 L2）/ `p6-2m-lodbase8`（全 L0 参考）。
- `Validate.ps1 -Only p8-golden-selftest` 先证「同预设连拍两张逐位一致」，再谈阈值。
- 金标 `tools/golden/*.png` 随仓库提交，反映当前机器 + 驱动 + `config/engine.json`；换机器要重新出图并重定阈值。
- 采集日志写到 `%TEMP%\TinyEngineScreenshot\`（不落在输出图旁边，`tools/golden/` 只放 PNG）。
- 引擎侧：`--screenshot <path>` + `--screenshot-frame <n>`（不指帧则自检 `min(frames,60)`），
  `--screenshot-viewport` 只在 `--editor` 下拍纯 3D 视口。

### 一次性准备剖析依赖

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/SetupProfiling.ps1
```

下载 Tracy（源码 + 工具二进制）到 `3rdParty/tracy`，RenderDoc 的 `renderdoc_app.h` 到 `3rdParty/renderdoc`。
两个能力都默认编译期 OFF，不放置依赖也不影响默认构建（CMake 只 warning 并自动禁用）。

### Tracy 时间线

```powershell
cmake -S . -B build -DTINY_ENABLE_TRACY=ON
cmake --build build --config Debug
.\build\Debug\TinyEngine.exe --build-info    # 应显示 tracy=1
```

无人值守抓取：后台跑引擎，另一个终端 `3rdParty/tracy/bin/tracy-capture.exe -o s.tracy -s 6`；
再 `tracy-csvexport.exe -g s.tracy` 导出每个 GPU zone 事件（**`-g` 才是 GPU；默认只导 CPU 统计**）。

已实现：`src/Core/Profiler.h`（CPU zone / 帧标记）+ `src/RHI/GpuProfiler.*` + RenderGraph 里每 pass 的
GPU zone；配合 `TRACY_ON_DEMAND`，未连接 server 时不记录。

### RenderDoc 抓帧

```powershell
cmake -S . -B build -DTINY_ENABLE_RENDERDOC=ON
cmake --build build --config Debug
.\build\Debug\TinyEngine.exe --build-info    # 应显示 renderdoc=1
```

抓帧：`tools/Capture.ps1 -Frame 120`（内部 `renderdoccmd capture ... --capture-frame 120`）。
未注入 RenderDoc 时 `--capture-frame` 是安全空操作（已验证，stderr 0 字节）。

> **厂商提示**：NVIDIA 的 `nsys` / `ncu` 属于厂商专用工具，已降级为可选补充（见 `DEBUG_PROFILE_PLAN.md` §3 G 组），不进默认回归。默认调试链路（Tracy / RenderDoc / 验证层 / SPIRV-Tools / 截图）**厂商中立**，换 AMD/Intel 同样可用。

### 深度校验作业（厂商中立）

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/DeepValidation.ps1 -Frames 60
```

一次跑四种验证层模式并汇总到 `build/deepvalidation/<timestamp>/summary.json`：

| mode | 内容 | 是否门禁 |
|---|---|---|
| `sync` | 同步校验（hazard）| **是**（errors 必须为 0）|
| `bp` | Best Practices（性能提示）| 否（只报告）|
| `gpuav` | GPU-AV（着色器越界）| 否（有 `WARNING-Setting-Limit-Adjusted` 信息性提示）|
| `printf` | Debug Printf 着色器日志 | 否 |

**独立作业**：不改变默认 `Validate.ps1` 基线（18 项），也不参与发布验收。

引擎侧 flag：`--validation-features gpuav` / `--device-fault-test`（`VK_EXT_device_fault` 能力自检）。

### 一键证据包（P3-1）

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/DebugBundle.ps1 -Frames 150
```

产出 `build/bundles/<timestamp>/`（或 `-Name <x>`），把一次排查需要的证据全部打包：

| 内容 | 说明 |
|---|---|
| `manifest.json` | 机器可读索引：每步状态、验证层计数、每 pass GPU 均值、全部 artifact 列表 |
| `summary.md` | 人 / 大模型可读的概览 |
| `build_info.txt` | `--build-info`（本二进制编译进了哪些调试能力）|
| `env.txt` | `vulkaninfo --summary` 环境快照 |
| `run/` | 主运行：stdout / stderr / `gpu_timing.csv` / `screenshot.png` |
| `validation/` | `validation.jsonl`（仅当验证层真的产生消息时才创建）|
| `deep/` | 深度校验作业报告（sync / bp / gpuav / printf）|
| `baseline_diff/` | 与 `build/baseline/default` 的回归 diff |

可选开关：`-SkipDeepValidation`、`-SkipBaselineDiff`、`-SkipScreenshot`、`-DeepFrames <n>`。
`Profile.ps1` 是这个包的**轻量版**（只有 env + gpu timing）；要全量证据就用 `DebugBundle.ps1`。

### 基线 + 回归 diff（厂商中立）

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/Baseline.ps1 -Action Save -Frames 150
powershell -NoProfile -ExecutionPolicy Bypass -File tools/Baseline.ps1 -Action Diff -Frames 150
```

一次采集同时覆盖三个维度，并写入 `build/baseline/<Name>/baseline.json` 与
`build/baseline/_current_<ts>/diff.json`：

| 维度 | 来源 | 判定 |
|---|---|---|
| GPU 时间 | `--gpu-timing` -> 每 pass 均值 | 超过 `max(MaxPassRegressionMs, base * MaxPassRegressionPct%)` 判回归 |
| 验证层 | stdout `[Validation] errors/warnings` | errors 增加、或 warnings 超过 `MaxWarningsIncrease` 判回归 |
| 视觉 | `--screenshot` -> 与基线 PNG 逐通道均值差 | 超过 `MaxMeanDiff` 判回归 |

要点：
- 前 `-WarmupFrames`（默认 30）帧会被剔除，否则冷启动升频会让基线系统性偏慢；
- 截图帧会自动钳制到 `-Frames` 以内；
- Debug 构建的绝对 ms 噪声大，这是**相对回归检测**，阈值故意放宽；
- `Validate.ps1` 末尾会跑一次 `Save`+`Diff` 自测（`p3-baseline-diff`）。

### 剖析构建回归

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/Validate.ps1 -EnableProfiling
```

`-EnableProfiling` 把 `-DTINY_ENABLE_TRACY=ON -DTINY_ENABLE_RENDERDOC=ON` 传给 configure，
并额外跑一项 `p1-profiling-enabled`（共 18 项）。不加该开关即默认构建，17 项。

Bloom 关闭的 selftest 还会检查 `[TD06] Bloom disabled: skipping Bright + Down + Up passes`；
普通 selftest 会检查 `[TD07] ComputeProbe disabled: no probe dispatches or CPU readback`，
只有 `--compute-test` 才允许出现 D-5 probe 的 GPU 写/CPU 读回。

## P6 几何分母（`tools\PassMedian.ps1`）

`bench.ps1` 只给 FPS 与波动，`--gpu-timing-csv` 只给 per-pass 时间 —— 两者都没有「同一条命令、同一机位、同一统计窗口」的对照读数。`PassMedian.ps1` 补这一块：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\PassMedian.ps1 -Config Release -Scenario meshlet-2m-cull -Frames 120 -Runs 2
```

- 每个场景跑 `-Runs` 次 `--selftest <Frames> --gpu-timing-csv`，剔前 `-DropFrames` 帧后对每个 pass 取**池化中位数**，落 `build-ninja\passtime\<stamp>\<scenario>\passtime.md`。
- 同一次运行记录：exit 码、stderr 字节、FPS、`[SelfTest] telemetry`、`[Validation] errors/warnings`、GPU frame 中位、`[SceneGpu] cull stats`、`[meshlet] submitted clusters|triangles|vertex slots`。任一失败 exit 1。
- 场景表：`default` / `voxel-world` / `lights-512` / `cube-field` / `p6-2m` / `meshlet-teapot` / `meshlet-teapot-cull` / `meshlet-2m` / `meshlet-2m-cull` / `p6-2m-meshlet` / `p6-2m-meshlet-cull`。机位与 `bench.ps1` 同一个建立镜头。
- 只有 `p6-2m` 与 `p6-2m-meshlet*` 三臂是**同内容 A/B**（同一个场景、同一份网格，差别只在提交方式）。`meshlet-teapot*` 与 `meshlet-2m*` 是在 `default` 场景前面加画一个 meshlet 资产，只能读「每簇成本」，不能拿来判「几何阶段 −X%」。
- `-CVar "r.meshlet.instances=<n>"`（决策 130，取代旧的 `-MeshletInstances`）转发成 `--set`：**成本模型探针，不是特性**。同簇数下把每条命令的 `instanceCount` 设成 n，每簇顶点工作翻 n 倍而命令数不变 —— 耗时随 n 涨是每顶点成本，不涨是每命令固定成本（决策 107 用它判定「89 ns/命令」）。n > 1 时画面是错的，只用于计时。
- 口径硬规则（决策 94/105）：FPS 抖动 3~7% 不能作判据，只认 pass 中位；探针读数依赖机位，机位必须固定；性能结论只在 Release 算数。
## 长跑与同批次 A/B（`tools\Soak.ps1` / `tools\AbBa.ps1`）

`Validate.ps1` 是一次性用例，`bench.ps1` 是单向读数 —— 「连跑 30 分钟会不会崩/漏/掉帧」和「这个开关到底快了多少」没人回答。两个脚本补上：

```powershell
# 分块长跑：默认 30 分钟、300 s 一块，每块独立进程
powershell -NoProfile -ExecutionPolicy Bypass -File tools\Soak.ps1 -Minutes 30 -ChunkSeconds 300 -OutDir build\soak
# 同批次交替对照：每轮 A,B,B,A，臂间只有命令行片段不同
powershell -NoProfile -ExecutionPolicy Bypass -File tools\AbBa.ps1 -Scenario lights-512 -Rounds 3 -Frames 500
powershell -NoProfile -ExecutionPolicy Bypass -File tools\AbBa.ps1 -ArmBArgs '--no-merged-buffers'
```

- `Soak.ps1` 先 probe 120 帧测 FPS 定每块帧数，再按分钟数分块跑 `--selftest N --hidden --stats-frame`；判据：退出码 0、stderr 0 字节、`[Validation] errors=0 warnings=0`、images 增长 ≤ 10%、heap0 增长 ≤ `-MaxHeapGrowthMiB`（默认 64）、末块 FPS ≥ 首块 `(1 - MaxFpsDriftPct/100)`（默认 90%）。`PASS` 退出 0，报告写 `<OutDir>\soak.txt`。
- `AbBa.ps1` 每轮 `A,B,B,A`，取每轮配对差 `mean(A_first,A_last) - mean(B_first,B_last)` 抵消批内漂移；所有轮同号且 |均值| ≥ `-MinEffectPct`（默认 0.5%）才下结论，否则打印 `not separable within noise`；报告写 `<OutDir>\abba.txt`。机位与 `bench.ps1` 相同，场景表 `default / voxel-world / lights-512 / cube-field`。
- 臂参数是命令行片段。`-ArmBArgs @("--set","r.render.barrierBatch=false")` 只能同进程调用，`-File` 调用时只能传单 token（`-ArmBArgs '--no-merged-buffers'`）。
- CI 入口：`.github/workflows/gpu-smoke.yml`，仓库变量 `GPU_RUNNER == 'true'` 门控；push/PR 跑 1 分钟冒烟，nightly 与 `workflow_dispatch -f minutes=N` 跑长跑。Windows runner 需交互式登录（`--hidden` 仍要桌面会话）。

## Vulkan SDK

CMake 通过 `find_package(Vulkan REQUIRED)` 自动定位。推荐设置：

```powershell
$env:VULKAN_SDK = "D:\work\vulkan"
```

也可以显式传：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/Validate.ps1 -VulkanSdk "D:\work\vulkan"
```

## 快速迭代

依赖已经准备好、只想增量构建时：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/Validate.ps1 -Incremental -SkipSetup -Frames 20
```

### Ninja 增量构建：tools/build.ps1

`Validate.ps1` 走的是"删 `build/` + VS 生成器全量"的验收路径，日常开发用这个更快：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/build.ps1            # Debug
powershell -NoProfile -ExecutionPolicy Bypass -File tools/build.ps1 -Config Release
powershell -NoProfile -ExecutionPolicy Bypass -File tools/build.ps1 -Target TinyEditor
```

首次运行会 configure（`Ninja Multi-Config`，产物在 `build-ninja/<Config>/`），之后只增量。
全量 Debug 约 16s（VS 生成器 + `/MP` 约 26s，串行 103s），无改动 0.06s。

脚本还多做两件事：把控制台切到 UTF-8；核对 `rules.ninja` 里的 `/showIncludes` 前缀与
编译器真实输出字节一致（CP936 控制台里 CMake 会写错，症状是改头文件后不重编）。
参数：`-BuildDir`、`-Config`、`-Target`、`-Jobs`、`-Reconfigure`、`-Clean`。
等价手动命令与预设见 `CMakePresets.json`（`ninja` / `vs2022` 两套）。

## 固定依赖版本

TD-03 的动态分辨率也可以在运行时通过 ImGui 的 `Render Scale` 滑杆调整，
或使用命令行 `--selftest N --render-scale 0.5`。

`SetupDependencies.ps1` 的 manifest 固定了下面这些版本/提交：

| 依赖 | 版本 |
|---|---|
| GLFW | 3.4 |
| GLM | 1.0.3 |
| Dear ImGui | 1.92.6 |
| stb | `f4a71b1` |
| tinyobjloader | v2.0.0 |
| VulkanMemoryAllocator | v3.4.0 |
| tinygltf | `b3e0d78` |
| EnTT | v3.16.0（C++17 兼容） |

`3rdParty/` 不入库，下载缓存放在 `3rdParty/.cache/`。可以用
`-DependenciesRoot <path>` 指向别的目录。`spdlog` 是可选依赖，当前引擎未启用。

## CMake 约定

- `SOURCES` 使用 `CONFIGURE_DEPENDS`，新增 `src/*.cpp` 后不再需要手动重新 configure。
- 所有必需头文件在 configure 阶段检查，缺依赖时会直接提示运行本工具。
- Shader 仍由 Vulkan SDK 的 `glslangValidator` 在构建前编译。
- `/MP` 只在非 Ninja 生成器下启用：Ninja 已按编译命令并行，再叠 `/MP` 是线程超订。
- `src/pch.h` 默认预编译（`TINY_PCH=ON`）：只放 std / glm / vulkan 这类公共头；改它会全量重编。`-DTINY_PCH=OFF` 可关闭。
- `CMakePresets.json` 提供 `ninja` / `vs2022` 两套 configure + build 预设；`tools/build.ps1` 是 ninja 路径的一键封装。

> **脚本约定**：`tools/*.ps1` 一律纯 ASCII。Windows PowerShell 5.1 读无 BOM 的 .ps1 时按 ANSI 解码，中文注释会吞掉下一行代码（本项目已踩过两次）。
