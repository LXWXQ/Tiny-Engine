---
id: build/troubleshooting
title: 构建与运行故障排查
type: build
scope: 空（症状 -> 原因 -> 修法）
read-when: 构建失败、启动失败、或回归莫名失败时
size: ~164 行
updated: 2026-12-15
---

# 故障排查

按症状查。每条给"现象 / 原因 / 修法"。

## 1. CMake 配置阶段

### 1.1 `Could NOT find Vulkan (missing: Vulkan_LIBRARY Vulkan_INCLUDE_DIR)`

- **原因**：`VULKAN_SDK` 没设，或设成了 `...\Bin` 而不是 SDK 根目录。
- **修法**：`$env:VULKAN_SDK = "D:\work\vulkan"`（根目录，含 `Include/` 与 `Lib/`）。

### 1.2 `缺少第三方依赖文件：.../3rdParty/entt/src/entt/entt.hpp`

- **原因**：本地 EnTT 是 v4 布局或 single_include 布局。
- **修法**：`powershell -File tools/SetupDependencies.ps1` 重装 v3.16.0。
  详见 [dependencies](dependencies.md) §2。

### 1.3 `找不到 glslangValidator`

- **原因**：Vulkan SDK 未安装，或 SDK 里没有 glslang。
- **修法**：装完整 Vulkan SDK；或 `-DGLSL_VALIDATOR=<绝对路径>`。

## 2. 编译 / 链接阶段

### 2.1 shader 编译报 `'#' : unexpected token` 或 `ES shaders for SPIR-V require version 310 or higher`

- **原因**：shader 文件带 **UTF-8 BOM**，`#version` 没被识别。
- **修法**：去掉前 3 个字节。检查脚本见 [shaders](../20-pipeline/shaders.md) §4。
- **预防**：不要用 PowerShell `Set-Content` / `Out-File` 写 shader。

### 2.2 链接期 `unresolved external symbol`（新加了 `.cpp`）

- **现象**：新增一个 `.cpp` 并在 `main.cpp` 里调用后，**第一次** `cmake --build` 报 `main.obj : error LNK2019: 无法解析的外部符号 ...`，但源码本身没错，**再跑一次同一条命令就成功**。这是已知行为，不是代码坏了。
- **原因**：`CMakeLists.txt:60` 的 `file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS "src/*.cpp")` 发现 glob 变化会触发 CMake 重新生成；重新配置与本次构建交叉进行，静态库 `tiny_core` 的归档早于新 `.cpp` 的 obj 入档，链接时自然看不到新符号。
- **修法**：再跑一次 `cmake --build build --config Debug`。不要删构建目录，不要改参数。
- **确认符号真的编出来了**：在 `build\` 下找到该 `.cpp` 对应的 `.obj`（在 `*_core.dir\Debug\` 之类的目录里），`dumpbin /symbols <obj> | findstr <函数名>`。
- **另一种情况**：只有把 `CONFIGURE_DEPENDS` 去掉时，才会退化成"glob 没更新"，那时才需要手动重跑 `cmake -S . -B build ...`。

### 2.3 一屏看不懂的 C++ 错误（中文注释处）

- **原因**：源码被按 ANSI 重编码，中文变乱码导致从乱码处开始一路语法错。
- **修法**：`git checkout` 恢复该文件，用编辑器（UTF-8 无 BOM）重新修改。

## 3. 运行期

### 3.1 `GPU 不支持 maintenance4；无法使用 SPIR-V 1.6 的 LocalSizeId 执行模式`

- **原因**：GPU / 驱动过老，不支持 Vulkan 1.3 核心的 `maintenance4`。
- **修法**：换驱动；或把 compute shader 的编译目标降到 `--target-env vulkan1.2`
  （会退回 `WorkgroupSize` 内建，但 best-practices 会报 2 条弃用 warning）。

### 3.2 VMA 断言 `Some allocations were not freed before destruction of this memory block!`

- **原因**：销毁顺序错，有资源在 `vmaDestroyAllocator` 之后才释放。
- **修法**：检查 `~FirstApp` 的显式销毁顺序，见
  [resource-lifetime](../10-architecture/resource-lifetime.md) §3。
- **定位**：`-DTINY_VMA_LEAK_CHECK=ON` 重新构建，日志会打印未释放分配的名字。
- **第四条来源（2026-12-14，决策 210）**：视图扩展（`viewExtensions`）持有的分配。注册表是
  `FirstApp` 的**成员**，比 `vulkanDevice` 活得久，`~FirstApp` 的销毁序列里原本没有它 ——
  现在由 `IViewExtension::shutdown()` + `ExtensionRegistry::shutdown()` 在最前面收尾。
  另一个陷阱是扩展析构里用 `unique_ptr::release()` 代替释放资源：那样对象不析构，
  VMA 分配永远不归还，退出时就是这条断言（p7 组 4 条金标一直是 `CAPTURE-FAIL` 的原因）。

### 3.3 `[Config] config selfTest FAIL: cannot create temp directory`

- **原因**：进程无法写入 `%TEMP%`（受限沙箱 / 权限）。
- **修法**：把 `TEMP` 与 `TMP` 指到可写目录再跑 `--config-test`。

### 3.4 窗口起来但黑屏 / 花屏

按顺序查：

1. `--validation-features sync` 有没有 hazard；
2. `--validation-jsonl out.jsonl` 看验证层具体报什么；
3. 确认 `Resources/` 里的模型与 HDR 存在且路径对（`AssetPaths.h` 是 configure 时写死的）；
4. RenderDoc 抓帧看绑定与附件（见 [tools](../60-debug-profiling/tools.md)）。

### 3.6 `vkFlushMappedMemoryRanges` 报 `VUID-VkMappedMemoryRange-size-01390`

给 UBO/表头只刷十几个字节时容易踩：`size` 必须是 `VkPhysicalDeviceLimits::nonCoherentAtomSize`（本机 `0x40`）
的整数倍，或者 `offset + size` 正好等于整块内存大小。本机实测一次不改，自检里就是**每帧一条** `errors`
（`--selftest 45` 出来 `errors=45 warnings=0`，画面完全正常，只有金标 `CAPTURE-FAIL exit=1`）。
修法：把 `flushRange.size` 从 16 改成 64（`src/Render/LightingPass.cpp` 里的大气表头就是这么修的）。

### 3.7 `--set <开关>=1` 明明传了，C++ 读出来还是默认值

`--set` 只走 **float** 通道。用 `registry.registerBool("r.xxx.enabled", ...)` 注册的键，`--set` 会被
**静默忽略**（不报 unknown CVar，也不生效）。需要现场开关的 CVar 一律 `registerFloat(..., 0.0f, 0.0f, 1.0f)`，
在代码里自己 `> 0.5f` 判断。

### 3.8 「天空像素到底在哪」——查 `pbr.a`

`lighting.frag` 里 `if (length(N) < 0.1)` 那条"天空透传"分支是**死代码**（把它换成 `if (true)` 强制输出
一个常量色，画面逐像素不变）。实测天空像素的判据是 **G-Buffer `pbr.a == 0`**：全画面 54% 是 0（没写过）、
46% 是 1.0（几何）。要看一眼就把 `outColor = vec4(vec3(pbr.a), 1.0)` 打出来，0 的那一片就是背景/天空。
给 `skybox_mrt.frag` / `sky_geometry.frag` 写哨兵值没用——它们写的 MRT 不是照明读的那张。

### 3.5 回归 "stderr 不为 0 字节"

- **原因**：某处 `std::cerr` 输出了。验证层回调**已不再写 stderr**，
  所以多半是 `GLTFLoader` 警告、`GeometrySystem` 的"没有有效材质槽位"之类。
- **修法**：看 `build/validation/<ts>/tests/<name>.stderr.log` 的具体内容。

## 4. 回归脚本

### 4.1 `p3-baseline-diff` / `p3-debug-bundle` 报 `Processing -File 'C:\Users\Admin\Desktop\Vs' failed`

- **原因**：仓库路径含空格，而 `Start-Process -ArgumentList` **不会**给数组元素加引号。
- **修法**：已修 —— 6 个工具脚本都有 `Quote-NativeArg` 辅助函数，
  传路径参数前必须过它。新增脚本时照做。

### 4.2 `no baseline '_selftest' at ...`

- **原因**：`Baseline.ps1 -Action Diff` 之前没跑过 `-Action Save`，或 Save 步骤失败了。
- **修法**：先看 `p3-baseline-save.err` 的内容。

### 4.3 双击启动闪退，什么都看不到


- **先看弹窗**：交互式启动失败会先弹原生 `MessageBox`，标题 `Tiny Engine 启动失败`，正文含阶段、
  原因、`startup-error.log` 的完整路径、`--help` 与 Vulkan 下一步；点“确定”后进程以失败码退出。
- **再看日志**：可执行文件旁边的 `startup-error.log`（每次启动失败追加一段，含时间、阶段、
  消息、工作目录与提示）。日志里拿去和 `build/validation/<时间戳>/` 对照。
- **无人值守**：`--hidden`、`--selftest`、截图、地形测试等路径不弹窗，只写日志与 stderr，
  否则回归会卡在等人的“确定”上。
- **已覆盖**：缺 Vulkan 1.3 / 必需特性、创建窗口失败、创建设备失败等一切从 `main` 抛出的致命错误；
  设备丢失且驱动未暴露 `VK_EXT_device_fault` 时也会写这个文件并打印原因与下一步。
- **弹窗失败时**：没有交互桌面（服务/自动化环境）时 `MessageBoxW` 会返回 0，stderr 会打印
  `[Startup] MessageBoxW failed (GetLastError=...)`；错误仍完整写在日志里。

### 4.4b 金标 21/26 全红——先看它跑的是哪个 exe

- **症状**：`tools\Golden.ps1 -Diff` 突然 21 个用例 FAIL（`[diff] FAIL mean 6.46 > 1.0`），而改动本身只是加了几个 CVar。
- **原因**：`Golden.ps1` 默认 `-Config Release -BuildDir build`，本仓库用 `build-ninja`，于是回落到
  `build-ninja\Release\TinyEngine.exe` —— 那个 exe 可能是**前一天**的。日志第一行就写着
  `[screenshot] ... not found, using ...\build-ninja\Release\TinyEngine.exe`。
- **修法**：跑金标前先
  `cmd /c "call vcvars64.bat && cmake --build build-ninja --config Release -- -j 12"`，
  确认 `build-ninja\Release\TinyEngine.exe` 的时间戳是刚才。重建后同一套用例 26/26 PASS。
- **别用**后台 `Start-Process -RedirectStandardOutput` 去重建：参数里的引号会被吞，构建根本没跑，
  exe 时间戳不变，很容易被当成「已经重建」。（本次就这么白跑了一轮。）

### 4.4a 截图量化「改了没效果」——先确认截图里有没有 ImGui 面板

- **症状**：改曝光/分级/CVar 后，截图 `mean`、`mean|d|` 几乎不动（0.0x 灰阶），于是误判「改动无效」。
- **原因**：`TinyEditor.exe` 的截图是**整个编辑器窗口**——画面只占视口一块，其余是 ImGui 面板，
  整帧统计被面板摊薄。本次 A25 排查就因此绕过一大圈。
- **修法**：量化截图一律用 `TinyEngine.exe` + `--set r.ui.panels=false`
  （面板开关见 `src/Core/ApplicationCVars.cpp` 的 `r.ui.panels`、`src/Core/ImGuiSystem.cpp`）。
  自检办法：把 `present.frag` 的 `outColor` 临时写成 `vec3(inUV, 0.5)`，四角应该是
  (0,0,·)/(1,0,·)/(0,1,·)/(1,1,·) 的渐变；四角同色说明画面外侧还有别的图层。
- **顺带**：`--set` 写错名字不会报错也不生效，量化前先确认 CVar 真的存在。

### 4.4 窗口比屏幕大，状态栏/关闭按钮够不着


- **行为**：启动时按主显示器工作区的 92% 收敛窗口尺寸，日志里有
  `[Window] sizing | workarea=... scale=... -> WxH (fits|clamped)`。
- **1366x768 笔记本** → 窗口收敛到 1177x662；**150% 缩放**时工作区只有 1280x720，同样收敛。
- **仍 open**：字体固定 16px，不随 DPI 缩放（界面字偏小）。

### 4.5 手动跑过 --selftest 后编辑器用例集体 FAIL

症状：手动执行 `TinyEngine.exe --selftest 5`（或 `--selftest 5 --texture-budget 64`）之后，
`tools\Validate.ps1` 里所有 `TinyEditor.exe` 用例一起失败，stderr 都是同一行：

```
[Editor] selfTestWithScene FAIL: streaming serialization |  | sceneComponents=12
```

原因：`--selftest` 会按运行期状态改写 `Resources/Scenes/main.scene.json`（多出
`Runtime Player` 实体、相机位姿变化）和 `config/engine.json`。编辑器自检虽然带
`--empty-scene`，启动时仍会读这两个文件，"存档往返后角色数 = 1 / 流送 chunk = 0"
这类断言就会被多出来的实体打破。

修法：把这两个文件恢复后再跑回归。

```
git checkout -- Resources/Scenes/main.scene.json config/engine.json
```

`Validate.ps1` 自己也会改写它们，所以提交前务必确认这两个文件不在 `git status` 里。


### 4.6 加了 `--cloud-demo` 的截图「改了 `--camera` 却没变化」

先看日志里有没有 `[Cloud] demo scene ready`：`--cloud-demo` 会自己设相机（`src/Core/Application.cpp:1412-1442`，`(0,35,80)` / yaw 180），而这段跑在 `--camera` 覆盖（`src/Core/Application.cpp:378-383`）**之后**，所以两个开关同时给时 `--camera` 完全不生效。实测两组机位 `mean|d|=0.007`（等于没改），不带 `--cloud-demo` 时 yaw 0 vs 180 差 31.955。
- 要固定机位又要有云：`--sun-demo --cloud-demo` 后不要再指望 `--camera`，改用「同一组开关连续跑两次、只翻一个 CVar」的对照法。

### 4.7 神光「开着但画面没有任何变化」——先确认太阳在画内（日盘另看 `r.atmosphere.enabled`）

`GodRayPass::addToGraph` 有三道早退（`src/Render/GodRayPass.cpp:169-232`）：`r.render.noGodRays` 或 intensity ≤ 0、`inFront < 0.5`（太阳在相机背后）、**`sunUV ∉ [0,1]`（太阳出画）**。太阳出画时连 `[GodRay] first draw | ... sunUV=(..) inFront=1` 这行日志都不打，很容易被误判成「着色器没生效」。用 `--sun-demo` 起一个保证太阳入画的场景再调；`r.godray.intensity` 合法范围 [0,4]，超范围会被顶掉并退出码 2。日盘（决策 232 起画在 `shaders/lighting.frag` 的天空分支）没有这层早退：它只看 `scene.sun.enabled` 与 `r.atmosphere.enabled=1`（`LightingPass` 把 `cos(sunAngularRadius)` 写进 `atmo[0].w`，太阳关或大气关时写 1.0，不出盘），另外 `r.sun.flare=0` 只关镜头光晕、不关日盘。


### 4.8 「改了代码/着色器但画面完全没变」的三个常见原因

- **`LNK1168: 无法打开 Debug\TinyEngine.exe 进行写入`**：上一次的引擎进程还活着（截图忘了带 `--selftest`、或手动开过一次窗口），链接器写不进 exe，跑的还是旧二进制。`Get-Process TinyEngine,TinyEditor | Stop-Process -Force` 再编。
- **着色器编译失败仍留下旧 `.spv`**：`cmake --build` 打 `FAILED: shaders/present.frag.spv` 时，上一版 spv 原地不动。只 grep `error` 不看 `FAILED`，就会拿旧着色器截图，得出「改动没效果」的结论（本轮踩了两次）。另外 `present*.frag` 里**没有** `saturate()`（HLSL/Unity 习惯），要用 `clamp(x, 0.0, 1.0)`。
- **裸 PowerShell 里 `cmake --build` 报 `C1083 无法打开 stddef.h`**：`INCLUDE` 等 MSVC 环境变量没设。用 `cmd /c ""%VS%\VC\Auxiliary\Build\vcvars64.bat" && cmake --build build-ninja --config Debug"`。

### 4.10 调试图整帧单色（depth / normals / AO 都一样）——先确认几何进了 G-Buffer

`r.debug.view=2/3/5` 读的是 `PresentPass` 的 `worldPosTex` / `normalTex` / `aoTex`。整帧单色而且**画面里还正常画着云**，通常不是绑定坏了，而是这一帧确实没有几何写进 G-Buffer：云是全屏 raymarch、不走 G-Buffer，所以还在。

判据与查法：
- 把 `tools\scenes\probe\m136-b-sphere1000.scene.json` 之类探针的网格 `scale` 改回 1、相机放到 `(0,0,6)` 再拍一次 —— 法线视图立刻有几千种颜色，说明引擎与绑定都没问题，是场景拍不到东西（该探针只有一个 `scale=1000` 的球，相机在球内）。
- 想区分「没画东西」和「法线丢了」：把 `shaders/lighting.frag` 早退分支临时改成洋红（`outColor = vec4(1,0,1,1)`）。天空像素本来就该走这条路（`p9-showcase` 上占 46.2%，与法线视图全黑占比 46.21% 相等），只有**几何像素**变洋红才是真的丢法线。
- 见 tech-debt #37（已撤销的误诊记录）。

## 5. 排查顺序（推荐）

1. `--build-info` 确认二进制里到底编译进了什么；
2. `tools/DebugBundle.ps1` 拿一份全量证据；
3. 按 [debug/tools](../60-debug-profiling/tools.md) 补专项证据；
4. 改完跑 `tools/Validate.ps1`；
5. 涉及性能/画面时跑 `tools/Baseline.ps1 -Action Diff`。

### 4.11 体积类组件「权重恒为 1」——盒体矩阵带了 size 缩放

症状：`effects.fxVolume` 的权重读数与相机位置无关，永远 1（或永远 0）。

原因：`localMatrix()` 是 `T * R * S(size)`（归一化盒空间，FogVolume 的 raymarch 需要它）。
拿它算「相机在盒内的米制权重」，相机点会被压进 ±0.5 的归一化空间，`halfExtents - |local|` 恒为正。

修法：权重用只含位移+旋转的矩阵（`PostProcessVolumeComponent::placementMatrix()`），`halfExtents` 用米。
自查：把相机放到盒外 1 m，权重必须是 0；放到面内 0.25 m、软边 0.5 m，权重必须是 0.5。

### 4.12 改了一个实体的材质，同材质的其它实体一起变

材质在 `MaterialSystem` 里按名字缓存，`MaterialComponent::material` 直接指向那个共享对象；改它的字段就是改全局。
做法：走 `scene::ensureMaterialInstance(registry, entity, scene->getMaterialSystem(), *descriptors)` 拿到实例再改（编辑器侧的 `SetMaterialCommand` 已经这么做，见 `src/Editor/Commands.cpp`）。
自查：`MaterialComponent::hasInstance()` 为 `false` 时，你的改动一定落在共享材质上。

### 4.13 给 `lighting.frag` 的 set 1 加 binding，只在主光照路径补了

现象：启动即报 `VUID-VkGraphicsPipelineCreateInfo-layout-07988`（Object 0 是 SHADER_MODULE、Object 1 是 PIPELINE_LAYOUT，
看不出哪条管线），紧接着 `VUID-vkDestroyDevice-device-00378`「pipeline layout has not been destroyed」。

原因：`lighting.frag` 的 set 1 有两个消费者 —— `LightingPass::createSkyDescriptors()` 和
`ReflectionPass::createLightingSkyDescriptors()`（平面反射复用同一套光照着色器）。只改前者时，后者的布局少了新 binding。

处理：两处都要加 binding，并把 pool 的 `poolSizeCount`、`VkWriteDescriptorSet` 数组一起扩；
A21 那次是 2 → 3（binding 2 = SSGI 图，反射侧填占位视图，因为那边 `ssgiParams` 恒为 0）。

顺带：`LightingSystem.cpp` 的 `skyPush.size` 是**唯一**的 push 常量范围声明，改 `lighting.frag` 的 push 块大小要同时改
`LightingPass` 的 `SkyOcclusionPush`、`ReflectionPass` 的 `ReflectionLightingPush`，三处少一处就是渲染错位而不是报错。

### 4.13 独立 fullscreen Pass 读 G-Buffer 位置拿不到数据（A7 踩坑）

症状：新建一条 fullscreen Pass，layout(set = 0, binding = 2) uniform sampler2D texPosition +
	extureLod(texPosition, inUV, 0.0)，画面是全屏噪点。把同一段读取换成常量、换成 inUV 可视化都正常，
push constant 也正常（矩阵探针证明传进去的数据是对的）。

证据：左右半屏探针（左半屏输出 pc.inverseWorld[3]、右半屏输出 position * 0.01 + 0.5）——
左半屏单一颜色（push constant 正确），右半屏只有 308 个电平、值集中在 (206,205,169)~(212,205,194)，
即采样到的世界坐标近似常数，与真实几何不符。同一个 binding 在 lighting.frag、og_volume.frag、
ssr.frag 里都正常。

结论：根因未定位。规避方式：需要世界坐标的后效别单开 Pass，直接做进 lighting.frag
（它读 inPosition 可靠），数据用 set 1 的 UBO/采样器传 —— A7 贴花、A22 水下焦散、A23 NPR 都这么做。
给 set 1 加 binding 时 ReflectionPass 的自建布局必须同步补，否则报
VUID-VkGraphicsPipelineCreateInfo-layout-07988。

### 4.15 屏幕空间接触阴影（A9）：G-Buffer 重投影路线证伪 → 改走 SSAO 短半径核

**最终结论（2026-12-10）**：从着色点朝太阳做屏幕空间 march、再拿 `inPosition` 回采遮挡物的这条路，
在本仓库证伪；A9 改成在 `shaders/ssao.frag` 的 AO 核里**用很短的半径再跑一遍**（决策 193）。

**第一轮读数**（旧实现：`shaders/lighting.frag` 的 `SampleContactShadow()` + `shadowFilterParams.z/w` 传参）：

| 探针 | 读数 | 说明 |
|---|---|---|
| 参数检查后直接 `return 0.0` | 画面均值 `42.0 → 33.4`（−8.6，约 20%） | CVar → UBO → 着色器链路通 |
| `return vec3(contact)` 直接输出接触项 | 地面各行约 `240/255`（≈0.94） | 遮挡值几乎恒为 1 |
| 最终画面 on/off（radius 2.0 / strength 1.0） | 恒定 **112 px**（0.01%），bbox `754–804 × 1045–1079` | 效果存在但只在脚边几像素 |

**第二轮探针推翻了第一轮的「G-Buffer 覆盖不全」根因**（别被第一版结论误导）：

| 探针 | 读数 | 说明 |
|---|---|---|
| 覆盖率：`outColor = vec4(vec3(step(1.0, length(fragPosWorld))), 1.0)` | **44.77%**，逐 90 行 `0/0/0/0/0/0/37%/100%…` | 与法线视图非黑比例 44.77% **完全一致** → G-Buffer 对几何**没有洞**；上方 55% 是真天空 |
| 步数：文件级 `gContactSteps` 记 `i`，`outColor = vec4(vec3(gContactSteps/12.0),1.0)` | 几何区均值 **10.73/12**，只有 1459 px 早退 | march **跑满了 12 步**，不是「第一步就 break」 |
| 自反投影：`projectionView * fragPosWorld` 回采 `inPosition` | 地面行误差 0%；只有最上方 1–2 行 100% | 投影矩阵与 `inUV` 约定一致 |
| `uv.y = 1.0 - uv.y` | on/off **完全无变化**（max=0） | uv 不翻转 |

**真正的死因**：判据在「不漏」与「不误判」之间没有稳定解 —— 厚度上限放宽（`max(0.10, along*0.6)`）
会把远处背景当成遮挡，圆锥判据（`perp < max(0.03, along*z*0.12)`）又会漏掉真实接触点；
四次不同判据在同一场景给出的读数完全一致（p6-2m 上 on/off 恒为 0）。再加上它依赖 G-Buffer 像素级一致，
工程上不划算，于是按卡片原意改走 SSAO 核。

**最终实现**：`shaders/ssao.frag` 主体核跑完后，用 `ubo.contactParams.x`（默认 0.5 m）再跑一遍同一套拟合核，
`occlusion = mix(occlusion, min(occlusion, contactAO), contactParams.y)`（**与 SSAO 取 max**）。
短半径核的 `bias` 必须按半径等比缩（`bias * contactRadius/radius`，下限 0.002），否则整个效果被自适应 bias 吃掉。

**读数**（干净仪器 `tools/scenes/probe/a9-contact.scene.json`：a7-decal 去云、关天气、球压到 `y=0.2`；
`--set r.render.noTaa=true --set r.weather.enabled=0`，关闭状态两次运行 `|d|mean=0.0000`）：

| 半径 | 强度 | 全画面 \|d\|mean | dark>2 | 物体区 mean | 远处地面 mean | 天空 mean |
|---|---|---|---|---|---|---|
| 0.35 | 1.0 | 0.113 | 1.31% | +0.246 | +0.000 | +0.000 |
| **0.50（默认）** | **1.0（默认）** | **0.234** | **2.99%** | **+0.549** | **+0.000** | **+0.000** |
| 0.70 | 1.0 | 0.340 | 3.90% | +0.834 | +0.000 | +0.000 |
| 1.50 | 1.0 | 0.669 | 6.68% | +1.658 | +0.000 | +0.000 |

分区读数满足卡片判据：物体区（`400–1300 × 300–1020`）变暗，远处地面（`1400–1900 × 200–500`）
与天空（`y<120`）逐像素不变（mean `0.000`、max `0`）。

**仪器校准（以后测微弱效果都用它）**：

- 干净仪器一：`build-ninja\golden-assets\p6-2m.scene.json` + `--set r.render.noSsao=true --set r.render.noTaa=true`
  → 两次运行逐像素相同（`|d|mean=0.0000`、`max=0`）。
- 干净仪器二：本次新增的 `tools/scenes/probe/a9-contact.scene.json`（同样逐像素 0 噪声，且带贴地物体）。
- `a7-decal` 原始版本每次运行 `|d|mean≈4.3`、`|d|>2` 占 14.7%（云/粒子/天气在推进），
  必须先在这些场景里关掉云与天气才能拿来量化。
- 读 AO 只能用 `--set r.debug.view=5`（`present.frag` 里 `pow(ao, 6.0)`）；`view=2` 是「不色调映射的 lit 画面」；
  AO 是单通道 R8，彩色探针天生不可读。
- **探针残留会让 `.spv` 变成探针版**：改完 `.frag` 必须确认 `build-ninja/shaders/*.spv` 时间戳刷新
  （把源文件 `LastWriteTime` 往后拨再编），否则金标会对着探针画面报 `mean 82.99 > 1.0` 这种假警报。

**两条已经踩过的坑**：不能把接触阴影并进 `shadow` 再走 `mix(1.0, shadow, 阴影强度)`（强度为 0 时那步恒为 1，
效果整个消失）；只压太阳项也等于没做（接触区本来就在级联阴影里，太阳项早就是 0）。

### 4.16 GTAO（A16）：两个把读数带偏的坑

**坑 1：`else` 后面跟了 `for`，归一化行落在分支外。**
GTAO 分支写成 `if (gtao) { occlusion = mix(1.0, ao, strength); } else for (...) {...}`，
而旧核的归一化 `occlusion = 1.0 - occlusion / kernelSize;` 在循环之后 —— 它**不属于 else**，
于是 GTAO 的输出被再除一次核大小。症状极具迷惑性：`r.gtao.strength` 从 0.2 调到 1.0，AO 均值只动 3.8 灰阶
（本该动几十），看起来像"参数没传进去"。修法是把整个旧核（循环 + 归一化）包进 `else { ... }`。
教训：C 系语言里 `else` 只吃一条语句，`for` 后面那行不在里面。

**坑 2：AO 图是 `R8_UNORM`，探针只能读红通道。**
参数探针写成 `outFragColor = vec4(w, z, x/16, 1)` 再读图，会得到 `R=G=B` 且三通道同值 ——
因为 G/B 被格式丢掉了，调试视图把 `.r` 复制到三通道。第一反应是"UBO 偏移错了"，其实是过滤器。
二值化探针（`vec4(step(0.5, w), ...)`）同样只能看 `.r`，一次只能验一个量。
最终改用 C++ 侧临时打印（`frameNumber < 2` 时输出 `gtaoParams` 与 `sizeof(SSAOUbo)` / `ssaoReflect::kUboBlockSize`）
才一次定位：值都对（on=1 dirs=6 steps=6 strength=0.5 sizeof=1200 reflected=1200），问题在着色器作用域。

**读数基线**（`a7-decal`，TAA 关，两次同配置 `|d|mean=0`）：AO 均值 202.73（GTAO，strength 0.7）vs 202.96（旧核）；
照明图相对对差 5.53%；`p9`/`p6`/`p5`/`p8` 共 17 个金标因默认开而重切基线（见决策 194）。


### 4.17 自检写 `%TEMP%` 报 `Permission denied`，而同目录 PowerShell 写得进去

现象：`std::ofstream` 打开 `C:\Users\<user>\AppData\Local\Temp\<子目录>\file.json` 失败，`errno = 13`；
`std::filesystem::exists(parent) = true`、`create_directories` 也没报错；用 PowerShell 在同一个目录
`Set-Content` 却成功（B6 相机书签自检踩到）。

排查顺序：

1. 先把 `errno` 和 `exists / parent` 打出来。只报一句「cannot write」会把「目录没建」「权限被拒」混成同一条，
   两次实验都白跑。
2. 换个目录试一次（`cwd/.tmp/...`）。能写 = 这台机器的临时目录对本进程不友好（安全软件 / 受控文件夹访问），
   不是代码 bug。
3. 自检的临时目录就地放在 workspace 的 `.tmp/` 下：能跑、能翻，也不会因为被拦就整条自检挂掉。

### 4.18 PowerShell 变量名大小写不敏感：`[int]$Frames` 参数被局部 `$frames` 覆盖

写 `tools/StatsPlotCheck.ps1` 时踩到的坑，表象极其误导：

```
[stats-plot] run: ...
Cannot convert the "System.Object[]" value of type "System.Object[]" to type "System.Int32".
MetadataError: (:) [_marks2.ps1], ArgumentTransformationMetadataException
```

行号指向第 1 行、位置 `char: 487`、报的是 `NativeCommandError`，看起来像调用方拼参数拼错了。实际原因是脚本里同时有：

```powershell
param([int]$Frames = 220, ...)                                   # 强类型参数
$frames = @($timing | ForEach-Object { [int]$_.frame } | Sort-Object -Unique)   # 同名局部
```

**PowerShell 的变量名大小写不敏感**，`$frames` 就是 `$Frames`，于是把 `Object[]` 赋给了一个 `[int]` 变量 —— 失败发生在**参数绑定/赋值阶段**，所以脚本在失败前一行输出都打不出来（我为了定位插了一堆 `Write-Host 'M-Ex'` 标记，结果只有第一个标记出现，看上去像「某一行之后的全丢了」）。

修法：局部变量改名（`$frameNumbers`）。同类风险：`$Passes` / `$passes`、`$Scene` / `$scene`、`$OutDir` / `$outDir` —— 本仓库的脚本都靠「参数大写、局部小写」区分，这在 PowerShell 里只是**约定，不是不同变量**。所以凡是和参数语义相近的局部，命名要真的不同（`$scenePath` 而不是 `$scene`）。

**顺带记两条本机事实**：
1. `& .\tools\xxx.ps1` 直接点跑会静默失败（退出码 1、无输出，执行策略拦截）；一律用 `powershell -NoProfile -ExecutionPolicy Bypass -File tools\xxx.ps1`。
2. 用 here-string + `[IO.File]::WriteAllText` 一条命令写超过约 7 KB 会静默失败（写不进去，也不报错，下一次运行看到的是旧文件）—— 生成大脚本要拆成多条命令。

### 4.19 地形笔刷（B17）：差分收集的三个坑

**现象一：画完等于没画。** `[Editor] selfTestWithScene FAIL: B17 stroke 4 produced no command` —— 前四种笔刷都有记录，只有 Paint 没有。

原因：`collectPaintDelta` 被嵌在 `collectSculptDelta` 的 `if` 里面。Paint 不改高度，`collectSculptDelta` 返回 false，于是 paint 差分一条都不收。修法：两份差分各自收集，互不嵌套。

**现象二：`heightfield paint count mismatch`。** 第一次落笔时 `before` 的 `paint` 是空的（从来没画过），而校验要求 `paint.size() == width * height`，直接返回 false。修法：把空 `paint` 等价成「全 0」——空的时候按 0 参与逐格比较，`after` 也为空就直接返回「无差分」。

**现象三：`terrain redo did not reuse snapshots`。** 加了 B17 自检之后，原本通过的 `CreateTerrainCommand` 撤销/重做断言挂了：它要求重做后模型指针与 `revision` 原样复用，而在同一块地形上做任何雕刻/上色都会重建模型、顶 `revision`，把这条断言撞坏。

修法不是在断言上打补丁，而是让 B17 自检用**自己的地形**：`scene.createTerrainEntity(config, "B17 brush terrain", (0, 0, -200))`，跑完 5 笔 + 全撤全重做，再 `destroyEntity` 收掉，别把多出来的实体/网格留给后面的计数断言。

**顺带一条**：`smoothstep` 让 Smooth 在中段比 Linear 更"鼓"（归一化距离 0.25 即 `t = 0.75` 时 Smooth = 0.84 > Linear = 0.75），所以 falloff 的单调断言要写 `Constant > Smooth > Linear > Sharp`，按直觉写 `Linear > Smooth` 会自己绊自己。

### 4.20 金标探针场景（TD-41）：`--camera` 是弧度，`Frame` 决定自动曝光

**现象一：新金标拍出来是一整张纯色（mean 116.67，全帧方差为 0），而 `-Update`/`-Diff` 两次都"通过"。** 相机参数写成了 `0,120,-900,-3.4,0` —— 想表达"下俯 3.4 度"，但 `--camera` 的 pitch/yaw 是**弧度**，`-3.4` rad 约等于 -195°，机位直接转到背后仰视天空，画面里只有大气，与地形无关。因为两次拍的都是同一张天空，diff 自然是 0.000、PASS —— 纯色金标是"永远不会失败"的假靶子。修法：`-0.06`（= -3.4°）。判据：金标 baseline 必须肉眼看过，且 AN 帧内要有可辨识结构（本次为低角度日盘 + 远山剪影）。

**现象二：同一套参数，手工 `TinyEngine.exe --selftest 40 --screenshot-frame 30` 拍出来 mean 81，金标却 mean 236 且 53% 像素削顶。** 差别在帧号：`Golden.ps1` 的 `Frame` 决定 `--screenshot-frame`，而自动曝光按帧累积收敛（`r.exposure.smooth`），行 25 帧时曝光还没压下来。金标里要么钉死 `Frame`，要么用 `r.exposure.bias` 把亮度按比例压下去（本次 `bias = 0.1`，削顶像素从 53% 降到 0.18%）。

**顺带两条**：①`-Only` 只认**完整**用例名，传 `p7`（前缀）会得到 `cases=0` 却仍然 `RESULT: PASS`，别被它骗；②`Golden.ps1` 的用例数组末尾元素**不能带逗号**（`@(..., }, )` 是 PowerShell 语法错），插入新用例时先给前一条补逗号、让新条目收尾。

### 4.21 太阳高度角低时云挡不住太阳（神光不衰减；日盘自决策 232 起不乘云影）

症状：云层明明在相机和太阳之间，`r.godray.intensity` 调得再高，日盘和光柱的亮度与关闭
`r.cloud.shadow.occlusion` 时逐像素相同。

原因在"覆盖范围"而不是"开关"：`shaders/godray.frag` 判断太阳是否被遮，
用的是"相机 → 太阳方向射线与云层中线平面的交点"处的云影覆盖度。交点距离 = 云层中线高度差 ÷ tan(太阳仰角)。
云层中线在头顶 650 m 时，仰角 12° → 2.7 km、3° → 12 km、1° → 37 km。云影图的覆盖边长由
`cloudShadowWorldSize`（`src/Core/FrameInfo.h`，默认 8192 m，半边长 4096 m）决定，越界就当成没云。
（决策 232 起 `shaders/sunflare.frag` 改读 `hdrScene` 撒散景、不再乘云影；日盘画在 `lighting.frag` 的天空分支，也不吃云影 —— 云片是按 alpha 叠在 HDR 上直接盖住日盘的。）

排查顺序：

1. 算交点距离：`horiz = (cloudBaseHeight + cloudThickness * 0.5 - cameraY) / tan(仰角)`，看它是否超过
   `cloudShadowWorldSize / 2`；
2. 确认运行时真的不是旧值：`config/engine.json` 里旧的 `engineSettings.clouds.shadowWorldSize`
   会覆盖结构体默认（决策 209）——删掉该键，或改成 8192；
3. `r.cloud.shadow.occlusion=true` 且 `r.cloud.shadow.strength` 足够大：默认 0.75 时 drop 约 22–27%，
   要到"≥30%"需要 1.0；
4. 探针场景 `tools/scenes/probe/p7-cloud-sun-occlusion.scene.json` + 金标 `p7-cloud-sun-occlusion`
   已经把这个射程钉死，改小覆盖边长会直接 `FAIL`。

## 4.22 统计面板的 draws / triangles 一直是 0（编辑器里）

症状：`--editor --scene tools/scenes/showcase/showcase.scene.json --selftest 60` 跑完，右侧
Stats 面板显示 `objects 2 | draws 0 | triangles 0`，但引擎侧 `--selftest` 打的是
`draw calls 11 | triangles 199772`；视口中央还挂着「场景是空的」提示卡。

两个独立原因，任一都会造成这个现象：

1. 面板读的是 `scene->getTelemetry()`（本帧正在累加的 `currentTelemetry`）。编辑器里 UI 先画、
   录制后跑，所以永远读到空表。看 `Scene::beginFrameTelemetry()`：它把上一帧搬进
   `displayTelemetry` 再清空 `currentTelemetry`。修法是发 `displayTelemetry`。
2. `EditorLayer::selfTestWithScene()` 结尾 `newScene(false)` 把场景清了。用 `--scene` 起编辑器
   自检时，场景在跑帧之前就已经被清空 —— 面板读到的 0 是「真的空场景」。修法：自检之后重载
   `--scene`。

怎么快速区分：看 `[SelfTest] telemetry:` 那行。它读 `currentTelemetry`，如果它也是 0，就是
原因 2（场景真没了）；如果它有数、面板是 0，就是原因 1（读数来源错）。

### 4.22 线框档下满屏都是线，只有云一整片实体

**现象**：`--set r.render.wireframeView=true` 后场景几何、地形、球体都变成线框，但天空下半截仍是一片实心云。

**原因**：线框档只把铁路管线的 `polygonMode` 换成 `VK_POLYGON_MODE_LINE`，而云是一个盖满屏幕的三角形，里面跑的是逐像素 raymarch，多边形模式对它没意义（只会把那一个大三角形的三条边画出来）。

**修法**：`src/Render/CloudPass.cpp` 的 `addToGraph` 开头在 `r.render.wireframeView` 为真时 `active = false; return;`，直接不建这个 pass；云影 `CloudShadowPass` 不受影响（它落在地表上，是干预渲染的）。金标 `tools/golden/p9/p9-view-wireframe.png` 需重录（决策 219）。

**判据**：线框档截图与同参数 `--set r.cloud.enabled=0` 的图差异应该是噪声级（实测 `mean=0.0227 over8=0.007%`）；与旧金标的差异则应该集中在云区域（实测 `mean|d|=10.5818 over8=10.829%`）。

**附带坑**：把 meshlet 管线创建从 `init()` 摘出时，`PackedVertex` 如果还在函数体内定义会报 `C2065`；头文件引 CVar 必须写 `#include "Core/CVar.h"`（`"CVar.h"` 报 `C1083`）。

### 4.23 水下「折射开着但画面不动」，以及 `Golden.ps1` 在 PowerShell 5.1 下的编码地雷

**现象一**：`r.water.refract=1` 与 `0` 的截图逐像素相同（`mean=0.0000 max=0`），即使相机在水面下、抬头看天。
**原因**：折射分支要求 `P.y > waterLevel`，而 `worldPosTex` 在天空/透明物体像素上是 0（`P` = 世界原点、`rd.y < 0`）。**先量后改**：在 present 里临时把输出覆盖成 `vec3(P.y > level, P.y/200, dot(P,P) < 1e-8)`，实测整幅 2073600 像素恒为 `[0,0,255]`（= P 为 0），才确定要修的是「给天空像素补远处 worldPos」而不是 Snell 算术。
**修法**：`ApplyUnderwater` 里对 `dot(P, P) < 1e-8` 用 `inverse(ubo.projectionView)` 还原视线、取 `ndc z = 1` 的远点乘 10000（决策 220）。

**现象二**：改完 `tools/Golden.ps1` 后 `-ListCases` 报 `Missing closing ')' in subexpression` / `Missing closing '}'`，错误行号指向 `$cases = @{ ... }` 之后（158 行以后），和改的那两行八竿子打不着。
**原因**：本机是 Windows PowerShell 5.1（没有 pwsh）。它读**无 BOM 的 UTF-8** 脚本时按 ANSI（GBK）解码，中文注释末尾的字节会把换行吞掉、把下一行并进注释，于是括号配平崩掉 —— 这个文件在 HEAD 上就有 8 个解析错误（`[System.Management.Automation.Language.Parser]::ParseFile` 可查），只是夹在中文注释里的语法字符没被吃掉时才侥幸能跑。
**修法**：`tools/RepoGuards.ps1` 的 BOM drift 规则**禁止**对已跟踪文件增删 BOM（`[guards] FAIL BOM drift tools/Golden.ps1 (head=False now=True)`，会直接拦下提交），所以**不能**提交 BOM；本机（PowerShell 5.1 + GBK 代码页）要跑金标时，复制一份带 UTF-8 BOM 的临时副本（放 `tools\` 下让 `$PSScriptRoot` 指向同一 repoRoot）、跑完删掉，或者换 pwsh 7 / 把系统代码页切到 UTF-8。**不要**改成 UTF-16LE —— git 会把它当二进制（diff 显示 `Bin`、体积翻倍）。
**附带**：`-Only` 是**精确名字列表**（逗号分隔，不支持通配）；`-Update` / `-Diff` 都要带 `-BuildDir build-ninja -Config Release`，因为缺省 `-BuildDir build` 那套 exe 不存在。
