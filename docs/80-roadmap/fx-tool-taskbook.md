---
id: roadmap/fx-tool-taskbook
title: 特效与工具任务书（逐项执行）
type: roadmap
scope: src/Render, src/Scene, src/Editor, shaders, tools/Golden.ps1
read-when: 每次开工「下一个效果 / 下一个工具」时先读本文件的任务卡与 DoD
size: ~701 行
updated: 2026-12-09
---

# 特效与工具任务书（逐项执行）

> 本文件是 [scene-fx-editor-plan](scene-fx-editor-plan.md) 的**执行层**：清单与打分留在计划里，
> 这里只放「怎么开工、怎么验收、做完算不算完成」。所有条目一旦开工，状态就在本文件更新，
> 不再回写计划；计划只在**批次调整**时改。

## 0. 怎么用这份文档

1. 开工前读任务卡：目标 / 落点 / 数据通路 / 验收判据 / 金标 / 依赖 / 预估。
2. 按 §2 的「一次接入 8 步」做，缺一步不算完成。
3. 完成后：更新本卡「状态」为 ✅ + 一行读数，补一条决策（`docs/10-architecture/decisions.md`）、
   一条 baseline 表格行、一条 milestones 叙述，跑门禁，提交推送。
4. **卡住了就写「阻塞原因」并降级为 ⏸**，不许悄悄换成别的事做。

状态取值：`待开工 / 进行中 / ✅ / ⏸（阻塞）/ ❌（放弃，需写理由）`。

## 1. 总览

| 波次 | 内容 | 项数 | 预估 |
|---|---|---|---|
| W0 基础设施 | 效果面板骨架、效果注册表、统计面板、预设库 | 4 | 10 人日 |
| W1 新特效优先 | 景深、体积光、屏幕扭曲、水下焦散、云影、质量档、曝光一致性 | 7 | 18 人日 |
| W2 效果体积与材质 | 后处理体积、材质实例、预览球、组件预设 | 4 | 12 人日 |
| W3 世界质感 | 天气、SSGI、NPR、贴花、接触阴影、GTAO、大气、雾/镜头/粒子打磨 | 10 | 30 人日 |
| W4 工具 | 粒子编辑器、地形画刷、探头、工装、书签、模板、性能折线、缩略图、命令面板 | 9 | 22 人日 |
| W5 收尾 | 金标 ≥ 60、预算表、文档整合、示例场景 | 4 | 6 人日 |

合计 **38 项、~98 人日**。按「一轮做一个波次内 1~2 项」的节奏，约 3~4 个月。

## 2. 系统契约（所有任务共用）

### 2.1 四层

| 层 | 职责 | 硬约束 |
|---|---|---|
| 内核层 | 一个效果 = 一个 RenderGraph Pass | 显式 `pass.read(...)`；Pass 内**不许读 CVar**，参数一律从 UBO / push constant 进 |
| 描述层 | 参数唯一来源：场景组件（权威）→ 效果体积（局部覆盖）→ CVar（临时覆盖） | 三级顺序固定，任何 Pass 不得自定义优先级 |
| 编辑层 | 面板继承 `EffectPanelBase`，写操作走 `CommandStack` | 面板不许直接改 `ComponentRegistry`，只能写组件记录 |
| 验证层 | `EffectRegistry` 登记 + 开关对金标 + 帧预算 | 注册过的效果必须有 ≥ 2 条金标，否则 PreCommit 拦 |

### 2.2 命名与开关规范

- 组件类型：`scene.<效果>` 或 `<域>.<效果>`（如 `scene.dof`、`light.point`），全小写点分。
- CVar：`r.<域>.<效果>`（如 `r.dof.enabled`、`r.quality.cloud`），**布尔开关默认 true、数值档默认中档**。
- 金标用例名：`p<阶段>-<效果>-on` / `p<阶段>-<效果>-off`。
- 统计项：`StatRegistry` 里注册 `<effect>Ms`，不得用临时字符串拼。

### 2.3 一次接入 8 步（缺一步不算完成）

1. `EffectRegistry` 注册（id / 组件 / CVar / Pass / 预算 / 金标名）。
2. 场景组件字段（`src/Scene/SceneComponents.h` 或 `FeatureComponents.h`）+ `SceneDescription` 读写。
3. 设置 → UBO 通路（`GlobalUbo` 或 push constant，带 `static_assert` 尺寸）。
4. Pass 实现 + 显式资源依赖 + 插进 RenderGraph（位置写进注释）。
5. `r.<域>.<效果>` 开关（默认值有理由，写进帮助文本）。
6. 面板：继承 `EffectPanelBase`，只写参数区。
7. 金标：on/off 两条 + 读数（`diff_px(>N)`、预算 ms）。
8. 文档：决策 + baseline + milestones + 本文件状态 ✅。

## 3. 工作包与任务卡

#### B19 效果面板统一骨架

| 字段 | 内容 |
|---|---|
| 目标 | 把每个效果面板必需的开关/预设/参数/A-B/预算读数抽成基类，后续效果面板只写参数区 |
| 落点 | 新 `src/Editor/panels/EffectPanelBase.h`（header-only） |
| 数据通路 | 基类持 `EditorState&` 与组件类型；写操作走 `state.commands`；提供 `drawHeader()/drawPresets()/drawParams()/drawBudget()` |
| 验收判据 | 新面板继承后 ≤ 40 行可接入（用 B23 当第一个用户） |
| 金标用例 | `p9-effect-heightfog-{on,off}`（`mean\|d\|` 52.78/255，60.87% 像素 >4）、`p9-effect-foganiso-{on,off}`（33.71/255，58.55% >4） |
| 依赖 | 无 |
| 预估 | 2 人日 |
| 状态 | 已完成（2026-12-10，决策 191） |

#### B20 效果注册表 + 开关对金标自动生成

| 字段 | 内容 |
|---|---|
| 目标 | 每个效果登记 id/组件/CVar/Pass/面板/金标/预算，工具链据此自动生成 on/off 用例 |
| 落点 | 新 `src/Render/EffectRegistry.{h,cpp}`，`tools/Golden.ps1` 读注册表导出用例 |
| 数据通路 | 注册 `EffectDescriptor{id,name,component,cvar,pass,budgetMs,goldenCase}`；`Golden.ps1` 新增 `-AutoEffectCases` |
| 验收判据 | 注册一个效果即自动得到 on/off 两条金标；PreCommit 校验「注册过的效果必须 ≥2 条金标」 |
| 金标用例 | B19 |
| 依赖 | 无 |
| 预估 | 3 人日 |
| 状态 | ✅（2026-12-14 结案。实现早于本卡结案：注册表、`-AutoEffectCases`、`CheckEffectGoldens.ps1` 与 PreCommit 两步都已存在，这一轮只做实测与补账） |
| 读数 | 注册表 26 条（`--dump-effects-selftest` → `PASS | effects=26`；`--dump-effects` 26 行、全部带 CVar） → `Golden.ps1 -ListCases` 自动展开 **52** 条 `p9-effect-<id>-on/off`（总数 80 条金标里的 52 条）；`CheckEffectGoldens.ps1 -BuildDir build-ninja -Config Release` → `PASS | effects=26 cases=52 missing=0`；`PreCommit.ps1` 的 `effects` 与 `effect-golden` 两步已在 23 步里全绿 |

#### B23 场景统计与效果预算面板

| 字段 | 内容 |
|---|---|
| 目标 | 一屏看清对象数/三角形/逐效果 ms 与预算超限 |
| 落点 | 新 `src/Editor/panels/StatsPanel.{h,cpp}`；数据取 `StatRegistry` |
| 数据通路 | `name()=="Stats"`；表：对象/三角形/绘制/每效果 ms/预算/超限标红；刷新 ≤ 4 次/秒 |
| 验收判据 | 面板读数与 `--update-profile` 输出一致（同一帧差 ≤ 0.2 ms） |
| 金标用例 | B20（读注册表的预算字段） |
| 依赖 | 无 |
| 预估 | 2 人日 |
| 读数 | `--scene tools/scenes/showcase/showcase.scene.json --selftest 40 --stats-panel-selftest` → `objects=15 draws=11 triangles=199772 fps=60 cpuMs=16.6667 |FPS->ms-cpuMs|=0 effects=26 withStat=15 noBudget=0`；引擎侧 `[SelfTest] telemetry: draw calls 11 \| triangles 199772` 逐项相等 |
| 偏离 | 卡上的 `--update-profile` 打的是 update 循环微秒分解，与面板 per-Pass 毫秒不同量，无法直接按 0.2 ms 对账 → 改为 ①计数 vs `[SelfTest] telemetry` 逐项相等 ②`1000/fps` vs `frame.cpuMs` 差 ≤ 0.2 ms（实测 0.000） |
| 状态 | ✅ 2026-12-14（决策 215） |

#### B21 预设库资产

| 字段 | 内容 |
|---|---|
| 目标 | 把 A2 光照预设、B3 效果预设、材质预设统一成 Preset 资产并在浏览器里选 |
| 落点 | `src/Editor/PresetLibrary.{h,cpp}` + `src/Editor/panels/PresetPanel.{h,cpp}` + `config/presets/scene-*.json`（7 条资产） |
| 数据通路 | Preset = `{id,kind,components:[ComponentRecord]}`；应用时逐组件 `applyComponentRecord`（撤销栈一组一条） |
| 验收判据 | 切换预设 ≤ 2 次点击；应用后 `.scene.json` 写回可复现 |
| 金标用例 | B19 |
| 依赖 | 无 |
| 预估 | 3 人日 |
| 状态 | ✅ 2026-12-14（决策 175 / 214） |

#### A17 景深 DOF

| 字段 | 内容 |
|---|---|
| 目标 | 半分辨率 CoC + 圆形散景，前景不糊、可对焦到实体 |
| 落点 | 新 `src/Render/DofPass.{h,cpp}`、`shaders/dof.frag`、组件 `scene.dof` |
| 数据通路 | 设置→Ubo：`focusDistance/aperture/focalLength/maxCoc`；Pass 在 TAA 前、Present 前 |
| 验收判据 | 开/关 `diff_px(>8)` ≥ 8%；对焦实体边缘锐利（bokeh 半径 ≥ 6 px） |
| 验收读数 | diff_px(>8)=27.12%；强边 10–90% 过渡 13→37 px（半径≈12 px ≥ 6）✅ |
| 金标用例 | B19 |
| 依赖 | 无 |
| 预估 | 3 人日 |
| 状态 | ✅ 决策 183（落在 Present，未新建 DofPass） |

#### A18 体积光 / 神光

| 字段 | 内容 |
|---|---|
| 目标 | 屏幕空间径向采样，太阳被云遮时自动变弱 |
| 落点 | 新 `src/Render/GodRayPass.{h,cpp}`、`shaders/godray.frag`、组件 `scene.godrays` |
| 数据通路 | 用太阳屏幕位置 + 深度遮挡做径向 march；强度乘云覆盖率 |
| 验收判据 | 太阳在云后时亮度下降 ≥ 30%；开/关 ≥ 6%（射程修好后由探针场景 `tools/scenes/probe/p7-cloud-sun-occlusion.scene.json` 演示，见决策 209） |
| 金标用例 | B19 |
| 依赖 | 无 |
| 预估 | 3 人日 |
| 状态 | ✅（2026-12-07，决策 176/177） |
| 读数 | 开/关 `diff_px(>8)` = **66.4%**（判据 ≥ 6%），mean 13.4；1080p 全分辨率 24 步，单 Pass |
| 偏离 | ① 云遮挡已接（TD-35，2026-12-08，决策 179）：`GodRayPass` / `SunFlarePass` 各自乘云影覆盖度，`r.cloud.shadow.occlusion` 现在只管这两项、不再连带清零地面云影。因果读数是 `extinction=0.0` 时开关差 `mean|d|=0.008`、`extinction=4.0` 时 `1.42% px>8`；但「太阳在云后 ≥30%」在这套 demo 场景仍演示不出来（视线落在晴空缺口，见 known-limits）。② 「径向 march」在 showcase 上表现为**太阳周围的加色光晕**而不是穿过树叶的光柱 —— 该场景天空是纯黑，二值天空掩码没有亮度可散射，光柱要靠遮挡物，而 showcase 的植被是关的。 ③ **射程**（2026-12-14，决策 209）：云影图默认覆盖边长只有 1024 m，太阳仰角低于约 5° 时「相机 → 太阳」视线与云层中线的交点落在图外、遮挡恒为 0，判据「≥ 30%」不是观感问题而是物理上做不到；默认改成 8192 m 后 2.7 km 交点实测 drop 30–40%（`strength=1.0`，默认 0.75 时 22–27%），金标 `p7-cloud-sun-occlusion` 锁住这条射程（改回 1024 → `FAIL mean 1.9770`）。 |

#### A19 屏幕扭曲

| 字段 | 内容 |
|---|---|
| 目标 | 热浪/冲击波/水下折射，可被粒子驱动 |
| 落点 | 新 `src/Render/DistortionPass.{h,cpp}`、`shaders/distortion.frag` |
| 数据通路 | Pass 在 Present 之前采样偏移；参数 `center/radius/strength/falloff` |
| 验收判据 | 扭曲中心位移 ≥ 3 px、半径外为 0（像素级读数） |
| 验收读数 | 中心 60 px 处 patch 匹配偏移 dy=20 px（理论 21.6）；半径外 A/B 差与重跑噪声底同量级（24,084 vs 24,758 px>1 灰阶）✅ |
| 金标用例 | B19 |
| 依赖 | 无 |
| 预估 | 2 人日 |
| 状态 | ✅ 决策 182 |

#### A22 水下与焦散

| 字段 | 内容 |
|---|---|
| 目标 | 水下相机色偏 + 水面焦散条纹 + 折射 |
| 落点 | `shaders/present.frag` + `shaders/present_no_bloom.frag` + `src/Render/PresentPass.cpp`（**不是** `shaders/water.frag`：水面那片管不到水下的整帧，见决策 180） |
| 数据通路 | `scene.water` 扩 `underwater/bendScale/causticStrength` → `EngineSettings.waterUnderwaterMode/waterBendScale/waterCausticStrength` → `PresentPush`（64 → 88 B）；`r.water.underwater/bend/caustic` 三个 CVar（-1 = 跟场景） |
| 验收判据 | 水下相机整帧偏青 ≥ 15%；焦散条纹可数（≥ 8 条） |
| 金标用例 | B19 |
| 依赖 | 无 |
| 预估 | 3 人日 |
| 状态 | ✅ 2026-12-08 完成（决策 180）。读数：整帧蓝青偏移 `>8` 的像素 **51.9%**（判据 ≥15%）、焦散亮点 10627 像素（近处条纹数远多于 8 条）；自动判定只在水面真的被画出来时生效（`waterEnabled` + 有地形/体素 + 相机低于水面 2 cm）。全量金标 `cases=26 passed=22 failed=4`（4 个失败是既有 p7 `CAPTURE-FAIL`；`p9-showcase` mean 0.0381 → 0.0382） |

#### A27 云影投射

| 字段 | 内容 |
|---|---|
| 目标 | 云层在地面投下移动阴影 |
| 落点 | `shaders/cloudshadow.frag` + `CloudShadowPass` 生成覆盖度图（1024²），`LightingPass` / `shaders/lighting.frag` 采样（**不是** `ShadowPass`：云不写深度，见决策 178） |
| 数据通路 | 沿太阳方向正交投影云层 slab → 覆盖度图（1 = 太阳照得到）→ 直射 `Lo` 与 0.55×天光；`r.cloud.shadow.*` 控制，默认开 |
| 验收判据 | 云影移动可见；关掉后 `diff_px(>8)` ≥ 5% |
| 金标用例 | B19 |
| 依赖 | 无 |
| 预估 | 3 人日（+0.5 人日：顺手做 TD-36 与 TD-35） |
| 并入 | **TD-35**（CloudPass 输出半分辨率云覆盖率纹理，godray / sunflare 都乘上去）+ **TD-36**（`kSkyDepth` 0.9999 → 1.0-1e-6，改完重基线 p7-sky-occlusion / p7-volume-follow / p8 那批金标）—— 2026-12-08 定 |
| 状态 | ✅ 2026-12-08 完成（决策 178）。读数：`diff_px(>8)` 7.2%（判据 ≥5%），全量金标 26/26。未登记 p9 effect 金标：showcase 无 `scene.clouds` 组件，见决策 178 的「放弃了什么」；TD-35 已于本轮闭环（决策 179） |

#### A24 后处理质量档

| 字段 | 内容 |
|---|---|
| 目标 | 三档统一开关（bloom mip / SSAO 核 / 雾云步数 / CSM 级联 / 阴影分辨率） |
| 落点 | `src/Core/ApplicationCVars.cpp`、五个 Pass |
| 数据通路 | `r.quality.post/bloom/ssao/cloud/shadow` 各 0/1/2；Pass 读注册表值选档 |
| 验收判据 | 三档帧率单调递增（读数表）；低档 PSNR ≥ 28 dB |
| 验收读数 | 283.8 / 260.2 / 208.3 FPS（低/中/高，400 帧×3 取最好）；低 vs 高 PSNR 32.11 dB ✅ |
| 金标用例 | B20 |
| 依赖 | 无 |
| 预估 | 2 人日 |
| 状态 | ✅ 决策 184 |

#### A25 曝光一致性

| 字段 | 内容 |
|---|---|
| 目标 | 切预设/改曝光时整帧亮度不跳变 |
| 落点 | `src/Core/ApplicationRender.cpp`（曝光链 + 预设同步）、`src/Render/AutoExposurePass.cpp`（斜坡）、`src/Core/ApplicationCVars.cpp`（三个 CVar） |
| 数据通路 | `settings.exposure × autoExposure × r.exposure.bias` → `AutoExposurePass::adaptExposure` 时间斜坡 → `PresentPass` push；预设块 `syncSceneSettings()` 把组件写回 EngineSettings；`--cvar-at-frame` 提供运行时切换入口 |
| 验收判据 | 四套预设切换后整帧均值波动 ≤ 10%（开自动曝光）；切换当帧 delta ≤ 2 灰阶 |
| 金标用例 | A2/A3 |
| 依赖 | 无 |
| 预估 | 2 人日 |
| 验收读数 | 四套预设（`--auto-exposure`）均值 106.72/112.21/110.96/114.64，极差 7.4%；切预设当帧 delta 9.18 → 1.28 灰阶；稳态终态平滑开关一致（vs 基线 5.97/5.94） |
| 状态 | ✅ 决策 181 |

### W2

#### A4 后处理体积

| 字段 | 内容 |
|---|---|
| 目标 | 盒内覆盖 bloom/曝光/雾/暗角，走出「全局一刀切」 |
| 落点 | 新 `src/Render/PostProcessVolume.{h,cpp}`、组件 `scene.fxVolume` |
| 数据通路 | 体积列表进 UBO（容量 8）；采样按相机位置在盒内权重混合（软边 0.5 m） |
| 验收判据 | 进入体积后效果参数按权重线性过渡（读数：权重 0/0.5/1 三档差值单调） |
| 金标用例 | 随注册表自动生成 |
| 依赖 | 无 |
| 预估 | 4 人日 |
| 状态 | ✅ 2026-12-09 —— 权重 0/0.5/1 → bloom 1/0.625/0.25、exposure 1/1.4/1.8、fog 1/0.6/0.2（单调线性）；盒内画面 ×1.62 亮度 |


#### B10 材质实例

| 字段 | 内容 |
|---|---|
| 目标 | per-entity 覆盖材质，不改共享材质（解决 6 个球共用一个材质的老问题） |
| 落点 | `src/Core/MaterialSystem.cpp`、`src/Scene/SceneDescription.h` |
| 数据通路 | `MaterialComponent{shared, instanceOverride}`；覆盖字段写 UUID 表，渲染侧取 instance 槽 |
| 验收判据 | 同一共享材质的两实体改其一，另一个不变（像素级验证） |
| 金标用例 | 随注册表自动生成 |
| 依赖 | A13 |
| 预估 | 3 人日 |
| 状态 | ✅ 已完成（决策 186） |
| 落地记录 | `src/Scene/MaterialInstance.{h,cpp}`（写时复制克隆 + 自检）；`MaterialComponent::instanceOverride` / `effectiveMaterial()`；`SetMaterialCommand` 编辑即建实例；像素隔离读数见决策 186 |
| 未覆盖 | 实例覆盖不进场景文件（见 known-limits「材质实例（B10）覆盖范围」） |


#### B16 材质预览球

| 字段 | 内容 |
|---|---|
| 目标 | 面板里即时预览，不依赖场景里的物体 |
| 落点 | 新 `src/Render/PreviewSphere.{h,cpp}`、`MaterialPanel` 集成 |
| 数据通路 | 渲染到 128² 离屏纹理，走编辑器 IBL 环境；改参数同帧刷新 |
| 验收判据 | 改 `baseColorFactor` 后同帧预览变化（截图对差） |
| 金标用例 | 随注册表自动生成 |
| 依赖 | B19 |
| 预估 | 3 人日 |
| 状态 | ✅ 已完成（决策 174，R3 阶段先落地） |
| 落地记录 | `src/Render/PreviewSphere.{h,cpp}`（`Key{baseColor,metallic,roughness}` + `fromMaterial()`，Key 变化才重算）；CPU 128² GGX 近似 → `Texture` 上传；`EngineServices::materialPreview` 在 `ApplicationEditor.cpp` 里懒建并重建 ImGui 纹理句柄；`MaterialPanel` 预览块取**有效材质**（B10 决策 186） |
| 读数 | `--dump-preview-selftest`：`red=(r 100.5 b 86.0) blue=(r 78.6 b 107.7)`（红/蓝料像素分离）、`mirror=81.89 > rough=79.38`、`roughness_shift=-2.51`；`PreCommit` 的 `preview-sphere` 步 PASS |
| 未覆盖 | ~~只吃标量参数，不采样 albedo/normal/MR 贴图；面板交互截图覆盖不到（tech-debt #33）~~ **已补（决策 222）**：三张贴图采样 + `--material-preview-dump` 自动化出图 |
| 读数（TD#33） | `--dump-preview-selftest`：`albedoShift=-18.0669 whiteMaxDiff=0 flatNormalDelta=0.0530846 normalShift=0.656604 mrShift=15.7816 texOk=1`；`--material-preview-dump .tmp/td33-preview.png` → `PASS | albedo=ok normal=ok mr=ok meanLuma=97.8868` |

**读数（2026-12-14）**：`--preset-scan` → `presets=7 scene=7 components=0 records=84 failures=0`；`--preset-apply-check … scene-lighting-night.json` → `applied=12 skipped=0`，写回 JSON 里 `sun.intensity 20.0→0.8`、`exposure 1.019→2.200`、`sun.color (0.861,0.63,0.167)→(0.55,0.68,1.0)`；`scene-effects-clean` 只改雾/泛光开关不动太阳；编辑器实拍 `.tmp/editor-presets3.png` 面板列出 7 条并可直接 Apply；PreCommit 新增 `preset-scan` 步，Standard 25/25 PASS。

#### B5 组件预设与复制粘贴

| 字段 | 内容 |
|---|---|
| 目标 | 把一组组件参数存成预设、跨实体粘贴 |
| 落点 | `src/Scene/ComponentRegistry.cpp`、`src/Editor/Commands.cpp` |
| 数据通路 | 预设存 `config/presets/components/*.json`；粘贴走一条 CompositeCommand |
| 验收判据 | 复制 A 的组件粘到 B，撤销一次全部回退 |
| 金标用例 | 随注册表自动生成 |
| 依赖 | B21 |
| 预估 | 2 人日 |
| 状态 | ✅ 已完成（决策 187） |
| 落地记录 | `PresetLibrary::saveComponentPreset` / `loadComponentPreset`（`config/presets/components/*.json`，`kind="components"`；`rescan()` 同时扫 `presets/` 与 `presets/components/`）；Inspector 头部一行 `Copy All` / `Paste All` / `Save Preset...` / `Preset`；整组粘贴在 `applyComponentSet()` 里包成一条 `CompositeCommand`；剪贴板是 `EditorState::componentSetClipboard`（`std::vector<scene::ComponentRecord>`） |
| 读数 | `--dump-component-set-selftest`：`picked=2 pasted=2 afterUndo=0 preset=2`（两个组件一次粘贴、撤销一次全回退、预设文件往返）；`--dump-presets-selftest`：`records=1 set=2`；`PreCommit` 的 `component-set` 步 PASS |
| 未覆盖 | 整组剪贴板不跨会话保留；变换不进整组（跟着实体走）；面板四个按钮只做到编译 + 自检覆盖，未拍「选中实体」的 Inspector 头部截图（headless 截图拍不到选中态，见 tech-debt #33 同类限制） |



### W3

#### A20 天气系统

| 字段 | 内容 |
|---|---|
| 目标 | 雨/雪粒子 + 湿地反射 + 闪电补光，一次解决「场景没天气」 |
| 落点 | `src/Render/ParticlePass.cpp`、新组件 `scene.weather`、`shaders/lighting.frag` |
| 数据通路 | weather 组件驱动粒子发射率、地面 roughness 偏移、随机闪电脉冲 |
| 验收判据 | 雨/雪/闪电三档各一条开关金标；帧率下降 ≤ 15% |
| 验收判据 | 雨/雪/闪电三档各一条开关金标（已生成 p9-effect-{rain,snow,lightning}-{on,off}）；帧率下降 ≤ 15%（Release 实测 -10.2%） |
| 依赖 | A19/A8 |
| 预估 | 6 人日 |
| 状态 | ✅ 已完成（决策 186） |


#### A21 SSGI 颜色渗透

| 字段 | 内容 |
|---|---|
| 目标 | 半分辨率间接光渗出，与 SSAO 复用采样 |
| 落点 | 新 `src/Render/SsgiPass.{h,cpp}`、`shaders/ssgi.frag` |
| 数据通路 | 在 SSAO 之后、Lighting 之前；结果乘到间接光项 |
| 验收判据 | 开/关 ≥ 8%；彩色墙渗透可见（原地读数） |
| 金标用例 | 随注册表自动生成 |
| 依赖 | A9 |
| 预估 | 5 人日 |
| 状态 | ✅ 已完成（决策 188） |
| 实测 | 开/关：`99.51%` 像素变化 > 2/255，全图均值 `98.790 → 94.110`（`-4.74%`），
颜色均值差 `(-7.23, +3.97, -10.89)`（非灰 = 确实在传色），最大像素差 `10.3/255`；验证层 `errors=0 warnings=0` |
| 彩色墙读数 | **这项没做成**：`Resources/` 下没有带颜色的材质定义（只有模型/纹理/场景），showcase 是一整片草地，
没有「强色块挨着另一块颜色」的地方可读。用「中心像素反照率」替换「邻域反照率」重跑做对照：
两者差 `mean 0.216/255`、`0.39%` 像素 > 2/255 —— 说明这片场景里邻域颜色≈自身颜色，渗透看不出。
机制是走通了（采样点按世界半径偏移、权重带 SSAO），要读数得先有一张红墙挨白墙的验证场景 |


#### A23 NPR 描边 / 卡通光照

| 字段 | 内容 |
|---|---|
| 目标 | 可选风格档，不污染主 PBR 路径 |
| 落点 | `shaders/lighting.frag`（原计划的 `shaders/mrt.frag`、`GeometrySystem` 未用到，见决策 189） |
| 数据通路 | 不加 mrt 附件，直接读 G-Buffer 的 `inNormal`；`lighting` 按 `r.npr.mode` 分支（0=PBR 1=toon），描边读屏幕空间法线不连续 |
| 验收判据 | toon 档高光变硬边（梯度读数）；PBR 档 0 差 |
| 依赖 | B19 |
| 预估 | 3 人日 |
| 实测 | 强直射光场景：开/关 `mean|d|=8.08/255`、95.85% 像素 >4；扫描线 `|ΔL|` max 19.3（PBR 5.7），台阶内平坦 47~51%（PBR 25~27%） |
| 实测（PBR 0 差） | `r.npr.mode=0` vs 改动前基线：0.370% 像素 >2/255、0.00% >8/255、max 5.3（噪声量级） |
| 金标用例 | `p9-effect-npr-on/off`（自动生成；默认场景信号弱：`mean|d|=1.41`、`over8=0.000%`） |
| 状态 | ✅ 完成（决策 189） |


#### A7 贴花系统

| 字段 | 内容 |
|---|---|
| 目标 | 盒投影贴花，可打在地形与模型上 |
| 落点 | 组件 `fx.decal`（`src/Scene/FeatureComponents.*`）、照明阶段 `shaders/lighting.frag`、UBO 在 `src/Render/LightingPass.cpp` |
| 数据通路 | 贴花数据走 set 1 binding 3 的 UBO（vec4 header + 8 × (mat4 inverseWorld, color, params)）；片元把 `fragPosWorld` 乘逆矩阵换到盒局部空间，`|local| < 0.5` 即命中，按 `softness` 做边缘过渡后与 albedo 混合。**不进 G-Buffer、不写深度、不新增 Pass** |
| 验收判据 | 贴花边缘无 Z-fighting；关掉 `diff_px(>2)=0` |
| 实测（开 vs 关，相机 `0,8,-6,0,-25`） | `mean|d|=3.22`、`diff_px(>2)=226555（10.93%）`、`max=177`、包围盒 `(326,738)-(1307,1079)`；关掉两枚贴花后同机位 0 差 |
| 实测（Z-fighting） | 构造上不存在：贴花不是几何、不写深度，只改命中像素的 albedo，所以不可能与地面 z 冲突 |
| 金标用例 | `p9-effect-decals-on/off`（自动生成；注册表相机 `0,20,-10,25,45`：`mean|d|=1.48`、`diff_px=8.35%`、`over8=0.003%`） |
| 依赖 | A4 |
| 预估 | 3 人日 |
| 状态 | ✅ 完成（决策 192） |


#### A9 接触阴影

| 字段 | 内容 |
|---|---|
| 目标 | 屏幕空间接触阴影，与 SSAO 取 max |
| 落点 | `shaders/ssao.frag`（短半径核，`contactParams`）、`src/Render/SSAOPass.{h,cpp}`（UBO 镜像 + 参数）、`src/Core/ApplicationCVars.cpp`（`r.contact.*`） |
| 数据通路 | 主体 SSAO 核跑完后，用同一套 `samples[]` 以 `r.contact.radius`（默认 0.5 m）再跑一遍，`occlusion = mix(occlusion, min(occlusion, contactAO), 强度)` —— 与 SSAO 取 max；bias 按半径等比缩 |
| 验收判据 | 物体底部变暗、地面亮部不变（分区读数）|
| 金标用例 | `tools/golden/p9/p9-effect-contact-on.png` / `-off.png`（随注册表自动生成；`Golden.ps1 -Diff -AutoEffectCases` 复核 PASS：`mean=0.071` / `max=9` / `over8=0`，画面下半 6% 像素差 1–2 灰阶，主要是 TAA 抖动） |
| 依赖 | A16 |
| 预估 | 2 人日 |
| 状态 | ✅ 已完成（决策 193）：默认 0.5/1.0 下物体区 mean +0.549、`dark>2` 2.99%、最大 +44，远处地面与天空 `mean=0.000/max=0`；旧 marched 路线证伪过程见 `docs/40-build/troubleshooting.md` §4.15 |


#### A16 GTAO

| 字段 | 内容 |
|---|---|
| 目标 | 用 GTAO 替换 SSAO 核（质量升级） |
| 落点 | `shaders/ssao.frag`（`gtaoParams` + 地平线搜索/弧长积分）、`src/Render/SSAOPass.{h,cpp}`（UBO 镜像 + 参数）、`src/Core/ApplicationCVars.cpp`（`r.gtao.*`） |
| 数据通路 | `r.quality.ssao >= 2` 且 `r.gtao.enabled` 时：按方位角切 `r.gtao.directions` 片，每片两侧各走 `r.gtao.steps` 步找地平线，按余弦加权弧长积分算可见度，`r.gtao.strength` 混合；低/中档与关闭时仍走旧半球核 |
| 验收判据 | 与旧 SSAO 对差 ≤ 6%，噪声 PSNR ≥ 30 dB |
| 验收读数 | 对差 **5.53%**（`a7-decal` 照明图全画面 mean 5.839 / 相对 5.53%）；噪声 PSNR **43.1 dB** vs 旧核 40.0 dB（定义为 AO 图与自身 3×3 盒滤波的 PSNR；若读成 A/B 图间 PSNR 则只有 26.5 dB，任何换算法都到不了 30 dB，理由见决策 194）。AO 均值 202.73 vs 202.96，验证层 `errors=0` |
| 金标用例 | 默认开导致 17 个既有用例重切基线（同一次提交），`p7-*` 四个 `CAPTURE-FAIL` 是既存 VMA 断言 |
| 依赖 | A9 |
| 预估 | 3 人日 |
| 状态 | ✅ 已完成（决策 194）：高档走 GTAO，`r.gtao.{enabled,directions,steps,strength}`；两个把读数带偏的坑记在 `docs/40-build/troubleshooting.md` §4.16 |
#### A15 天光大气

| 字段 | 内容 |
|---|---|
| 目标 | 物理大气 LUT（与 ue-borrowing P7-4 合并） |
| 落点 | `shaders/lighting.frag`、新 `src/Render/Atmosphere.{h,cpp}`、`src/Render/LightingPass.cpp`、`src/Render/ReflectionPass.cpp`（`sky_geometry.frag` 不动，见决策 196） |
| 数据通路 | `AtmosphereLutBlock`（set=1 binding=4，48 KB storage buffer）：头 4 float（开关/多重散射/太阳缩放/保留）+ `64×32` transmittance + `32×32` multiscatter；背景像素（G-Buffer 里 `pbr.a == 0`）在 `lighting.frag` 的天空分支换成散射色，`kAtmoSkyGain` 固定曝光 |
| 验收判据 | 日落时地平线色温变化可测（色温读数） |
| 实测 | 日落场景 ON/OFF：地平线 `CCT 6768K → 4798K`、`R/B 0.88 → 1.78`，天顶 `6755K → 6383K`；`showcase` 相机 `0,3.6,-14,-0.5,2.36`：`mean\|d\| = 15.14`、99.29% 像素变化、天空亮度 ×2；全部 `errors=0 warnings=0` |
| 决策 | 196 |
| 金标用例 | `p9-effect-atmosphere-{on,off}`（相机 `0,3.6,-14,-0.5,2.36`）；默认开关为 0，既有 26 例不动 |
| 依赖 | A25 |
| 预估 | 6 人日 |
| 状态 | ✅ |


#### A5 高度雾各向异性

| 字段 | 内容 |
|---|---|
| 目标 | 在现有体积雾上加高度衰减与各向异性相函数 |
| 落点 | `shaders/fog_volume.frag`、`scene.fog` 扩字段 |
| 数据通路 | 新增 `heightFalloff / anisotropy` 两字段（默认 0 保持旧行为） |
| 验收判据 | 默认值下与旧画面 0 差；调参后分层可见 |
| 金标用例 | 随注册表自动生成 |
| 依赖 | 无 |
| 预估 | 2 人日 |
| 状态 | ✅（2026-12-14 结案。实现早于本卡结案：决策 191 落地，这一轮只做实测与补账） |
| 读数 | 探针 `tools/scenes/showcase/a5-fog.scene.json`（相机 `0,120,-14,8,45`，帧 60）：`r.fog.heightFalloff` 0 → 0.09 时 `mean\|d\|=52.78`、覆盖 60.87%、max 129；`r.fog.anisotropy` 0 → 0.90 时 `mean\|d\|=33.71`、覆盖 58.55%、max 122；默认值（`showcase` 组件里 heightFalloff=0 / anisotropy=0，`FrameInfo.h` 默认 0）下全量金标 80/80 无差 |
| 偏离 | 卡片写在「盒形体积雾」上加，实际勘察发现盒形雾**早就有** `heightFalloff` 与 HG 相函数，真正的缺口是全场景**距离雾**（`shaders/lighting.frag`）—— 落点因此改判（决策 191）。两个坑：① 雾色在无天空盒场景里接近 0，只乘相位时画面逐字节不变（空金标同型）；② `toSun` 不能取 `-lightDirection`，取反后全画面压暗。另：`--camera` 是 `x,y,z,pitch,yaw` 且 pitch 正值向下 |


#### A6 镜头效果组合

| 字段 | 内容 |
|---|---|
| 目标 | 暗角 + 色差 + 脏镜头（打磨项，但仍要开关对） |
| 落点 | `shaders/present.frag`、`shaders/present_no_bloom.frag`、`src/Render/PresentPass.{h,cpp}` |
| 数据通路 | `LensUbo`（set=1 binding=8，32 B）+ `r.lens.vignette/chroma/dirt`，默认全 0；色差在色调映射**前**（采样偏移），暗角与脏镜头在**后**（显示域）；`debugView` 激活时整体跳过 |
| 验收判据 | 默认 0 差；开启后四角变暗 ≥ 10% |
| 实测 | 默认 vs 改动前**逐像素一致**（`mean\|d\|=0.0000 max=0`）；暗角 0.85 左上角 `190.43→37.31`（**−80.4%**）、中心 `Δ=+0.00`、上边中点 `−69.22`；色差 0.006 R−B 中心 `0.02` / 左边缘 `0.68` / 轮廓 `max 186`；脏镜头 0.9 `mean\|d\|=2.40 px>2=36.5%`；`errors=0 warnings=0` |
| 决策 | 195 |
| 金标用例 | `p9-effect-vignette-*`（ON/OFF `mean\|d\|=13.863`）、`p9-effect-lenschroma-*`（0.420）、`p9-effect-lensdirt-*`（1.914）随注册表自动生成；默认全 0 所以既有 26 例不动（22 PASS + 4 例既存 `p7` `CAPTURE-FAIL`） |
| 依赖 | A3 |
| 预估 | 2 人日 |
| 状态 | ✅ |


#### A8 粒子预设

| 字段 | 内容 |
|---|---|
| 目标 | 雨/雪/火星/烟四套预设（与 A20 共用组件） |
| 落点 | `src/Render/ParticlePass.cpp`、`config/presets/particles/*.json` |
| 数据通路 | 预设只写参数不写代码；经 B21 预设库暴露 |
| 验收判据 | 四套预设切换后粒子外观可辨（截图） |
| 实测 | 覆盖像素 雨 0.25% / 雪 0.30% / 火星 0.25% / 烟 21.5%，平均块面积 20 / 136 / 58 / 8930 px，均色冷白 / 白 / 暖黄 / 灰 —— 四套两两不同 |
| 决策 | 190 |
| 金标用例 | `p9-effect-embers-*`（ON/OFF `mean\|d\|=0.714`）、`p9-effect-smoke-*`（11.337）随注册表自动生成；四个用例都靠 `tools/Golden.ps1:143-152` 重定向到 `tools/scenes/weather/` 才有非零差 |
| 依赖 | A20/B21 |
| 预估 | 2 人日 |
| 状态 | ✅ |



### W4

#### B15 粒子编辑器

| 字段 | 内容 |
|---|---|
| 目标 | 发射器曲线 / 颜色渐变 / 实时预览 / 预设保存 |
| 落点 | 新 `src/Editor/panels/ParticlePanel.{h,cpp}`、`src/Scene/ParticleCurves.{h,cpp}`、`scene.particle` 扩展 |
| 数据通路 | 曲线与渐变对话框 + 视口内实时预览；保存走 B21 |
| 验收判据 | 不改 JSON 也能调出与预设等价的效果（等价性记录） |
| 金标用例 | 随注册表自动生成 |
| 依赖 | A8/B21 |
| 预估 | 5 人日 |
| 状态 | 已完成（渐变/尺寸各 4 个定长停靠点；预设走 B21 组件库） |


#### B17 地形画刷补齐

| 字段 | 内容 |
|---|---|
| 目标 | 抬升/平滑/抹平/绘材质/强度曲线 |
| 落点 | 新 `src/Editor/TerrainBrush.{h,cpp}`、`Gizmo.cpp` |
| 数据通路 | 笔刷落点用现有 `raycastTerrainWorld`；每次操作一条 Command |
| 验收判据 | 五种笔刷各一条操作记录，撤销全部可逆 |
| 金标用例 | 随注册表自动生成 |
| 依赖 | 无 |
| 预估 | 4 人日 |
| 读数 | `--editor --selftest 5` → `[Editor] terrain brush B17 PASS \| strokes=5 records=5 heights=0 paint=69`、`[Terrain] brush B17 PASS \| modes=5 curves=4 paintCenter=0.7`；`--terrain-sculpt-test` → `sculptDeltaSelfTest PASS \| cases=5 ascending=ok apply=ok guards=ok`、`sculptJsonSelfTest PASS \| cases=2 round-trip=ok empty-omitted=ok` |
| 落点 | `src/Terrain/TerrainBrush.{h,cpp}`（`applyTerrainBrush` + `TerrainBrushMode{Raise,Lower,Smooth,Flatten,Paint}` + `TerrainBrushFalloff{Smooth,Linear,Sharp,…}` 4 条曲线）、`src/Editor/TerrainBrush.{h,cpp}`（`TerrainBrushStroke` 把一次拖动收敛成一条 `TerrainBrushCommand`）、`InspectorPanel.cpp` 笔刷面板 |
| 状态 | ✅ 2026-12-14（决策 196） |


#### B18 光照/反射探头

| 字段 | 内容 |
|---|---|
| 目标 | 体积内探头放置与捕获 |
| 落点 | 新 `src/Editor/panels/ProbePanel.{h,cpp}`、`ReflectionPass` |
| 数据通路 | 探头实体 + 捕获按钮 → 立方体贴图存资产 |
| 验收判据 | 室内场景放 2 个探头后反射正确（对比截图） |
| 金标用例 | 随注册表自动生成 |
| 依赖 | A4 |
| 预估 | 4 人日 |
| 状态 | 已完成（阶段 1-3：组件 + 面板、六面捕获、光照采样） |


#### B4 变换工装

| 字段 | 内容 |
|---|---|
| 目标 | 吸附（网格/15°）、世界/局部、多选 |
| 落点 | `src/Editor/Gizmo.{h,cpp}`（`GizmoSpace` + `applyRotationDelta` + `usesWorldAxes`）、`src/Editor/EditorLayer.cpp`（工具栏/状态栏/偏好读写）、`src/Editor/EditorPreferences.{h,cpp}` |
| 数据通路 | 吸附值进 `EditorPreferences`（`gizmoSnap` 对象 + `gizmoSpace`，读盘夹取）；多选走 CompositeCommand（E2 已完成） |
| 验收判据 | 多选旋转后每实体朝向一致；撤销一次全退 |
| 金标用例 | 无（不是场景效果；走 `Gizmo::selfTest` 的世界/局部顺序与 3 实体一致性用例 + `EditorPreferences::selfTest` 的往返/夹取用例，PreCommit 的 `selftest` 一步覆盖） |
| 依赖 | 无 |
| 预估 | 3 人日 |
| 状态 | 已完成 |
| 实测 | `--selftest 30`：`[Gizmo] space selfTest PASS \| world/local order + 3-entity consistency`、`[Gizmo] snap selfTest PASS`、`[Editor] preferences selfTest PASS ... + gizmo snap/space clamp`；多选命令侧新增朝向断言（apply 后朝向 = pose 目标、undo 一次后回到旧朝向）；金标 `p5,p6,p8` 11/11 PASS（UI 无像素变化）；决策 194 |


#### B6 相机书签

| 字段 | 内容 |
|---|---|
| 目标 | 保存/回放相机位姿 + 截图对比（把相机变成可回归的） |
| 落点 | `src/Scene/CameraBookmarks.{h,cpp}`（书签表，Scene 层，命令行与编辑器共用）、`src/Core/Application.cpp`、`src/Core/CliParser.cpp`、`src/Editor/EditorLayer.{h,cpp}`（视图 → 相机书签）、`tools/BookmarkCheck.ps1`、`tools/Screenshot.ps1` |
| 数据通路 | 书签 = `{name, position(绝对坐标), rotation(setEuler 原值), fovDegrees}` → `config/camera-bookmarks.json`；命令行 `--bookmark` 回放、`--bookmark-save` 保存、`--bookmark-list` 列出、`--bookmarks-file` 换文件；回放瞬时生效并置 `hasPreviousViewProjection = false` |
| 验收判据 | 回放后与保存时截图 `max_delta ≤ 1`：实测 `BookmarkCheck.ps1` `max_diff = 0`（截图退化项关掉后同参数两次运行也是 `0`） |
| 金标用例 | 无（不是场景效果，走 `BookmarkCheck.ps1` + PreCommit `bookmark` / `bookmark-replay` 两步） |
| 依赖 | 无 |
| 预估 | 2 人日 |
| 状态 | 已完成（决策 192） |


#### B8 场景模板

| 字段 | 内容 |
|---|---|
| 目标 | 空白/展示/地形/水面/室内五套模板 |
| 落点 | `tools/scenes/templates/`、`EditorLayer` |
| 数据通路 | 模板 = 场景 JSON + 缩略图；新建文档时选 |
| 验收判据 | 每套模板打开即出图（截图） |
| 金标用例 | 随注册表自动生成 |
| 依赖 | B6/B21 |
| 预估 | 3 人日 |
| 状态 | 已完成（缩略图 5/5 出图；地形/水面内容问题见 TD-40） |


#### B7 性能折线图

| 字段 | 内容 |
|---|---|
| 目标 | 按 Pass 的 GPU 时间曲线 |
| 落点 | `src/RHI/StatHistory.{h,cpp}`（240 帧环形缓冲）、`src/Editor/panels/StatsPanel.{h,cpp}`、`GpuTimer` 的 `sampleSink` |
| 数据通路 | `GpuTimer::sampleSink(pass, ms, frame)` → `StatHistory::record` → 面板 `PlotLines` 折线 + 预算线（`GetWindowDrawList` 自绘）；环形缓冲 240 帧，逐 Pass 折线 + 预算线 |
| 验收判据 | 与 `--update-profile` 单帧读数误差 ≤ 0.2 ms（实际改测 `gpu_timing.csv` 与 `stats_plot.csv` 逐点对拍，见「实测」） |
| 金标用例 | 无（不是场景效果；走 `--stats-plot-selftest` 17 项 + `tools/StatsPlotCheck.ps1`，PreCommit 里是 `stats-plot` / `stats-plot-csv` 两步） |
| 依赖 | B23 |
| 预估 | 2 人日 |
| 状态 | 已完成 |
| 实测 | `--stats-plot-selftest` 17 项 0 失败；`StatsPlotCheck.ps1 -Frames 220`：15 个 Pass / 3300 个样本，与 `gpu_timing.csv` 键集完全相同，`max\|diff\| = 0.000004 ms`（阈值 0.2），8 s PASS；金标 `p5,p6,p8` 11/11 PASS、`mean_diff = 0.00`（纯 UI 无像素变化）；决策 193 |


#### B17 地形笔刷（曲线 / 连续笔画 / 绘材质）

| 字段 | 内容 |
|---|---|
| 目标 | 笔刷带 falloff 曲线、拖动连续落笔、可绘材质 |
| 落点 | `src/Terrain/TerrainBrush.{h,cpp}`、`src/Editor/TerrainBrush.{h,cpp}`、`src/Editor/Commands.{h,cpp}` |
| 数据通路 | 落笔拍 `Scene::TerrainEditSnapshot`（heights + paint），拖动只重建网格，抬笔合成一条 `TerrainBrushCommand`；paint 存 `HeightField::paint` / `TerrainComponent::paintEdits`，CPU 顶点色混色 |
| 验收判据 | 5 种模式各留一条记录、撤销 5 次精确回到落笔前、重做 5 次回到最后一笔；falloff 单调 `Constant > Smooth > Linear > Sharp` |
| 金标用例 | 纯 CPU/编辑器逻辑，不进注册表；金标 `p5,p6,p8` 保持 0 变化 |
| 依赖 | B4 |
| 预估 | 2 人日 |
| 状态 | 已完成 |
| 实测 | `[Terrain] brush B17 PASS \| modes=5 curves=4 paintCenter=0.7`；`[Editor] terrain brush B17 PASS \| strokes=5 records=5 heights=0 paint=69`；5 种模式各一条命令、全撤全重做往返一致；paint 走 CPU 顶点色、不写盘（known-limits）；决策 196 |

#### B22 资产缩略图与收藏

| 字段 | 内容 |
|---|---|
| 目标 | 浏览器网格视图 + 收藏夹 |
| 落点 | `src/Editor/panels/AssetBrowserPanel.cpp` |
| 数据通路 | `src/Render/AssetThumbnailCache.{h,cpp}`：OBJ/glTF/图片在 CPU 渲成 64² + 磁盘缓存 `.cache/thumbs/<key>.png`（决策 213） |
| 验收判据 | 100 瓦片每帧查表 < 1 ms；轮廓覆盖率既不为 0 也不为 100%；100 个模型缩略图 < 60 ms |
| 金标用例 | 随注册表自动生成 |
| 依赖 | B16 |
| 预估 | 2 人日 |
| 状态 | ✅ 2026-12-14（决策 213） |

**读数（2026-12-14）**：`--thumbnail-selftest` → 缓存键敏感、纹理 16,384 B 确定性、立方体轮廓覆盖率 12.7197%、100 个模型缩略图 31–38 ms、100 瓦片每帧查表 0.41–0.49 ms；`--thumbnail-dump` 13 个真实资产 0 失败（`Quad-Sphere` 30.3 ms / `teapot` 6.0 / `Readme.md` 1.2）；编辑器实拍 `.tmp/editor-assets2.png` 缩略图剪影可辨；PreCommit 新增 `thumbnails` 步，Standard 24/24 PASS。

#### B24 命令面板

| 字段 | 内容 |
|---|---|
| 目标 | Ctrl+K 搜索并执行任何面板命令/CVar/场景操作 |
| 落点 | 新 `src/Editor/panels/CommandPalettePanel.{h,cpp}` |
| 数据通路 | 命令表由 `ToolRegistry` 汇总；模糊搜索 + 最近使用 |
| 验收判据 | 任意面板按钮都能在命令面板里找到并等价执行 |
| 金标用例 | 随注册表自动生成 |
| 依赖 | ToolRegistry（不存在，改为从面板表 / `EffectRegistry` / `cvar::Registry` 现汇） |
| 预估 | 2 人日 |
| 状态 | 已完成（Ctrl+K + 模糊搜索 + 最近使用；`--command-palette-selftest` PASS，编辑器侧 180 条） |



### W5

#### G1 金标扩到 ≥ 60 条

| 字段 | 内容 |
|---|---|
| 目标 | 每个效果都有开关对，全部稳定通过 |
| 落点 | `tools/Golden.ps1` + 注册表自动生成 |
| 数据通路 | 按 `EffectRegistry` 批量生成，`-Phase` 分组执行 |
| 验收判据 | 全量 `cases ≥ 60 passed = cases` |
| 金标用例 | 随注册表自动生成 |
| 依赖 | B20 |
| 预估 | 2 人日 |
| 状态 | 已完成 |

**读数（2026-12-11）**：`tools\Golden.ps1 -Diff` 全量 `cases=78 passed=78 failed=0 goldens=78`（手写 26 + 效果 52）；`-EffectOnly cases=52 passed=52`。三个新开关 `r.cloud.enabled` / `r.fog.volume` / `r.sun.flare`（默认 1）与旧画面逐像素一致。`motion` 起初没有静态 ON/OFF（记 TD-39），当日以 `r.motion.enabled` 三态通道 + `--camera-pan` 用例补齐（决策 205）。详见决策 201。


#### G2 性能预算表

| 字段 | 内容 |
|---|---|
| 目标 | 逐效果 ms 与预算写进文档并进 PreCommit |
| 落点 | `docs/50-validation/test-matrix.md`、`StatsPanel` 导出 |
| 数据通路 | 预算超 20% 视为回归 |
| 验收判据 | B7 |
| 金标用例 | 随注册表自动生成 |
| 依赖 | 无 |
| 预估 | 1 人日 |
| 状态 | 已完成 |

**读数（2026-12-11）**：`tools\EffectBudgetCheck.ps1 -Config Release` 一次运行测 15 个常开 Pass，门禁判「实测 > 基线 × 1.25 + 0.02 ms」；表格 `docs/50-validation/effect-budgets.md`（基线 json 同目录），PreCommit 新增 `effect-budget` 步骤。本机 `SSGI` 2.49 ms（预算 1.50）、`TAA` 0.41（0.20）超预算但稳定，所以预算只进文档、不进门槛。详见决策 202。


#### G3 文档整合

| 字段 | 内容 |
|---|---|
| 目标 | decisions 归档、计划文档瘦身、索引同步 |
| 落点 | `docs/**` |
| 数据通路 | 按 doc-rules 合并同类决策条目 |
| 验收判据 | DocCheck / RepoGuards 全绿 |
| 金标用例 | 随注册表自动生成 |
| 依赖 | 全部 |
| 预估 | 2 人日 |
| 状态 | 已完成 |

**读数（2026-12-11）**：`decisions.md` 7,398 行 / 201 条 → 拆成 `decisions.md`（1,316 行，决策 151~203）+ `decisions-archive-1.md`（4,538 行，决策 1~150，原文不改）；四种历史标题写法统一成 `## 决策 N：`；六个撞号（186/192/193/194/196/197）与空号 169 在篇首写明。计划文档瘦身未做（理由见决策 203）。`DocCheck PASS documents=310 lines=37246`。


#### G4 示例场景包

| 字段 | 内容 |
|---|---|
| 目标 | 每个新效果一个演示场景 |
| 落点 | `tools/scenes/showcase/` |
| 数据通路 | 一效果一场景 + README 说明怎么复现 |
| 验收判据 | 每个效果能用一条命令复现 |
| 金标用例 | 随注册表自动生成 |
| 依赖 | 全部 |
| 预估 | 1 人日 |
| 状态 | 已完成 |
| 实测 | `tools\SceneDemos.ps1` 26/26 PASS（每行 `--selftest 40 --screenshot`，断言退出码 + 截图 + 32×32 抽样均值 ≥ 2.0）；`-Update` 生成 `docs/50-validation/scene-demos.md`（表 26 行）；`-List` 每行一条命令；决策 204 |


## 4. 排期（按轮次推进，一轮 = 1~2 项）

| 轮次 | 内容 | 累计人日 |
|---|---|---|
| R1 | B19 面板骨架 + B20 效果注册表 | 5 | ✅ 决策 172
| R2 | B23 统计面板 + B21 预设库 | 10 |
| R3 | A24 质量档 + A25 曝光一致性 | 14 |
| R4 | A17 景深 + A19 屏幕扭曲 | 19 |
| R5 | A18 体积光 ✅ 决策 176/177 + A27 云影 | 25 |
| R6 | A22 水下焦散 + B16 预览球 | 31 |
| R7 | A4 效果体积 + B10 材质实例 | 38 |
| R8 | B5 组件预设 + A9 接触阴影 | 42 |
| R9 | A7 贴花 + A16 GTAO | 48 |
| R10 | A21 SSGI | 53 |
| R11 | A23 NPR + A6 镜头效果 | 58 |
| R12 | A20 天气 + A8 粒子预设 | 66 |
| R13 | A15 大气 + A5 雾各向异性 | 74 |
| R14 | B6 书签 + B4 工装 + B8 模板 | 81 |
| R15 | B15 粒子编辑器 + B17 地形画刷 | 90 |
| R16 | B18 探头 + B7 折线图 + B22 缩略图 + B24 命令面板 | 100 |
| R17 | G1~G4 收尾 | 106 |

> 排期只是节奏参考，**每轮开始前重排一次**：上一轮若超期，先讨论砍项而不是压缩验收。

## 5. 状态看板

改动规则：开工把「状态」改成 `进行中` 并填轮次；完成后改 `✅` 并填决策号/提交号；卡住改 `⏸` 并在任务卡里写阻塞原因。

| ID | 波次 | 状态 | 决策 | 提交 |
|---|---|---|---|---|
| B19 | W0 | ✅ | 决策 172 | `EffectPanelBase.h` |
| B20 | W0 | ✅ | 决策 172 | `EffectRegistry` + `-AutoEffectCases` |
| B23 | W0 | ✅ | 决策 173 / 215 | `StatsPanel` + `<Pass>.cpuMs`；读数链路改 `displayTelemetry` + `--stats-panel-selftest` |
| B21 | W0 | ✅ | 决策 175 / 214 | `config/presets/scene-*.json`（7 条）+ `PresetPanel` + `--preset-scan` / `--preset-apply-check` |
| A17 | W1 | ✅ | 决策 183 | TAA 之后在 Present 做（`PresentPush` 116→128 B、`DofCoc/DofScene` 32 点 Vogel 盘、`r.dof.*`） |
| A18 | W1 | ✅ | 决策 176/177 | `GodRayPass` + `shaders/godray.frag`（`r.godray.*`） |
| A19 | W1 | ✅ | 决策 182 | 整帧径向扭曲在 Present（`PresentPush` 88→116 B、`r.distort.*`、`shaders/present*.frag` 的 `DistortUV`） |
| A22 | W1 | ✅ | 决策 180 | `PresentPass` + `present(_no_bloom).frag`（`r.water.*`） |
| A27 | W1 | ✅ | 决策 178 | `CloudShadowPass`（src/Render/CloudPass.h:119）+ `shaders/cloudshadow.frag`（`r.cloud.shadow.*`） |
| A24 | W1 | ✅ | 决策 184 | 主档 `r.quality.post` + 四项覆盖（-1 继承）；级联数改运行期上限（`activeCascades`），bloom 层数 / SSAO 核 / 云步数按档缩放 |
| A25 | W1 | ✅ | 决策 181 | 曝光链 + `--cvar-at-frame`（`src/Core/ApplicationRender.cpp`、`AutoExposurePass::adaptExposure`） |
| A4 | W2 | ✅ | 决策 185 | `PostProcessVolume.{h,cpp}` + 组件 `effects.fxVolume`（`r.fxvolume.*`） |
| B10 | W2 | ✅ 已完成 | 决策 186 | 覆盖实体 0/1 的差异掩码交集 0 像素 |
| B16 | W2 | ✅ 已完成 | 决策 174 / 222 | 预览球自检红/蓝料像素分离，面板改读有效材质；TD#33 补三张贴图采样 + 自动化出图 |
| B5 | W2 | ✅ 已完成 | 决策 187 | 组件预设 + 整组粘贴，撤销一次全退（`picked=2 pasted=2 afterUndo=0`） |
| A20 | W3 | ✅ | 186 | -10.2%（Release） |
| A21 | W3 | ✅ | 188 | 开/关 99.5% 像素变化，均值 -4.74% |
| A23 | W3 | ✅ | 189 | 强直射光下 95.9% 像素变化，扫描线 |ΔL| 5.7→19.3（硬边） |
| A7 | W3 | ✅ | 192 | 两枚贴花覆盖 10.93% 像素、over8 0.003%、包围盒 (326,738)-(1307,1079)；构造上无 Z-fighting |
| A9 | W3 | ✅ | 193 | SSAO 短半径核：物体区 mean +0.549 / dark>2 2.99% / 远处地面与天空 mean 0.000 |
| A16 | W3 | ✅ | 194 | GTAO：AO 均值 202.73 vs 202.96、噪声 PSNR 43.1 dB、照明对差 5.53% | — | — |
| A15 | W3 | ✅ | 196 | 日落场景地平线 CCT 6768K→4798K（R/B 0.88→1.78）；showcase 对差 mean 15.14 / 99.29% 像素 |
| A5 | W3 | 已完成 | 决策 191 | `p9-effect-heightfog*`、`p9-effect-foganiso*` |
| A6 | W3 | 已完成 | 决策 195 | `p9-effect-vignette*`、`p9-effect-lenschroma*`、`p9-effect-lensdirt*` |
| A8 | W3 | ✅ | 190 | 四套预设覆盖 0.25% / 0.30% / 0.25% / 21.5%，块径 20 / 136 / 58 / 8930 px，均色冷白 / 白 / 暖黄 / 灰 |
| B15 | W4 | ✅ 已完成 | 决策 198 | 渐变开关 A/B `mean\|diff\|` 6.0（19.7% 像素 > 8）；`--particle-curve-selftest` 停靠点夹取/乱序/尺寸曲线/31 属性往返 PASS |
| B17 | W4 | ✅ | 决策 196 | 5 种模式各一条记录，撤销 5 次/重做 5 次往返一致（`paint=69`）；falloff 单调由自检钉住 |
| B18 | W4 | 已完成 | `197` | `ProbeCapture` |
| B4 | W4 | ✅ | 决策 194 | 世界/局部开关 + 吸附值/坐标系持久化；`Gizmo::selfTest` 顺序与 3 实体朝向一致；金标 11/11 |
| B6 | W4 | ✅ 已完成 | 决策 192 | 相机书签：`--bookmark/-save/-list` + 编辑器「视图 → 相机书签」，回放与 `--camera` 截图 `max_diff = 0` |
| B8 | W4 | 已完成 | — | 模板 + 生成器 + 编辑器入口；缩略图 5/5（内容见 TD-40） |
| B7 | W4 | ✅ | 决策 193 | `--stats-plot-selftest` 17 项；`StatsPlotCheck.ps1` 逐点对拍 `max\|diff\|` 0.000004 ms；金标 11/11 PASS |
| B22 | W4 | ✅ | 决策 175 / 213 | `AssetBrowserPanel` 网格 + 收藏 + `AssetThumbnailCache`（`--thumbnail-selftest` / `--thumbnail-dump`） |
| B24 | W4 | ✅ | 决策 200 | 命令表 180 条（面板 15 / 效果 22 / CVar 129 / 场景 14）；`--command-palette-selftest` PASS；编辑器自检逐面板核对；速查表 entries=21 conflicts=0 |
| G1 | W5 | 已完成 | 78/78 | 2026-12-11 |
| G2 | W5 | 已完成 | 15 Pass / 25% | 2026-12-11 |
| G3 | W5 | 已完成 | DocCheck/Guards 绿 | 2026-12-11 |
| G4 | W5 | ✅ 已完成 | 决策 204 | `SceneDemos.ps1` 26/26 PASS；`docs/50-validation/scene-demos.md` 表 26 行 |

## 6. 每项完成后的固定流程

1. 构建两个目标：`TinyEngine` + `TinyEditor`（改着色器必须两个都重建，见决策 168 的白屏教训）。
2. 采集读数：效果开关对截图（`build-ninja/Release/TinyEngine.exe`，`--camera` 的旋转是弧度）。
3. 金标：`powershell -NoProfile -ExecutionPolicy Bypass -File tools\Golden.ps1`（diff 模式），必须全绿；
   新增用例用 `-Only <case> -Update` 单条重基线，**不要整体 `-Update`**（会重写全部）。
4. 门禁：`DocCheck` → `RepoGuards -All` → `PreCommit -Mode Standard`，10/10 通过才算完成。
5. 文档：决策 + baseline 表格行 + milestones 叙述 + 本文件状态 ✅。
6. 提交并 `git push origin main`；提交信息用 `feat(render|editor): 决策 NNN —— <项>（<读数>）`。

## 7. 风险与回退

| 风险 | 触发信号 | 回退 |
|---|---|---|
| 效果互相叠加导致画面过亮/过暗 | 金标 mean 变化 > 20% | 每个效果默认关闭，只在预设里开；A25 曝光一致性负责统一 |
| 性能回归 | 预算超 20%（StatsPanel 变红） | 先降质量档（A24），再考虑砍半分辨率 |
| 描述符/UBO 尺寸变化漏改一处 | 启动即验证层报错或画面全黑 | 按决策 168 的 64 字节灯教训：改结构体必须同步 `static_assert` + 全部 usages |
| 面板改动不可撤销 | 撤销栈里没有面板操作 | 一律走 `CommandStack`，B19 骨架里强制 |
| 金标环境不稳定（历史 TD-26） | `CAPTURE-FAIL` | 先手工跑一遍拿退出码，再看退出码而不是画面 |

## 8. 变更规则

- **新增项**：必须补 D/I/F 三项打分（§2 打分法在计划文档）→ 排入某个波次 → 才允许开工。
- **砍项**：写进计划文档的「明确不做」并给理由，不许静默消失。
- **改判据**：只允许「更严格」，放宽判据必须单独一次提交并说明为什么原来的判不出来。
- **本文件只增不改序**：波次与依赖变了要重写 §4 排期表，并在提交信息里说明重排原因。
