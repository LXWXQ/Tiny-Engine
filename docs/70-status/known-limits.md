---
id: status/known-limits
title: 已知边界
type: status
scope: 空
read-when: 判断某个需求现在能不能做
size: ~171 行
updated: 2026-12-24
---

# 已知边界

## 1. 平台与硬件

- 仅 **Windows x64**。无 Linux / macOS / Android。
- 需要 **Vulkan 1.3** 且支持 `dynamicRendering`、`synchronization2`、`timelineSemaphore`、
  `descriptorIndexing`、`fragmentStoresAndAtomics`、`maintenance4`。
- 未做多 GPU / 设备选择 UI。

## 2. 渲染特性缺失

无：真实折射（水下偏色/扰动/焦散已做，但几何不弯折，见下）、超分、通用动画/骨骼系统、
点光源阴影（方向光 CSM 已做，只支持单方向光、级联固定 3 级）、体积光（屏幕空间神光已乘云影覆盖度，仍无体积阴影/云内部散射）、通用透明排序（仅体素玻璃有独立 pass）、通用 GPU LOD/网格组装。
后处理抗锯齿已有 TAA，但只有相机重投影、没有运动向量，物体自身运动不会被单独补偿。
骨骼动画目前只服务运行模式的单角色（CPU 蒙皮，见 [character](../30-systems/character.md)），不是通用动画系统。
地形单 chunk 子集已接 GPU culling、indirect count 与 GPU 顶点/索引组装；体素与地形共用 `TerrainMeshArena`，可见 chunk 合并成一条 `vkCmdDrawIndexedIndirect`（无 LOD）。
体素世界半径上限 12（`Scene::kMaxVoxelRadius`）；玻璃（`Glass`）走独立 `GlassPass` 按面排序混合，树叶（`Leaves`）仍在不透明 G-Buffer（图集无 alpha 通道）。水面（`Water`）是独立的水平前向混合 Pass，只在有地形/体素块时注册；反射由半分辨率屏幕空间 SSR（只服务水面近场，默认 200m）与半分辨率平面反射（`ReflectionPass`，镜像相机重画不透明几何）共同提供：SSR 屏幕外/远水回退平面反射，再到环境图；玻璃/水面/粒子不进入平面反射倒影，仍无折射/水下后处理；水面细节来自 18m/42m 两层高通法线贴图（K>=32，低渲染倍率下不再形成平铺亮暗格），极近处仍可能看出周期；泡沫只覆盖岸边，由法线贴图低频噪声打散，没有独立的泡沫/白浪贴图；深水色与远水 alpha 是按观感调的常数，不是物理吸收/散射模型。粒子系统只有单一种 CPU 发射器（`effects.particles`）：无碰撞、子发射器、生命周期曲线、GPU 模拟、软粒子或阴影，也不进 G-Buffer/平面反射/阴影贴图，TAA 没有粒子运动向量；每个发射器默认 512（属性上限 4096），全局上限 16384。粒子 sprite 在启动时从 `Resources/Texture/Particles` 递归预加载（最多 64 张），每个发射器只能选一张，空/失效路径回退程序化圆形；新增或替换贴图需要重启，不支持运行时热重载、逐粒子旋转或图集动画。距离雾（`fog`）是均匀指数雾，没有高度衰减、体积光/太阳散射或时间变化；雾色固定取环境图地平线 LOD3，天空本身不参与。体积云（`scene.clouds`）是单层全屏 raymarch：64³ 静态可平铺噪声 + 4 步太阳自阴影，没有时域重投影/降噪、二次散射或高度分层；不进入平面反射与 CSM 阴影，默认关闭，最远 6500、步骤上限 128。云影（A27，`r.cloud.shadow.*`）是**单层**云覆盖率沿太阳方向正交投影成的 512² 覆盖度图（世界覆盖边长 8192 m，纹素 16 m）（`shaders/cloudshadow.frag` + `CloudShadowPass`），只压直射光与 55% 天光：没有多层高度衰减、没有时域累积，云影也不进入 CSM 贴图、平面反射与 SSR；太阳不在画面内或云关闭时整条 Pass 不注册；覆盖度图是世界空间方形区域，相机跑远后按相机跟随重投影，量大时会看到云影边缘随视角轻微位移。太阳与光晕（`scene.sun`，决策 232）拆成三处：日盘画在 `shaders/lighting.frag` 的天空分支（`AtmoLightDiskLuminance` = UE `GetLightDiskLuminance`：判 `viewDotLight > cosHalfApex`，盘边 `softEdge` 软化，亮度 = 到太阳的 `AtmoSampleTransmittance(0.013, sunDir.y)` × `min(r.atmosphere.sunScale / 太阳立体角, 9.6)`），所以 `r.atmosphere.enabled=0` 时也在黑背景上出盘（`AtmoSampleTransmittance` 换成 `vec3(1.0)`）、且在 TAA 之前（快速摇镜会留一点残影）；辉光由 Bloom 吃；镜头光晕是 `SunFlarePass` 读 `hdrScene` 的散景 gather（16 抽样、阈值 = Bloom 阈值、`DiscMask(ScreenPos)*DiscMask(ScreenPos*0.8)` 收边），不做逐源像素能量归一化（`flareIntensity` 能量不守恒），不乘云影；2026-12-23 起读 `gbDepth` 只落天空像素（中心像素二值 `step(1.0-1e-6, gbDepth)` 硬遮挡、无软边，枪械等前景几何挡住散景，见决策 232 修正）。方向/光色只跟随 `scene.environment` 的方向光，不能单独移动太阳；`sun.angularRadius` 是半顶角（度）不是 UE 的全角 `LightSourceAngle`，`sun.flareGhosts` 已不起作用；云是 `ONE/ONE_MINUS_SRC_ALPHA` 叠在 HDR 上，所以云片会盖住日盘，但日盘不吃云影、也不进平面反射/SSR，默认关闭。屏幕空间神光（`r.godray.*`，A18）是「二值天空掩码 + 径向 march」：只用 G-Buffer 深度判断采样点是不是天空，**不采天空亮度、也不受云遮挡**，所以它本质是「太阳落在画面内时绕太阳的加色光晕」，showcase 那种纯黑天空上看着像雾而不是光柱；步数固定 24 步全分辨率、无降采样/模糊/时域抖动，太阳不在画面内或强度为 0 时整条 Pass 不注册（不是画一张黑图）。 地形植被（`scene.vegetation`）是纯程序化草/树（决策 243）：草为 12~18 片披针形叶簇、3 级 LOD，针叶 12 层垂枝 + 侧枝 + 树梢、阔叶 3 级枝 + 叶团 + 随机朝向卡片、各 2 级 LOD；16 m 分块按参数/种子流式生成，每帧只补 6 块 + 分块视锥剔除 + 距离 LOD + 远环哈希稀疏；生态门控（气候/坡度/海拔/岩石/沙滩/裸土，与 `mrt.frag` 逐字同公式）决定长不长与概率；每株形态随机由连续哈希给出（可见与阴影 shader 同一公式）。贴图接入 ambientCG CC0 三张 albedo（`Resources/Texture/Vegetation/`：`leaf_atlas`/`needle_atlas` 1024² RGBA 2×2 图集 + `bark_albedo` 512²，`tools/PrepareVegetationTextures.py` 生成）：阔叶/针叶/树干采样 + 1-bit alpha cutout（阈值 0.32/0.30），阴影 pass 同阈值 cutout；网格仍是程序化（无外部模型），草没有贴图（几何披针形叶片），没有 normal/roughness/透光贴图，贴图缺失回退程序化噪声裁形；仍没有风场贴图、alpha-to-coverage、虚拟纹理、物种谱系；树通过独立 shadow pipeline 投入 CSM（每级联 4 draw），草不投影并用接触圆盘兜底；不进入平面反射/SSR；只长在 `TerrainComponent` 上，不覆盖体素世界；参数/种子变化当帧重生成全部分块，相机快速移动时边界可能 1~2 帧空窗，循环取景仍有约 35 FPS 的峰值波动，默认关闭。局部体积雾（`effects.fogVolume`）是盒形区域雾：组件的 center/size/rotation 定义全尺寸长方体，再乘实体 WorldTransform，最多同时 8 个，单盒步数上限 32；32³ 静态可平铺噪声 + 高度衰减 + 边缘淡出 + HG 相函数，没有体积阴影/时域重投影/降噪/二次散射，也不参与 CSM 阴影与平面反射（PlanarReflection 内部第二套 Lighting 不跑雾）；只影响主 HDR，不写深度、不进 G-Buffer，默认不添加，需要显式挂组件或 `--fog-demo`；地形/流送地形/体素对象不能挂通用组件，需要雾盒时先创建空实体。植被（`VegetationPass`，决策 250）：近景 3D 树只画到 `treeBillboardDistance`（默认 90 m），之外是朝相机的 2 三角广告牌（启动时由 LOD0 网格烘焙 512² impostor 正面单图，无逐株色偏/轮廓风摆，不投 CSM、不进平面反射、俯视仍是竖片）；草绘制半径上限 `grassMaxDistance`（默认 45 m，≤ 流送半径 `grassDistance`）。
水下的偏色、折射扰动与焦散全部是**屏幕空间后处理**（决策 180）：`PresentPass` 在色调映射之后按「水面下深度」做分通道吸收、推屏幕 UV、叠程序化正弦网焦散。几何不真的弯折（不做二次光栅），焦散不是光子模拟、只打朝上表面、不随水面波高与遮挡变化；自动判定要求水面真的被画出来（`waterEnabled` + 有地形/体素 + 相机低于水面 2 cm），否则任何低机位场景都不会变色。
体积光的「云遮挡」只做在**屏幕空间**这一层：`GodRayPass` / `SunFlarePass` 乘云影覆盖度（决策 179），没有体积阴影、没有云内部散射；判据「太阳在云后亮度下降 ≥ 30%」现在能演示了（决策 209）：云影图原先只有 1024 m 覆盖边长，太阳仰角低于约 5° 时视线与云层中线的交点必然落在图外、遮挡恒为 0，把默认改成 8192 m 后，探针场景 `tools/scenes/probe/p7-cloud-sun-occlusion.scene.json`（云 base 600 / 相机 y=80 / 太阳 12° → 交点 2.7 km）实测 drop 30–40%（`strength=1.0`；默认 0.75 时 22–27%），金标 `p7-cloud-sun-occlusion` 锁住这条射程。`--sun-demo --cloud-demo` 那条旧视线仍落在 0.55 云量的晴空缺口里，不能用它验判据。

- **水下能看见水上世界，但仍是屏幕空间近似**（决策 220，2026-12-15）：`shaders/water.frag` 从下方走 Snell 窗分支（eta 1.333、临界角 48.6 度、光程衰减 `exp(-path * 0.055)`），present 的折射只对「相机在水下且像素在水上」生效；天空/无 G-Buffer 像素用 `inverse(projectionView)` 补 10 km 远点（不是真无穷远），几何不弯折（不做二次光栅），水下物体本身不参与折射。没有天空的场景（`r.atmosphere.enabled=0`）里折射看不到变化。金标 `p9-underwater-snell-on/off` 守这条。

## 3. 架构限制

| 限制 | 后果 | 详见 |
|---|---|---|
| 跨队列资源走 `CONCURRENT` sharing | 未实现 ownership transfer；带宽不是最优；已评估，本结构下不做（[决策 28](../10-architecture/decisions.md)） | [weak-points](../10-architecture/weak-points.md) #1 |
| glTF 几何烘焙到世界空间 | Sponza 内部节点不是独立 entity，不能局部动 | 决策 13 |
| SpatialIndex 仅 streamed chunk 有 XZ region bucket | 非 chunk 实体仍走统一 3D 网格；大世界仍需分块剔除 | [scene-ecs](../30-systems/scene-ecs.md) §3 |
| 线性渲染图 | 无自动重排/别名化/死代码剔除 | 决策 2 |
| 材质槽位只增不减 | 反复换场景会吃满 1024 槽 | [tech-debt](tech-debt.md) #3 |
| 单场景单相机 | 无多视口 / 分屏 | — |

## 4. 可观测性限制

- 回归最长只跑 120 帧，**没有小时级稳定性测试**。
- 交互式关窗路径（用户点 X）没有单独回归——历史 VMA 崩溃就藏在析构路径上。
- 截图类测试依赖"窗口在前台"，脚本做了检查但那是脚本级保障。
- 没有自动化视觉金标准（`Screenshot.ps1` 有 diff 能力，但没有纳入默认回归的金标准图）。

## 5. 内容与资产

- `3rdParty/` 与 `Resources/` 的绝大部分 **不入库**，需 `SetupDependencies.ps1` + 手动准备；例外是运行模式角色 `Resources/Models/Character/`（CC0，随仓库提供）。
- 当前场景固定为 Sponza + 一个测试球 + 天空盒，没有场景描述格式。
- 模型材质只支持 4 张 PBR 贴图（albedo / normal / metallic / roughness），
  无法线贴图实际采样、无 emissive / AO 的独立通道（emissive 贴在 albedo 里）。

## 6. 工程化限制

- 无 CI（全部靠本地 `Validate.ps1`）。
- 无 Release 构建的性能基线（所有数字都是 Debug）。
- 无单元测试框架，测试都以"进程内自检 + stdout 标记"的形式存在。

## 编辑器（D-8）

- **单选**：`Selection` 接口按集合设计，但 UI 只做单选。
- **材质参数不可撤销**：Inspector 里改 metallic/roughness/baseColor 不进命令栈。
  它们是外观调参，撤销需求弱；真正需要的是"材质库 + 引用的撤销"，那是另一个量级。
- **播放模式没有逻辑**：`PlayState` 状态机与快照/恢复已就位，但没有脚本/物理推进点。
  以后加逻辑时在 `EditorLayer::updatePlayState()` 里接。
- **无多原生窗口**：已启用 ImGui docking（1.92.6-docking）与 DockSpace，但没有启用 `ImGuiConfigFlags_ViewportsEnable`；面板只能停靠在主窗口内。
- **实体 ID 不稳定**：删除后撤销，实体 ID 会变。任何跨帧缓存 `entt::entity`
  的地方（选中态除外，它会被显式更新）都不能假设 ID 稳定。
- **组件与系统仍是 C++ 编译期注册**：没有脚本绑定、热重载、属性数组/结构体；
  新增组件要改代码并重新构建。
- **预制体只支持单根子树**：没有嵌套预制体、变体/参数覆盖、实例与源资产联动；
  不保存体素世界差分、地形、相机与流送状态。每次实例化重新分配材质槽位，
  根固定挂在场景根下（之后可手动拖拽），redo 会换新实体 ID。见 [prefabs](../90-editor/prefabs.md)。
- **系统在编辑模式也推进**：`Scene::update()` 不区分 Play/Edit，`effects.*`（Spin/Orbit/
  Bob/Sway/Pulse/LookAt/Follow）在编辑模式也会随时间变化；暂停播放不会冻结系统。
- **元数据组件只有 6 种属性类型**：Bool/Int/Float/Vec3/Color/String；没有曲线、
  资产引用或嵌套组件。
- **原生组件只接入两个可添加项**：F5-04 注册了 9 个 `native.*` 描述符，但 `+ Add Component`
  里只有 Character Controller 与 Render Tag 可增删；Name/Transform/Hierarchy 必需只读，
  Camera/Terrain/Streaming/Voxel 是创建菜单托管、菜单中置灰。Mesh/Material/Terrain chunk
  等仍走固定面板或专用创建流程。
- **原生组件不进 v3 `components`**：Character、Render Tag、Terrain、Streaming、Voxel、Camera
  仍由 `EntityDescription` 专用字段存盘；`native.*` 描述符 `serialized=false`，只服务
  Inspector/增删校验。加载时文件里伪造的 native 记录会被忽略，不会覆盖专用字段。

## 角色与动画（E9）

- **单角色**：运行模式只有一个角色；没有 NPC / 多角色/多骨架管理。
- **CPU 蒙皮**：每帧在 CPU 上重算全部顶点并写动态缓冲；角色顶点数量上来后必须改成 GPU skinning。
- **无动画混合**：Idle/Walk/Run/Jump 之间硬切，没有 cross-fade、分层、遮罩；切 clip 时 time 归零，快速来回按键会有轻微跳变。
- **无动画事件 / IK / root motion**：不能从动画里触发逻辑或提取位移；位移完全由 `CharacterControllerComponent` 决定。
- **状态机阈值固定**：Run 需要水平速度 > 5，Walk > 0.2；默认移速 6 × 运行倍率 1.35 才进 Run，改移速/倍率时要同步检查阈值。
- **出生点依赖地面查询**：视线 2..180m 内找不到可站立面时，退化为相机前方 2m + 重力；相机完全朝天或脚下是空洞时角色会先下落。
- **资源固定**：`Resources/Models/Character/Character.glb`（Quaternius Platformer Game Pack，CC0）；替换模型时必须保留 Idle/Walk/Run/Jump/Jump_Idle/Jump_Land 这 6 个 clip 短名，或改 `CharacterAnimationComponent` 的默认名。

## 视口交互（D-10）

- **只有单轴手柄**：没有平面手柄（XY/YZ/XZ）与屏幕空间手柄。
- **旋转以四元数为准，Inspector 显示欧拉角**：万向节附近欧拉数值可能跳变，
  但物体矩阵不会死锁；保存/加载仍走欧拉角（版本 1 格式），极端姿态保存后会
  有等价但不同的欧拉表示。父节点带非均匀缩放时局部轴可能不严格正交。
- **拾取已精确到三角形**，但 Sponza 整栋仍是一个实体，所以点任意墙面都选中它
  —— 要选到内部构件需要先把 glTF 节点拆成独立实体（需改 `GLTFLoader` 保留节点树）。
- **旋转绕物体原点而非包围盒中心**：手柄视觉中心在 OBB 中心，
  但 `orientation` 是绕自身原点的旋转，两者在物体原点偏离几何中心时有偏差。
- **选中框是 OBB**：局部 AABB × 世界矩阵，跟随旋转/缩放；拾取粗筛仍用世界 AABB，
  所以点选范围会比 OBB 略大（对细长/旋转物体尤其明显）。

## 配置与相机

- **退出会自动保存相机姿态**（`exit also saves`）。在编辑器里移动相机后正常关闭，
  下次启动会回到那个位置。这是刻意行为（引擎要记住视角），但如果想回到默认机位，
  需要手动改 `config/engine.json` 的 `camera` 段或删除该文件。
- **yaw 不做归一化**：长时间转视角后 `rotation.y` 会累积成很大的数值
  （实测出现过 -1101 rad）。功能上无影响（三角函数是周期性的），
  但配置文件里看着很怪。
## 程序化地形（D-18 ~ D-25）

- 手动地形是单实体；B-01 manager 支持相机中心有限半径的独立 chunk 实体流送，
  每 chunk 有自己的 Model。异步 Generate/流送使用 8 槽 GPU 高度场请求，
  主线程只 poll；同步场景加载仍阻塞。选择/删除/撤销以 manager 为单位，
  runtime chunk 不单独编辑；流送半径有限。LOD 边界已用全分辨率外环 +
  粗内部过渡带做拓扑级缝合， skirts 只是可关闭的保守回退。地形 LOD/可见性
  由 GPU selection pass 生成 indirect count；容量 64 entities / 1024 records。
- B-04 起单 chunk 顶点/索引由 `terrain_mesh.comp` 直接写 device-local buffer，
  Model 接管 VMA allocation；多 chunk 手动地形仍走 CPU builder。B-05 已把单
  chunk GPU mesh 改为 4 槽异步 submit/poll，CPU picking mirror 也在 worker 线程
  生成；默认 257² 异步重建主线程 poll 约 1ms，但同步场景加载仍阻塞。
- 场景文件加载（`SceneSerializer` / glTF）仍同步；地形实体创建与重建已异步（`Scene::createTerrainEntityAsync`，主线程约 0.28ms）。重复 Generate 会触发 Scene 级协作取消，取消粒度是顶点行，不是硬中断。
- 地形材质最多 4 个 Set2 材质集，每个 set 固定 24 张纹理（8 层，height/roughness
  已打包）。set 0 启动时加载根目录，set 1~3 按需从 `setN/` 加载；32 张 PNG
  不齐就整套回退程序化纹理。仓库只自带 set 0 那套（ambientCG CC0 1K/512 扫描，
  `Resources/Texture/Terrain/`，35.55 MB，`tools/PrepareTerrainTextures.py` 打包），
  `set1~3/` 不附带；程序化回退仍是 256²，比扫描糙很多。
- `TerrainConfig::materialSetIndex` 随场景 JSON 保存；渲染按相邻地形实体的
  material set 变化重绑 Set2，但未按材质集排序/合批，交替材质会增加
  descriptor switch。
- 地形片元最坏 45 次纹理采样/像素（8 packed height/roughness + 16 albedo
  （沙/草/枯草/森林/砾石/泥土各 3 = 双尺度 + 远景第三尺度、雪 2、岩 4 = 平面双尺度 + 两个侧面投影）
  + 11 normal（岩 3 + 砾石叠入），决策 240）；第二组（泥土/森林/砾石/枯草）每个采样
  由 `layerWeight > 0.002` 的 if 守卫，只有草区才触发。后续可把八层收进 texture array
  或降低第三尺度采样。
- 地形分层阈值是**世界米**且写死在 style 表里（Natural/Arid/Alpine/Lush 的沙顶
  1.1/2.4/0.8/1.0 m、雪线 18/40/12/26 m），只对 `tHeightRange` 做两条兜底
  （雪线 ≥ range × `snowLineFrac`（Natural 0.72 / Arid 0.90 / Alpine 0.60 / Lush 0.80，决策 238）、
  沙顶 ≤ 0.12×range 且 ∈ [0.12, 3] m）；没有 UE 的图层权重
  贴图/笔刷层序，陡坡岩石与高处裸岩靠坡度/高度公式硬算，雪帽边缘因此偏软。
- 地形 Normal.w=0，不参与 SSAO；局部接触阴影留待后续。
- 大地形上限：`TerrainConfig::kMaxResolution = 1025`、`sizeX/Z ∈ (0, 16384]`（决策 238）；
  模板/编辑器默认 8192×8192 m / 1025×1025 / chunkGrid 1×1。1025 单块 3 LOD 的顶点/索引
  超出 `TerrainMeshArena`（1.1M 顶点 / 5.9M 索引）→ 日志 `[Terrain] chunk has no arena slice`，
  单块地形退化为 per-chunk 绘制、不合批。道路/河流/样条未做（用户取消）。
- 远裁剪面：`Scene::update` 每帧按地形包围盒放大 `cameraFarPlane`（`std::max(5000, farthest+256)`，
  `far>5000` 时 near = `clamp(far*2e-5, 0.1, 2)`），灯光簇 / 水面 / 角色射线都读
  `Scene::getCameraFarPlane()`；`shaders/water.vert` 在 `params2.x > 4032` 时把圆盘径向拉伸到
  远裁剪面，水面仍是单水平面网格、无分块。
- 高度场/网格：GPU compute `terrain_height.comp` 最高 1025×1025（`kMaxResolution` 同步），
  GPU 网格装配 `TerrainGpuMeshBuilder::supports()` 仍只接 chunkGrid 1×1；多 chunk 走 CPU builder。
  海岸线用 `radial += coastNoise * 0.20 * coastFade`（CPU/GPU 两份必须逐位一致）。
- 地形金标噪声：换 CC0 1024² 高对比扫描贴图后（决策 236），望向地面的机位（`0,3.6,-14,0,0`）在两次独立进程里 over8 0.43~0.57%、mean ≤ 0.16；根因是地形高度场/网格并行构建的 float 末位差被高频贴图放大（临时改回 256² 程序化贴图只有 0.0019%）。`tools/Golden.ps1` 已把 7 条 p9 手写用例与 `taa` 的 over8 阈值放宽到 1.5%（`motion` 5.0%），`view-depth` / `view-normals` 与仰望机位仍 0.000%；地形生成逐位确定性未做。地形片元 22 采样/px 让 `Geometry` pass 的 GPU 基线从 0.393 涨到 0.958 ms（预算 3.0 ms 的 32%）。见决策 237。
- G-Buffer Position 用 `R32G32B32A32_SFLOAT`（16 B/px）：绝对世界坐标在远距离需要 32F 精度，16F 会让 SSAO 在 |x|≈144 处产生黑色花瓣（见 pitfalls 坑 38）。这是显存/带宽换正确性的取舍。
- 地形高度场可由 GPU compute 生成；单 chunk 网格组装也在 GPU，但多 chunk
  仍由 CPU builder 生成。CPU 侧保留全分辨率 picking mirror 和 HeightField
  collision 源。B-07 已接入 kinematic 角色控制器与运行期雕刻：角色用局部包围盒
  + 双线性高度采样，笔刷只重建相交 chunk；但雕刻只改运行期 HeightField/Model，
  不写场景 JSON，Play 停止或保存重载会丢失；世界空间高度查询每次遍历地形实体。
- Transform/Bounds 字段已私有，setter / `markDirty()` 通过 owner callback
  自动通知 Scene，干净帧不做 Mesh/Bounds 扫描；`setPose()` 用于命令快照。
  `SpatialIndex` 增加 streaming chunk 的 XZ region bucket，但非 chunk 实体
  仍走统一网格；生产销毁统一走 `Scene::destroyEntity()`，独立命令栈自检
  的局部 registry 是唯一例外。地形实体只贡献一个总 AABB，chunk 剔除发生在
  GeometrySystem 子网格级。
- Scene 有 4 帧旧 Model 延迟回收队列；撤销历史仍会额外持有新旧 Model，
  历史上限 256 条，会占用显存。

## 迁移改造引入的子系统（M1）

- **音频**：无遮挡/混响、无多普勒、无总线、无流式解码；片段槽固定 32（超出会取模覆盖），
  片段必须整段在内存里。
- **手持物**：只有程序化立方体，没有骨骼动画与摆动；不参与阴影/反射；换成真武器资产需要
  `Device` 暴露 command pool。
- **3D 天空**：还没有真实远景资产（观感是一条地平线）；天空几何不参与阴影/反射/SSAO；
  `skyGeometry` 标记要单独写进 JSON，否则重新打开后天空退化成普通网格；`scale` 下限 0.001。
- **SSGI**：半分辨率、12 个固定螺旋样本，没有时域累积 —— 快速运镜时色偏会轻微跳动，静止时稳定；
只调制间接光（直接光与阴影不受影响），所以它解决的是「颜色不渗」，不是「接触阴影」；
依赖 G-Buffer 世界法线，法线为 0 的场景（见 tech-debt #37）会静默退化成不染色；
反射路径不做 SSGI（新填的 binding 2 是占位视图，`ssgiParams` 恒为 0）；
没有验证「红墙挨白墙」的强色对比场景（`Resources/` 下无材质颜色定义），现有读数只能说明它改变颜色，不能说明跨界渗透的强度。
- **回放**：只有角色步进是纯函数，音频/粒子/动画不参与；回放要求同一初始快照；哈希是
  FNV-1a，不是密码学哈希。
- **物理/碰撞**：手写扫掠盒而非刚体引擎；模型只用世界 AABB；角色互不阻挡；玻璃算实心。
- **整体搬到没有源码树的机器**：shader / 纹理 / glTF / 配置都能靠 `assetpath::resolve()`
  回溯到新位置（`--print-assets` 可核对三个根）。退出时的 VMA teardown 断言已修掉主要来源：
  视图扩展（`viewExtensions`）持有的分配过去不在 `~FirstApp` 的销毁序列里，现在由
  `IViewExtension::shutdown()` 收尾（[decisions](../10-architecture/decisions.md) 决策 210，
  `p7-visibility-*` 四条金标因此不再 `CAPTURE-FAIL`）。若再撞这条断言，按
  [troubleshooting](../40-build/troubleshooting.md) §3.2 的四条来源排查。

## 后处理体积（A4）覆盖范围

- 只覆盖 **bloom 强度 / 曝光 / 雾密度**三项。暗角不在内——引擎当前没有暗角参数（全仓 `vignette` 0 处），
  等暗角落地再进体积（决策 185）。
- 求值在 **CPU**、每帧一次，按相机位置决定权重：因此它是「相机所在体积」的效果，不会随逐像素位置变化，
  也不做体积相交/穿透的逐像素渐隐。盒体本身是轴对齐局部空间（可旋转），软边是三轴线性。
- 同一帧最多 8 个体积生效（`kMaxPostProcessVolumes`）；超出按组件遍历顺序丢弃，不告警。

## 材质实例（B10）覆盖范围

- 写时复制只发生在**编辑命令**（`SetMaterialCommand`）里；脚本/测试直接改 `MaterialComponent::material` 指向的对象，仍然是在改全局共享材质。
- 实例材质名形如 `M_Wood#inst3`；把字段改回和共享材质一致也不会自动合并回共享槽（一份实例一直占一个材质槽）。
- 实例覆盖**不写进场景文件**：`SceneSerializer` 仍只写 `material.name`，重开场景实例消失（B10 卡片「未覆盖」）。
- 贴图仍是共享的 `std::shared_ptr`：改实例的贴图引用不影响对方，但直接改贴图里的像素会两边一起变。
- 每个被覆盖的实体消耗 `DescriptorManager` 1024 个材质槽中的一个。

## 材质预览球（B16）覆盖范围

- 预览采样 `baseColorFactor / metallicFactor / roughnessFactor` 三个标量 + `albedoMap / normalMap / metallicRoughnessMap` 三张贴图（决策 222）；**emissive 与 AO 仍未接**，alphaMode/alphaCutoff 也不进预览。
- 贴图 UV 是球面等距映射（`u = 0.5 + atan2(n.x, n.z)/2π`、`v = acos(n.y)/π`），不是资产自带 UV —— 预览看的是「贴图有没有接上、颜色与法线对不对」，不是最终场景着色。
- 环境是写死的天空/地面渐变（当 IBL 替身），不跟随场景的 IBL/Skybox；同一材质在预览球和场景里不应期待同色。
- 着色走 CPU（128²，参数变化才重算），不是帧内 Pass；升级入口是 `MaterialPreviewSphere::renderPixels()`。
- 面板里的预览仍要先选中带材质的实体；自动化口径走早退 CLI `--material-preview-dump <out.png>`（纯 CPU 出图，取 `resources/Texture/` 的标准素材），它不走面板交互路径。
## 预设库资产（B21）覆盖范围

- 仓库里只有 `kind = scene` 的 7 条资产（光照 4 / 效果 3）。**材质预设**仍走 B10 的组件粘贴流程，
  没有做成 `kind = materials` 的资产文件。
- 预设只覆盖「场景设置实体上已经存在」的组件（`applySelected` 里 `hasComponent` 不过就跳过），
  所以一条光照预设在只剩 `scene.sun` 的场景里只会改太阳，不会把雾/云塞回来。
- `PresetLibrary::rescan` 只扫 `config/presets/` **这一层**，不递归：`config/presets/particles/*.json`
  是天气系统的粒子预设（`kind = particle`），不归预设面板管，也不会出现在列表里。
- 面板路径按 `<资源根>/../config/presets` 解析，从任意工作目录启动都指向同一份；但资产本身
  仍以「仓库内相对路径」组织，移动仓库需要一起动。

## 资产缩略图（B22）覆盖范围

- 只解析 **OBJ**（`tinyobj`，自动三角化）与 **glTF/GLB**（`tinygltf`，贴图解码被跳过，只用几何 + 平板着色）；
  FBX / USD / PLY 等扩展名走「按扩展名哈希出色块」的占位缩略图，不是真模型。
- 缩略图固定 64×64（`AssetThumbnailCache::kResolution`），模型用固定 3/4 视角 + 正交投影，
  **不按资产包围盒调相机**：细长或超大的资产（`Sponza.gltf` 这类整栋建筑）看起来会偏小。
- 磁盘缓存键含文件字节数与写时间，改文件自动失效；删掉 `.cache/thumbs` 只会在下次打开面板时重建。
- 首次滚动到某资产时有一次性解析开销（实测模型 1–30 ms，表见决策 213），面板是懒生成，不是启动时批量预热。
- 缩略图只服务编辑器（ImGui）路径；`--thumbnail-selftest` 是纯 CPU 数学，不建 GPU 资源。

## 天气（A20）覆盖范围

- 降水是"绕相机圆柱"里的程序化粒子（半径 4~14 米、高 18 米），不是与场景地形/遮挡求交的雨幕：室内、屋檐下、桥洞里照样下雨。要遮挡得等后续的粒子碰撞/遮挡改造（A8 只把外观参数外置成预设，不含碰撞）。
- 天气类效果金标（雨/雪/闪电/火星/烟）都由 `tools/Golden.ps1:143-152` 重定向到 `tools/scenes/weather/*.scene.json`，因为默认的 showcase 没有 `scene.weather` 组件 —— 忘了重定向就会得到 ON/OFF 逐字节相同的"空金标"（A8 加 embers/smoke 时踩过）。以后新增依赖场景组件的效果，注册表那两行之外还得改这段匹配式。
- 粒子预设文件在 `config/presets/particles/`，`PresetLibrary` 只扫 `config/presets` 与 `config/presets/components` 两级，所以这四套**不在编辑器预设面板里**（能改的是 json 文件本身）；要它们进面板得等 B15 粒子编辑器把「预设=组件块」的假设拆开。
- 萤火虫和天气共用 `ParticlePass::setExtraInstances()`：两者同时开会互相覆盖，最后调用的那个赢（要同时用就得给粒子批加"多来源通道"，属于后续改造）。
- 湿地只改 `lighting.frag` 里直接光的反照率与粗糙度（`albedo *= mix(1,0.68,wet)`、`roughness *= mix(1,0.35,wet)`），不改材质资产、不写环境反射探针 —— 湿的是"天光高光"，不是真实水面反射。
- 闪电是加在 ambient 上的脉冲（`ambient += flash * vec3(0.75,0.8,1.0) * 0.18`），没有阴影、没有分叉、不照亮体积雾。
- 帧率开销与构建配置强相关：Release `-10.2%`，Debug `-77%`（透明混合在 Debug 下未优化）。判据以 Release 为准。
- 粒子预设（A8，`config/presets/particles/*.json` + `r.weather.preset`）只换参数：雨 0.045 米直径拖 3 段尾、雪 0.09 米圆点、火星暖黄且 `fallSpeed` 为负（上升）、烟 0.70 米半透明大团。烟不是体积流体，是一堆贴脸 billboard 叠出的灰团，靠 `size`/`count`/`alpha` 硬凑；`r.weather.precip=0` 会立刻清空，没有"已发射粒子飘完"的生命周期；也没有逐粒子旋转、风场贴图或与地形的碰撞。
- NPR（A23）是最小侵入实现：toon 只量化 `CalcLightBRDF` 里的 `NdotL`，描边只是雾前的一次乘算。因此间接光（IBL/SSGI）不参与卡通化 —— 环境光远大于直射光的场景几乎看不出差别（默认 showcase 开/关 `mean|d|` 只有 1.41/255）；没有太阳强度 CVar，提高直射占比只能改场景的 `scene.environment.lightIntensity`；描边只看法线不连续，不看深度/物体 ID，天地交界与远近遮挡边也会被描。

- **离屏截图里没有天空**：showcase 和多数 probe 场景没有天空盒，背景是纯黑；`scene.fog` 的雾色从环境图地平线采样，于是也是黑的 —— 距离雾的表现是「远处压黑」而不是「发白」。也因此**只把雾色乘相函数看不出任何变化**：A5 的相函数同时作用到太阳方向内散射上才可观测（决策 191）。
- **`--camera` 的顺序是 `x,y,z,pitch,yaw`，且 pitch 正值向下**：pitch=180 等于正下方俯视（此时 yaw 完全等价，换 yaw 出图一模一样）；pitch 取负值是抬头看天，在没有天空盒的场景里就是纯黑。定位新机位先小角度试拍两张，别把「黑屏」当成渲染回归。
- **接触阴影（A9）只调制环境项**：AO 图在 `lighting.frag` 里只乘 `ambient`，所以接缝压暗天生偏弱
  （默认 0.5 m / 强度 1.0 时物体区 mean 只有 +0.55 灰阶、最大 +44，远处地面与天空纹丝不动）。
  要做出更硬的接缝，得把遮蔽乘到整条辐照度上 —— 那是 A16（GTAO）的范围。
  另：屏幕空间 marched 路线已证伪，过程与读数在 `docs/40-build/troubleshooting.md` §4.15。
- **GTAO（A16）仍只调制环境项，且地平线搜索是单层深度**：AO 图在 `lighting.frag` 里只乘 `ambient`，
  所以它压不暗直射光下的接缝（那是 A9 接触阴影在同一张图里补的短半径那层）；地平线只看一层深度、
  没有厚度启发，挡在后面的薄板会贡献过强遮蔽。方向 6 × 步数 6 依赖 TAA 收敛，`r.render.noTaa=true`
  时能看到方向性噪声（AO 高频噪声 PSNR 43.1 dB 是开着 TAA 的量级，关掉会掉）。
  强度默认 0.7 是为对齐旧核均值做的校准，不是"物理正确值"—— 想更暗直接调 `r.gtao.strength`。

## 镜头效果（A6）覆盖范围

- 暗角是**圆形**径向渐变（`length(uv - 0.5) * 1.414`），没有按宽高比做椭圆校正：16:9 画面上左右两侧的衰减比上下慢，广角镜头那种"四角一起压"的观感只在接近方形的画布里准确。
- 色差只对 R 与 B 各取一次额外采样（`offset = c * (k * r)`），是**径向色散**的近似，不是光谱型 PSF：没有紫边、没有按波长分 3 段以上的分离，画面中心的分离量恒为 0（`r < 1e-5` 时直接返回原色）。
- 脏镜头是两倍频值噪声（`LensValueNoise`）乘一层暖色，**不依赖污渍贴图资产**，也不随光圈/焦距/相机朝向变化：它是"镜头脏了"的符号，不是真实光学污渍；强度上限 1.0 时遮罩峰值约 0.75，再往上只是整体发灰。
- 三者都作用在**色调映射之后的显示域**（色差除外，它在 `GradeHdr` 之前做采样偏移），所以 HDR 亮度越高，暗角与脏镜头的压暗看起来越"实"——不像真实镜头那样在 HDR 域线性衰减。
- 镜头效果与 A19 屏幕扭曲是两回事：A6 是**着色**修饰（不改采样几何），A19 才是 UV 位移；两者都在 `present.frag` 里，但 A6 的三段在 `pc.debugView < 0.5` 时才生效，调试视图（法线/AO/深度/线框）下不可见。
- UI 面板只暴露 `r.lens.*` 三个滑杆（后处理面板），脏镜头的噪声频率、色差的径向指数都是**硬编码**，调不了；也没有"预设"（雾/天气那样的一键组合）——要做需要 A20/B21 那种预设库接入。

## 大气 LUT（A15）覆盖范围

- 只在**背景像素**上生效：G-Buffer 里 `pbr.a == 0` 的像素（没被任何几何写过）才会换色。被几何遮住的天空、以及 `skybox_mrt.frag` 那条没有被照明读取的路径都拿不到大气色（这条路径为什么不通见决策 196 的三条证伪）。
- 观测高度固定 800 m（`lighting.frag` 里 `origin = vec3(cameraWorld.x, kAtmoPlanetRadius + 800.0, cameraWorld.z)`），相机在场景里上下移动**不会**改变天空颜色；这是刻意的（场景 `y` 是米级摆放高度，直接当海拔会让整层大气都变成地平线那种红）。
- 只有单次散射（16 步）+ 一张经验多重散射表：没有臭氧吸收、没有地面反弹、没有多重散射的逐次积分，早晚的天顶色会比参考实现偏灰。
- LUT 的色相被 `kAtmoSkyGain = 1.0` 直接乘出来，**不参与光照**：它不改 albedo/IBL/阴影，只替换背景颜色，所以物体边缘不会因为大气色而与天空"对不上"——反过来也不会有大气透视（远处物体不会变蓝变淡），那是 A5 雾的职责。
- 太阳强度缩放（`r.atmosphere.sunScale`，0..100）是**线性亮度旋钮**，不是物理量；默认 1.0 时正午天空接近中性灰（`showcase` 实测 `CCT ≈ 6050K`），想要蓝天要把它调到 2–4。
- 两张表由 CPU 一次性烘好（`src/Render/Atmosphere.cpp`），**不随太阳位置重烘**：`sunScale` 之外的参数（瑞利/米氏系数、行星半径、标尺高度）全是编译期常量，改参数要重编译。


## 反射探头（B18）覆盖范围

- 探头立方体固定 `256×256`、只有 1 级 mip，镜面里能看到明显的方块过渡（金属球上尤其清楚）。
- 捕获态的天空是"按面朝向采全局预过滤立方体"的单色近似：6 个面 6 个平色，球面上是硬边过渡，
  不是真实天空。根因是 G-Buffer 里没有天空几何（主视角的天空由另一条通道画）。
- 同一时刻只有一个探头生效：`ReflectionPass` 保存"最近一次捕获"的立方体与位置，多探头互相覆盖。
- 探头捕获在第 24 帧之后才开始（等相机与资源稳定），捕获完成前 `r.probe.radius` 不影响画面。

## 相机书签（B6）覆盖范围

- **只存位姿**：`{name, position, rotation, fovDegrees}`，不存时间、不存天气/预设、不存场景路径。书签是「相机在哪」，不是「此刻的整个工程」。
- **回放是瞬时的**：没有插值/过渡选项。回放会置 `hasPreviousViewProjection = false`（按剪辑处理），所以运动模糊与 TAA 不会拖影。
- **编辑器里回放会有一两帧残影**：编辑器侧没有清 TAA 历史的接口（`EditorContext` 不暴露 TAA Pass），瞬移视角后视口会抖一两帧。命令行 `--bookmark` 回放没有这个现象（`Application` 直接改 `hasPreviousViewProjection`）。
- **编辑器只能存和放，不能删**：删除走 `CameraBookmarks::remove()` 或直接改 `config/camera-bookmarks.json`；菜单还没有删除入口。
- **rotation 单位跟着 `setEuler()` 走**：存和放都是原值，不做度/弧度换算 —— 与 `--camera` 的 pitch/yaw 同一种「原样透传」约定。手改文件时照抄 `--camera` 的数字即可。
- **判据要用退化项关掉的截图**：TAA/SSAO 开着时同参数两次运行就差 `max = 8`，`BookmarkCheck.ps1` 因此固定加 `--set r.render.noTaa=true --set r.render.noSsao=true`。

### 性能折线图（B7）

- **没有 `--gpu-timing` 就没有曲线**：`gpu.<Pass>` 条目只在 `--gpu-timing` 打开时产生，曲线缓冲也就只在那个时候有样本。面板上写的是 `no GPU pass samples: start with --gpu-timing to collect (B7)`，不做假的空曲线。
- **窗口只有 240 帧**：约 4 秒（60 fps）。更长的抖动周期（例如 5 秒一次的资源重建）看不全；要长历史就自己存 `stats_plot.csv`（`--stats-plot-export`），它是全量逐帧导出的。
- **曲线只画 GPU Pass**：`gpu.*` 之外的条目（`scene.update.ms`、`frame.cpuMs` 等）不进曲线，因为它们的单位/量级不同，混在一张图上纵轴就没意义了。
- **预算线只对登记过的 Pass 存在**：`EffectRegistry` 里没有预算的 Pass 按窗口峰值撑纵轴，不画线。

### 变换工装（B4）

- **旋转的默认坐标系变了**：B4 之后旋转/缩放默认绕**世界**轴（以前固定绕局部轴）。老用户第一下会觉得转的方向变了，点工具栏「局部」即可恢复原来的手感。
- **世界坐标下的旋转是"绕世界轴"**：物体自己的朝向会跟着变化，所以连续绕世界 X 转 90 度两次，物体的"上"会指向不同的世界方向 —— 这是坐标系的定义，不是 bug。摆姿势请切局部。
- **吸附步长被夹取**：`config/editor.json` 里手改的 `gizmoSnap` 会被夹到 `1e-3..10`（角度 `1..90`）；夹取发生在读盘时，写回时会变成夹取后的值。
- **多选只有 Ctrl+点击**：没有框选（rubber band），也没有"Shift+点击选择范围"。多选在 Hierarchy 与视口两侧都能做。

### 地形笔刷（B17）

- **绘材质不写盘**：`TerrainComponent::paintEdits` 只在内存里，`terrainSculpt` JSON 仍然只存 `indices`/`heights`。重开场景、或对同一块地形 `regenerateTerrain`，画笔颜色就没了。
- **画过的地方走 CPU 网格**：GPU 网格通路（`shaders/terrain_mesh.comp`）不读 paint 掩码，所以 `buildTerrainModelFromHeightField` 见到 `heightField->hasPaint()` 就退回 CPU 装配。33x33 无感，257x257 会多出几十毫秒。
- **一次笔画 = 一条撤销记录**：拖动过程中的中间态不进撤销栈，抬笔才合成 `TerrainBrushCommand`。想精细控制就多点几次，别指望"每帧一格撤销"。
- **空处落笔不进撤销栈**：`TerrainBrushStroke::end()` 在 `after == before` 时返回 `nullptr`，避免"点了下空地，撤销栈多一条空记录"。
- **falloff 只改内圈分布**：曲线不影响半径 —— `normalizedDistance >= 1` 一律返回 0，改的是"中心多重、边缘多轻"。
- **颜色写死**：`kTerrainPaintColor = (0.62, 0.28, 0.22)` 在 `src/Terrain/TerrainMeshBuilder.cpp`，没有面板入口；要换颜色改常量。

- **B15 粒子曲线**：渐变与尺寸曲线各只有 4 个定长停靠点（没有 N 点曲线编辑器），
  只覆盖颜色与尺寸，不影响速度/旋转；预设按 B21 的组件记录整条存取，
  因此粒子的 `texture` 属性也会一起写进预设 JSON。

## 统计面板（B23）覆盖范围

- 「对象」= 场景实体数（`Scene::entityCount()`），不是可见对象数 —— 被视锥剔除的实体照样计数，
  要和 `draw.calls` 一起读才有意义。
- per-Pass 那一列只覆盖**发 `.cpuMs` 的 Pass**。基础设施 Pass（Geometry / Shadow /
  TerrainGpuSelection / SSAOBlur / Glass / Particle / PresentTransition / frame）没有效果预算，
  面板显示灰 `n/a`；`over budget N / M` 的 M 只数有效果条目的行。
- `avg ms` 是注册表的跨帧 EMA（α = 1/8），`peak ms` 是自 `reset()` 起最大值；两者都不代表
  「最后一帧」。要看单帧请用 `--gpu-timing-csv`。
- 编辑器里面板显示的是**上一帧**的完成统计（`displayTelemetry`），比视口落后一帧，这是有意为之。
- 面板按 4 Hz 刷新（250 ms 节流），状态栏每帧更新；两者读同一个 `frametiming::current()`
  （注册表 EMA），所以数字只差一个刷新周期，不是两套来源。

## 决策编号漂移（`decisions.md`）

- `docs/10-architecture/decisions.md` 里编号 **186 / 192 / 193 / 194 / 196 / 197** 各出现两次（第二次在 1603 行起的批次，是 151 之后的补写），且编号 **169 / 203 / 210 / 211 / 212** 不存在。
- 未重编号：引用号散在文档与代码注释里，重排会静默改义。引用这些号时以相邻标题为准。
- `tools/RepoGuards.ps1` 的 Rule 5 只接受这份已知重复集（`$knownDupes = "186,192,193,194,196,197"`），出现新的重复会 FAIL。

## 地形瓦片四叉树（决策 251）

- `TerrainTileSystem` 只支持单地形实体；瓦片网格与 AABB 为地形局部坐标，选择/绘制/阴影/反射都必须带地形世界矩阵（非均匀缩放时法线矩阵不精确）。
- 3 级瓦片（`kTileCells=64` 基格，LOD0/1/2 = 512/1024/2048 m）全驻留：8192 m 地形 336 瓦片 / 1,448,272 顶点 / 8,343,552 索引 / 92.6 MB VRAM；首帧或地形签名/世界矩阵变化时同步重建（有磁盘缓存 `.cache/terrain_tiles/` 也约 1.16 s）。
- LOD 按相机到瓦片 AABB 距离 + 15% 滞后（约 380 m / 1200 m 两档，再乘 `lodDistanceScale`），不是屏幕误差度量，也不按视锥细化；瓦片边界永远满分辨率，相邻层拓扑一致故无运行时缝合。
- 三角形已从 2.82M 降到 0.41M，但默认相机 `Geometry` 仍约 7.5 ms（主要来自地形逐像素着色与带宽），`PlanarReflection.GBuffer` 约 2.45 ms；后续可继续简化地形着色或降低反射频率/分辨率。
- `--terrain-test` 会关闭瓦片路径走旧单块 GPU selection；关停时偶发退出码 `-1073741819`/`-1073740791` 在本轮之前已存在（旧路径同样复现），与瓦片无直接关系，尚未定位。

## 池塘水面渲染（决策 253 / 254 / 255）

- 岸线形状（决策 256）：盆地外轮廓是 56 条射线在 `findBasins` 里的等值线，水位被压到最低岸脊（溢流口）
  以下后仍由同一组 56 射线给出，没有做岸线平滑 / 细分；方形像素俯视时边缘仍能看出 56 边形折线。极小 / 极浅
  水洼（深度 0.43 m 起）岸缘浅水带在陡坡处会压缩成一两条像素宽的亮绿细线（`smoothstep(0, 0.07, thickness)` 的
  岸缘散射色），不是几何破面。

- 混合反射（决策 254）：平面反射同一时刻只有一张、一个镜面水位 —— 跟随相机附近（`selectMirrorLevel`：`reach = radius * 1.6 + 70 m`、得分 `dist - radius`）最近的那口池塘；同屏其余池塘退回环境图 + SSR（半分辨率场景副本、最多 32 步、无 mip 链、4 点邻域平均柔化）：屏幕外内容不在倒影里。镜面水位切换时该池可能沿用上一帧反射图直到下一帧刷新（`0.08 m` 容差门控）。
- 平面反射图 0.35× 分辨率、每 2 帧刷新（决策 252/254）：近看掠射角倒影偏软、快速转头滞后 1 帧；反射模糊靠 `textureGrad` 梯度偏移（反射色目标无 mip 链），高粗糙度远处细节仍偏锐。海面与池塘共用这条通道：池塘占用镜面水位的帧，海面自动退回 SSR（`|getMirrorLevel() - waterLevel| < 0.08` 门控）。
- 水色（`scene.ponds.shallowColor/deepColor`）是显示色：先 `pow(c, 2.2)` 解码再乘经验散射增益（`shallowLin * 0.60`、`deepLin * 5.5`，决策 254），不是物理单位。
- 折射只在半分辨率副本上做 ±3.5% 屏幕空间偏移，底床判定依赖 G-Buffer 位置缓冲；水下视角只显示带吸收的深色玻璃。
- 岸线泡沫 / 沙泥底床按厚度阈值（0.07 m / 0.12–0.60 m）切换，极陡岸（水平厚度变化快于 7 cm/像素）时过渡带可能只有一两个像素宽。
- 反射通道自建 Set 0 的 binding 22（天空球贴图）与 `viewOverride.globalSet` 绑定曾出错（决策 255）：反射里的天空是所有后续天空贴图问题的第一排查点。

## 局部气候带（决策 257）

- 同一时刻只应用权重最高的一个区域，多区域重叠不叠加；权重仅按相机位置在盒体 + `blendRadius` 内线性变化，不是体积积分。
- 每帧调一次 `scene->syncSceneSettings()` 重置并回写 26 个场景组件，换取基线干净；组件数量级的 CPU 开销，非零但很小。
- 雪湖的白色地形来自海拔雪线（约 y≈444 以上），气候带不改地形反照率；低于雪线的区域套用「冬日雪湖」只有冷光 / 阴云 / 飘雪而没有积雪地面。
- 天气降水仍是跟随相机的 billboard 粒子；气候带只覆盖氛围参数，不裁剪区域外粒子。
- 预设为 C++ 硬编码（`src/Render/ClimateZone.cpp` 的 `climatePresetState`），上限 8 个区域（`kMaxClimateZones`）。

## 生灵与玩法（决策 258）

- 生灵为程序化低模，无骨骼 / 物理 / 碰撞 / 阴影：鱼群只在相机 85 m 内最近的 10 个湖、飞鸟在 340 m 内 4 群、野兔 / 鹿按 64 m / 128 m 格在 150 m 内生成，相机离开即消失。
- 鱼群不贴底床游动，只在浅水层环形轨迹上移动；池水不写深度，鱼的可见性依赖深度测试与底床距离（鱼始终比底床更近）。
- 探索进度（24 个自然光点、3 个气候带探访、5 类生灵图鉴）只在本次运行模式会话内有效，按 F8 退出再进入会重置，不写存档。
- 收集点只按距离触发（2.4 m 自动拾取），没有交互键、音效与奖励动画；三项全部达成后只在 HUD 显示完成文案。
- 运行模式下暂时隐藏除 Viewport 外的编辑器面板，退出时恢复；CVar `r.gameplay.enabled`（默认 true）只关闭玩法逻辑（光点 / 拾取 / 探访 / 图鉴 / HUD），不关闭生灵生成。

## 高清生灵资产与动作（决策 259）

- 模型与动作由 `tools/blender/build_fauna.py` 离线生成并提交为二进制 `Resources/Fauna/fauna.bin`（11.35 MB）；改模型 / 动作需重新运行 Blender 脚本，运行时不做程序化重建。
- 蒙皮权重是离线按骨段距离衰减生成的近似值；每物种 4 段循环动作（鱼：巡游 / 冲刺 / 悬停 / 转向；鸟：振翅 / 滑翔 / 快振翅 / 侧滑；兔：蹲坐 / 跳跃 / 啃食 / 警戒；鹿：吃草 / 行走 / 警觉 / 奔跑），没有根运动位移，没有与地形 / 水面的碰撞，鱼仍不贴底床游动。
- `fauna.bin` 缺失时自动回退到 `FaunaGenerator` 程序化低模（可用但较粗糙），日志 `[Fauna] high-detail assets unavailable`。

## 枪战模组（决策 260）

- 玩家模型是 `Resources/Models/Character/Hero.glb`（Quaternius Superhero_Male + UAL1/UAL2，CC0，67 clip，21 MB，只有一套男性体型 / 无换装），敌兵仍用 `Resources/Models/Character/Soldier.glb`（49 骨、4 clip）；敌兵手臂按玩家当帧手臂骨世界朝向重定向（同一姿势在两套骨架上等价），敌兵不会互相碰撞、也会穿过植被（只避开池塘水面与散石碰撞盒不作用于敌兵）。
- 持枪默认第一人称 CF 式（`r.combat.firstPerson=1`，右键铁瞄、`adsFovScale` 收放视野），`V` 或 `r.combat.firstPerson=0` 切第三人称越肩。第一人称已改用玩家 `Hero.glb` 自己的双臂（修正二十）：与第三人称共用同一套握持手目标（扳机手 `pT/fT/palmR/triggerContact`、支撑手 `pS/fS/grip/supportCenter`）与 `Combat::solvePlayerArms` 两骨 IK，`firstPersonFlag` 只决定肘极点与支撑手可达性（沿护木轴滑动），铁瞄时换弹 / 拉栓的手部动作按 `handActK = 1 − 0.92·aimBlend` 收到 8% 以免遮住铁瞄；`arms_wrad.glb` 资产仍在仓库但已无代码引用（闲置），第一人称仍看不到角色躯干 / 腿。第三人称是两骨解析 IK（`Combat::solvePlayerArms` 写回 `Model::mutablePosedSkeletonNodes()` 后 `rebuildSkinnedPose()`）：`Soldier.glb` 用 `mixamorig:LeftArm/LeftForeArm/LeftHand` 作扳机手、`Right*` 作托前手；`Hero.glb`（修正十六）因 glTF 镜像渲染，扳机手 = 画面右侧的 `upperarm_l/lowerarm_l/hand_l`、托前手 = `_r` 链。枪以扳机侧肩关节为锚点在 `low / hold / aim` 三姿态间混合，手腕目标按枪身实际朝向（`gunFwdWorld / gunUpWorld / gunRightWorld`）偏移，不再扛肩。
- 持枪动作是**程序化动画层**（渲染帧动画重采样、步伐摆动、落地下沉、呼吸、转头滞后、后坐、栓动拉栓、换弹托手位、切枪、冲刺收枪），没有关键帧美术动画：换弹不会真抽插弹匣、拉栓 / 换弹手指不开合、无待机检视动画；手臂 IK 只写骨骼旋转不缩骨（Hero 上臂 0.28 m + 前臂 0.25 m，够不到时按可达性回拉枪体 / 滑动支撑手）。
- 弹道是即时射线（球体头 / 胸 / 腿 + `Scene::traceRay` 的 Terrain | Voxel | Model | Rock），不含植被与模型网格；无穿透、无弹丸飞行时间、无抛壳碰撞、无音效。
- 6 把枪的伤害 / 射速 / 散布 / 后坐力 / 弹匣是按 HL2 对应武器类的相对定位手工搬来的近似值（见 `docs/30-systems/combat.md` 第 3 节），并非逐项等于 Source SDK 数值；除 `handRight/handUp/handForward/adsFovScale/boltCycle` 外没有每把枪单独的持枪姿态表。
- 枪械模型以「包围盒中心」作为握持锚点（`WeaponRuntime::centerLocal`，模型空间未对齐；`muzzleAim = align * muzzleLocal` 为对齐后枪口偏移），这是对任意 GLB 的通用近似：非对称枪械（如无托 / 带脚架）握点不一定正好在扳机处，需要手调每把枪的 `handRight/handUp/handForward`；第三人称受臂长限制（Soldier 0.473 m / Hero 0.495 m，`armReach = 0.92*(上臂+前臂)`），每次解 IK 前用肩关节蒙皮后世界位置做可达性回收：扳机手够不到时把整把枪沿 `gunFwdWorld` 往后拉（Hero 低姿 / 就绪下杆长枪不再触发），托前手够不到只把该手腕夹到臂展球面（长枪 Kar98k / M1 / Mosin 低姿时支撑手因此只能落在机匣 / 中段，距护木差 4~22 cm）；第一 / 第三人称共用同一套手目标与 IK（修正二十）；第一人称腰射长枪时扳机手在画面下缘外。
- 生命 / 击杀 / 得分 / 波次只在本次运行模式会话内有效，F8 退出再进入即重置；`r.combat.enabled=0` 时退回探索玩法（光点 / 图鉴 HUD）。
- 铁瞄对齐靠 `kSightTable` 手工标定 6 把枪的 `rear / front`（瞄准空间坐标，从 GLB 顶点云离线量出；MP40 后照门缺口只有约 1~2 mm 宽、Mosin 照门 V 缺耳在 0.15 m 外只有约 25 px 高），换枪或换模型要重新标定，否则退回「中线前后段最高点」自动估计，瞄具多半对不准。瞄准（`aimBlend→1`）时拉栓 / 换弹 / 切枪 / 冲刺的旋转与位移被 `actAtten = 1 - 0.90*aimBlend` 压到 10%、呼吸 / 步伐平移到 `swayPosAtten = 1 - 0.94*aimBlend` 的 6%，即瞄准时这些动作只剩轻微晃动；`aimBlend` 从 0 过渡到 1 的过程中枪身从腰射位 / 越肩位平滑收到 `adsLocal`，过渡期间瞄具仍会扫过画面。
- 修正十一（铁瞄近裁 + `kSightTable`）与修正十二（两处标定修正 + 瞄准时动作层衰减）见 `docs/30-systems/combat.md` 第 4.11 / 4.12 节；修正十六（Hero 第三人称左右手绑反 + 锚点 / 可达性 / 枪管方向）见第 4.16 节，肘部极点是固定向量、没有手臂自碰撞，长枪低姿支撑手够不到前护木。
