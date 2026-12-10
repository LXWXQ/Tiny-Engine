---
id: build/troubleshooting
title: 构建与运行故障排查
type: build
scope: 空（症状 -> 原因 -> 修法）
read-when: 构建失败、启动失败、或回归莫名失败时
size: ~164 行
updated: 2026-12-09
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

### 3.3 `[Config] config selfTest FAIL: cannot create temp directory`

- **原因**：进程无法写入 `%TEMP%`（受限沙箱 / 权限）。
- **修法**：把 `TEMP` 与 `TMP` 指到可写目录再跑 `--config-test`。

### 3.4 窗口起来但黑屏 / 花屏

按顺序查：

1. `--validation-features sync` 有没有 hazard；
2. `--validation-jsonl out.jsonl` 看验证层具体报什么；
3. 确认 `Resources/` 里的模型与 HDR 存在且路径对（`AssetPaths.h` 是 configure 时写死的）；
4. RenderDoc 抓帧看绑定与附件（见 [tools](../60-debug-profiling/tools.md)）。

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

### 4.7 神光/日盘「开着但画面没有任何变化」——先确认太阳在画内

`GodRayPass::addToGraph` 有三道早退（`src/Render/GodRayPass.cpp:169-232`）：`r.render.noGodRays` 或 intensity ≤ 0、`inFront < 0.5`（太阳在相机背后）、**`sunUV ∉ [0,1]`（太阳出画）**。太阳出画时连 `[GodRay] first draw | ... sunUV=(..) inFront=1` 这行日志都不打，很容易被误判成「着色器没生效」。用 `--sun-demo` 起一个保证太阳入画的场景再调；`r.godray.intensity` 合法范围 [0,4]，超范围会被顶掉并退出码 2。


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

### 4.15 屏幕空间接触阴影（A9）「开了等于没开」——负结果记录

**现象**：`r.contact.enabled=true`、`r.contact.radius=2.0`、`r.contact.strength=1.0`，
在 `tools/scenes/showcase/a7-decal.scene.json`（相机 `0,8,-6,0,-25`）上与关闭状态对比，
最终画面只有 **112 个像素**差超过 8（0.01%），bbox 固定在画面最底边
`754–804 × 1045–1079`。换言之：效果存在，但只有脚边几个像素能看见。

**三个探针的读数**（探针都加在 `shaders/lighting.frag` 的 `SampleContactShadow()` 里）：

| 探针 | 读数 | 说明 |
|---|---|---|
| 参数检查之后直接 `return 0.0` | 画面均值 `42.0 → 33.4`（−8.6，约 20%） | CVar → `shadowFilterParams.z/w` → 着色器的链路是通的，`rayLength/strength` 都非零 |
| `return vec3(contact)` 直接输出接触项 | 地面各行约 `240/255`（≈0.94） | 遮挡值几乎恒为 1，即 march 基本不命中 |
| 最终画面 on/off | 恒定 112 px | 与上一条一致 |

**判据换过四种，读数完全一致**（这是最关键的线索）：

1. 「采样点到光线的垂直距离 < max(0.01, stepLen*1.25)」→ a7-decal 仅 276 px；
2. 放宽到 `perp < 1.5` → p6-2m 上 `darkened>8` 也只有 7.21%，且与噪声同量级；
3. 改成「采样点与光线点谁更靠近相机 + 同法线跳过 + 厚度上限」（当前实现）；
4. 把空像素的 `break` 改成 `continue`、把光线方向改成正对相机（必然自遮挡）。

四种都吐同样的 112 px ⇒ 循环**第一步就 `break`** 了，判据本身根本没机会生效。

**根因**：G-Buffer 覆盖不全。同一场景的 `--set r.debug.view=3`（法线视图）
只有 **44.8% 非黑**，上方 55% 是天空，而天空的 `inPosition` 按引擎约定写 **0**
（见 `shaders/ssao.frag` 里「长度为 0 是本引擎约定的非几何标记」）。
相机俯视 −25° 时，地面点朝太阳的射线投影只需几步就进入天空区 → `break`。
低太阳 + 大面积天空 + 半覆盖 G-Buffer 这个组合下，屏幕空间里确实没有可采样的遮挡物。

**仪器校准（顺手记下来，以后测微弱效果都用它）**：

- `build-ninja\golden-assets\p6-2m.scene.json` + `--set r.render.noSsao=true --set r.render.noTaa=true`
  → 同一配置运行两次**逐像素完全相同**（`|d|mean=0.0000`、`max=0`，画面均值 147.7）。
  这是本仓库目前唯一的干净仪器。
- `a7-decal` 这类展示场景每次都有云/粒子/天气的时间推进，两次运行 `|d|mean≈4.3`、`|d|>2` 占 14.7%，
  任何亚像素级效果都会被淹没；加 `--set r.render.noTaa=true` 不会让它变干净。
- 想读 SSAO 的遮蔽值只能用 `--set r.debug.view=5`（`present.frag` 里 `pow(ao, 6.0)` 放大后的 AO 视图）；
  `r.debug.view=2` 是「不做色调映射的 lit 画面」，不是 AO。AO 视图是单通道 R8，
  往 `vec4(r,g,b,1)` 里写彩色探针只有 R 生效 —— 彩色探针天生不可读。

**结论与去向**：A9 保持屏幕空间路线（用户 2026-12-10 决定），代码留在树里、CVar 默认关，
状态记为「进行中（未达验收）」。要达标有两条路，任选其一：

1. 补 G-Buffer 覆盖（让天空/非几何像素也带可用的世界坐标或深度），屏幕空间 march 才有东西可采；
2. 改走卡片原本写的「SSAO 核内短距离」，并把结果乘到**整条辐照度**上。

**两条已经踩过的坑**（写在 `CalcDirectionalLight` 的注释里）：

- 不能把接触阴影并进 `shadow` 再走 `mix(1.0, shadow, 阴影强度)` —— 阴影强度为 0 时那一步恒等于 1，
  接触阴影会跟着被丢掉，表现为「完全没效果」；
- 只压太阳项也看不见 —— 接触区本来就落在级联阴影里，太阳项早就是 0 了，再乘一次没有任何变化
  （实测「太阳项已被遮挡」的像素占 10%，但最终画面 on/off 只差 112 px）。
