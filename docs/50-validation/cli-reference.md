---
id: validation/cli-reference
title: 命令行参数全表
type: validation
scope: main.cpp、src/Core/CliCatalog.cpp
read-when: 加/改命令行参数、写自动化脚本、或不确定某个 flag 的行为
size: ~250 行
updated: 2026-12-15
---

# 命令行参数全表

## 1. 运行模式

| 参数 | 行为 |
|---|---|
| （无） | 正常窗口运行，关窗退出 |
| `--selftest [N]` | 无交互跑 N 帧（默认 600）后退出 |
| `--jobtest` | 只测 CPU JobSystem，**不创建 Vulkan 窗口** |
| `--config-test` | 配置迁移/保护自检，不建窗口 |
| `--build-info` | 打印能力清单后退出，不建窗口 |
| `--diagnostics-test [path]` | 诊断管线自检（合成消息 -> 计数 + JSONL），不建窗口 |
| `--subresource-error-test` | 期望 RenderGraph **拒绝**写 mip0 后读 mip1 |
| `--device-fault-test` | `VK_EXT_device_fault` 能力自检 |
| `--handle-test` | 实体句柄契约自检（失效、索引复用升版本），不建窗口 |
| `--trace-test` | 射线契约（TraceRay/TraceResult/TraceFilter）自检，不建窗口 |
| `--gltf-node-test` | glTF 节点树（父子链合成、TRS 顺序）自检，不建窗口 |
| `--pack-test` | `.tpack` 资产包契约自检（格式、16B 对齐、后缀查找、挂载），不建窗口 |
| `--pack-build <dir> <out>` | 把目录递归打成 `.tpack` 资产包后退出 |
| `--material-json-test` | 材质 JSON 只存非默认字段的契约自检，不建窗口 |
| `--terrain-sculpt-test` | 地形雕刻差分与存档往返自检，不建窗口 |
| `--texture-budget-test` | 纹理预算降级策略自检，不建窗口 |
| `--tick-test` | 固定步长模拟时钟契约（60Hz、护栏、跳跃锁存、重放一致性）自检，不建窗口 |
| `--render-interp-test` | 渲染插值（TRS 分解 + slerp + 退化回退）契约自检，不建窗口 |
| `--particle-bench` | 粒子上限（16384）下的模拟耗时测量，打印 `[Particle] bench PASS`，不建窗口 |
| `--audio-test` | 音频混音器契约自检（声部池、抢占无爆音、限幅、WAV 往返），不建窗口、不需要声卡 |
| `--audio-play` | 打开声卡播 2s/440Hz 测试音并校验 `played/active/peak`；**需要音频设备**，不放进 Validate |
| `--audio-spatial-test` | 3D 音源空间参数（距离衰减、边界淡出、声像、远处低通）契约自检，不建窗口、不需要声卡 |
| `--replay-test` | 角色步进纯函数（60/144Hz 逐 tick 哈希一致）与输入录制/回放一致性自检，不建窗口 |
| `--viewmodel-test` | 手持物投影/偏移矩阵契约自检（6 组，含 +z 朝前约定与 TRS 顺序），不建窗口 |
| `--sky3d-test` | 3D 天空盒的相机/缩微矩阵自检（不需要 Vulkan / 窗口） |
| `--character-collision-test` | 角色扫掠盒 / 滑动 / 上台阶契约自检（不需要 Vulkan / 窗口） |
| `--hidden` | 不创建可见窗口；自检/截图/回归这类无人值守运行**默认开启**。窗口仍有真实客户区尺寸，交换链、渲染与截图不受影响 |
| `--minimized` | 启动后最小化窗口（先隐藏创建，渲染器就绪后再 `glfwShowWindow` + `glfwIconifyWindow`，避免启动瞬间抢焦点）；最小化会命中 `handleWindowMaintenance()` 的跳过分支、不出帧，只适合看日志。与自检/截图等无人值守运行组合时自动退化为 `--hidden` |
| `--visible` | 强制显示窗口，覆盖 `--hidden` 的默认行为（交互调试 / RenderDoc 抓帧时用） |
| `--editor` | 以场景编辑器模式启动；`TinyEditor.exe` 默认开启，`TinyEngine.exe` 需显式传 |
| `--runtime-mode` | 编辑器启动后直接进入运行模式（第三人称角色 + 动画）；仅编辑器构建有效，普通渲染开关不变 |

## 2. Pass 开关与场景

| 参数 | 作用 |
|---|---|
| `--no-bloom` | 关闭 Bloom（自检与普通运行均可） |
| `--no-ssao` | 关闭 SSAO |
| `--vsm` | 方向光阴影走虚拟阴影图（P4-6；四级 clipmap 页表采样，覆盖 ±153.6 米）。P4-4e 起就是默认路径，显式传只是把意图写清楚 |
| `--no-vsm` | 阴影回退到 CSM（VSM 关掉、CSM 自动重新打开）；P4 验收后保留 3 个版本的回退通道 |
| `--no-shadows` | 关闭方向光阴影（P4-4e 起默认由 VSM 承担；传这个连图集都不建、阴影 Pass 不跑，排查 / 对比用。强度见 `lighting.shadows.strength`） |
| `--no-csm` | 停掉方向光级联的绘制（P4-4e 起默认就不画了），用于单独量 CSM 那一段的阴影 Pass 时间（配合 `--gpu-timing-csv` 或 `--stats-shadow-timing`）。**只用于计时**：P4-4c / P4-4d 之后 VSM 已覆盖外部实例与 ±153.6 米，画面差异只剩更远处与 CSM 多级联的软化细节 |
| `--no-water` | 关闭水面；Water / PlanarReflection / SSR Pass 都不注册（只在场景有地形/体素块时才可能注册） |
| `--no-ssr` | 关闭水面近场屏幕空间反射；SSR Pass 不注册，水面回退平面反射/环境图，日志 `ssr=0` |
| `--voxel-world [r]` | 启动时生成方块体素世界（32³ chunk，半径 r = 1..12，默认 1（异步构建，逐帧上传）），相机自动摆到上方 |
| `--voxel-glass-demo` | 配合 `--voxel-world`：在体素世界里摆交叉玻璃墙 + 近景相机（V-01 透明排序目测/回归）；单独使用会被忽略并打印提示 |
| `--particle-demo` | 空场景创建一个粒子喷泉（rate=220、max=1500，贴图 `Particles/Kenney/fire_01.png`），相机自动取景；配合 `--empty-scene --selftest` / `--screenshot` 做粒子截图与回归 |
| `--cloud-demo` | 空场景创建或启用 `scene.clouds`，设 coverage=.55、base=200、thickness=120、steps=56，相机放到 (0,35,80)、pitch=-7°；配合 `--empty-scene --selftest` / `--screenshot` 做体积云截图与回归 |
| `--fog-demo` | 空场景创建一个局部雾盒（`effects.fogVolume`，density=0.045、steps=24、组件 center=(-6,10,-10)、size=30x10x36、rotation=0），相机放到 (0,18,28)、pitch=-8°；建议配合 `--streaming-world 3`，否则没有地形可衬托。演示实体的 Transform 保持单位变换，盒体完全由组件 placement 定义 |
| `--gpu-scene` | 忽略实例阈值，强制走 GPU 驱动提交（配合 `gpuSceneMinInstances` 默认 256） |
| `--no-gpu-scene` | 关闭 GPU 驱动提交，完全回退 CPU 逐子网格路径 |
| `--no-merged-buffers` | 整条 GPU 批退回 CPU 逐子网格路径（跨模型 single draw 依赖合并缓冲） |
| `--no-hiz` | 兼容 no-op：Hi-Z 金字塔与遮挡剔除已于决策 109 删除，剔除只剩视锥与屏幕误差两级 |
| `--no-terrain-batch` | 关闭地形多 chunk 合批，回退到逐 chunk 绑定 + 逐 chunk `drawIndexedIndirectCount` |
| `--gpu-scene-min-px <px>` | 屏幕空间误差剔除阈值（像素）；投影包围球半径小于它就直接剔除，0 = 关闭 |
| `--gpu-scene-external <n>` | 调试注入：复制第一个可批子网格 n 份当外部实例（粒子/体素替身），验证共用分组与单条提交 |
| `--streaming-world [radius]` | 创建流送世界（chunk 32 / 33x33 / 3 级 LOD），半径 1~24（F2-h 起 int64 chunk 坐标），每帧最多 4 个 chunk |
| `--streaming-fly [speed]` | 相机沿 +X 直线巡航（默认 12 单位/秒，`--streaming-fly-radius` 控制摆幅），用来验证 chunk 的加载与卸载 |
| `--streaming-fly-radius <r>` | 巡航摆幅半径，默认 220；`--origin-threshold` 小于它时更容易触发 rebase |
| `--origin-threshold <units>` | 浮动原点阈值（默认 1024）：相机局部水平距离超过它就 rebase 一次 |
| `--no-origin-rebase` | 关闭浮动原点；相机走远后局部坐标会一直变大（用来做对照） |
| `--streaming-budget <ms>` | 每帧流送生成预算（默认 2 ms）；超预算时本帧不再发起新 chunk，避免慢帧雪崩 |
| `--update-profile` | 让 `Scene::update()` 分段计时，每 60 帧打印 `[Update] avg us | genPoll= streaming= world= spatial= visibility= | maxTotal=`；关闭时零开销（只在自检/调优时开） |
| `--texture-budget <MB>` | 纹理显存预算（0 = 不限制，默认不限制）。超限时该张纹理先丢 mip 链（-25%），仍放不下就逐级减半分辨率（每级 -75%，最小 64×64），日志 `[Texture] 预算降级 A -> B`；`--selftest` 结束会打印 `[Texture] budget used=... peak=... limit=... textures=N` |
| `--render-scale F` | 动态分辨率倍率 0.25~1.0 |
| `--resize-test` | 自检中连续缩放、切动态分辨率、最小化/恢复 |
| `--material-stress` | 反复分配/延迟归还材质槽位 |
| `--compute-test` | 启用 compute probe（默认关闭） |
| `--cross-queue-test` | 启用跨队列双方向探针 |
| `--subresource-test` | 启用子资源正向探针 |
| `--sun-demo` | 启用太阳盘与镜头光晕（建议配 `--streaming-world`） |
| `--vegetation-demo` | 在地形上种草与树，相机贴近地面（建议配 `--streaming-world 3`） |

## 3. 调试 / 剖析（默认全关）

| 参数 | 作用 | 关闭时成本 |
|---|---|---|
| `--gpu-timing` | 每 pass GPU 计时 | 0 分配、0 命令 |
| `--gpu-timing-csv <path>` | 指定 CSV 路径（隐含 `--gpu-timing`，默认 `gpu_timing.csv`） | 同上 |
| `--validation-features <list>` | `bp` / `sync` / `printf` / `gpuav`，逗号分隔或 `all` | 0 |
| `--validation-jsonl <path>` | 验证层消息写 JSONL（默认不落盘） | 0 |
| `--screenshot <path>` | 目标帧截图写 PNG | 0（不建 readback buffer） |
| `--screenshot-frame <n>` | 指定帧号（隐含 `--screenshot`） | 同上 |
| `--screenshot-viewport` | 截图拍编辑器离屏视口（纯 3D，不含 UI）；需配合 `--editor` | 0 |
| `--empty-scene` | 不加载 Sponza / 天空盒，只留相机（调试单物体交互） | 0 |
| `--scene <path>` | 用 `.scene.json` 替换默认内容（与编辑器里打开场景同一套 `SceneSerializer`）。阴影 / 材质这类需要“看得见受光面”的画质验证靠它造可控场景；路径相对仓库根或绝对路径均可 | 0（不传时行为不变）；仓库自带 `Resources/Scenes/qa-shadow.scene.json`（刀片阵列）与 `Resources/Scenes/qa-farfield.scene.json`（远场三面墙）可直接用 |
| `--camera <px,py,pz,pitch,yaw>` | 覆盖 `config/engine.json` 里保存的相机位姿。基准场景与截图金标必须用固定机位：不加这个开关时相机来自"上次谁动过"，同一份代码两次跑出的画面与剔除读数都不同。注意 **pitch / yaw 单位是弧度**（直接喂 `CameraController::cameraForward`），不是角度：朝 -z 略低头写 `0,4,14,0.16,3.1416` | 0 |
| `--terrain-test` | 启动时在相机前方创建一块持久地形，用于端到端渲染/截图回归；常与 `--empty-scene --selftest` 配合 | 0（不传时不生成、不分摊） |
| `--capture-frame <n>` | RenderDoc 在第 n 帧抓帧（需注入） | 0（不调 `RENDERDOC_GetAPI`） |
| `--stats-pipelines` | 退出时打印管线数量、建管线耗时与状态去重 | 0（关时只累加整数、不建表） |
| `--stats-scratch` | 退出时打印每帧暂存区的分配次数 / 字节 / 扩容 / 刷新 | 0 |
| `--stats-rendergraph` | 退出时打印渲染图准备与录制的每帧耗时 | 0 |
| `--stats-frame` | 退出时打印五段：每帧屏障条数（按子资源计）/ 跳过的屏障（同状态与跨队列各一类）/ 管线绑定次数与冗余绑定占比、`[FrameTime]` 中位 / p95 / 最长帧、`[Resources]` 每帧资源创建数与启动峰值、`[Memory]` 堆用量、`[SceneGpu]` 剔除汇总（visibleRatio）、`[StateCache]` 绑定缓存省掉多少条 `vkCmdBindPipeline` 以及其中落在未登记缓冲上的条数（T-09，当前 default 44.7%、`unmanaged=0`） | 0（关时只累加整数） |
| `--stats-queue` | 退出时打印图形 / 计算两条队列各自的忙碌窗口、重叠时长，以及「compute 被图形遮住」的比例（T-07）。每条命令缓冲头尾各写一枚 timestamp，两条队列各管自己的一对 query（本机没开 `hostQueryReset`，重置录进命令缓冲）；不带这个开关时 `queuestats::shutdown()`，一枚都不写 | 0 |
| `--no-async-split` | 退回单次图形提交：不做 `G0 -> C0 -> G1` 拆分（T-07 整体回退开关）。关掉后 `[Queue] overlap` 回到 0.00 ms，512 灯 600 帧实测约 -1% | 0 |
| `--gpu-scene-persist` | 打开持久原语/实例缓冲的镜像（T-08 骨架）。默认关：没有消费者，打开会让每次结构重建多 8~10%（10k 1.6 ms / 30k 4.7 ms） | 0 |
| `--no-gpu-scene-persist` | 显式关掉持久原语/实例缓冲（`--gpu-scene-persist` 的回退；默认本来就是关） | 0 |
| `--cube-field <n>` | 铺 n 个立方体排成立方格点，走外部实例注入路径（不建实体，绕开 256 个材质槽的上限）。`--cube-field 10000` 是 P2 的入场尺子：一万个实例、`flattenUs` 近 19 ms/帧。P4-4c 起这些实例也进 VSM 页标记与图集绘制（4000 个立方体时页绘制 15,020 条，见决策 87） | 0 |
| `--rebuild-structure <n>` | 每 n 帧强制重建一次实例结构，用来取摊平的**稳态**样本（P2 度量；0 = 关）。打开后帧时间会真的涨，不要与基线数字混用 | 0 |
| `--cube-field-motion <n>` | 立方体阵列每帧整体旋转 n 微弧度。配合 `--rebuild-structure 1` 时每帧强制重建，用来量「动态实例」的每帧摊平成本。实测 Release 10k：静态 2.54 ms/次 → 动态 3.71 ms/次；30k 动态 11.65 ms | 0 |
| `--rt-pool` | 启用跨帧渲染目标池（T-04）。默认关：实测命中率约 25%、空闲图要占 250 MiB 以上，帧时间无可辨收益，见决策 46 | 0 |
| `--pass-cull` | 打开 Pass 剔除（T-05）。默认关：实测本引擎没有「输出无人读」的 Pass，能力留着当兜底 | 0 |
| `--no-pass-cull` | 覆盖 `--pass-cull`，回到不剔除 | 0 |
| `--pass-cull-dry-run` | 只打印本帧哪些 Pass 会被剔除，不真的跳过（T-05 的调试口径） | 0 |
| `--no-pipeline-cache` | 关掉管线绑定缓存（T-09 的整体回退）。关掉后每次 `vkCmdBindPipeline` 都照发，`[StateCache]` 显示 `unmanaged == bindCalls`、`saved=0%` | 0 |
| `--no-single-frame-targets` | 回到每帧 slot 各一份目标（T-04b 整体回退）。默认是「同帧目标合成一张 + 本帧等上一帧」，回退后图从 145 张回到 160 张、`heap0` 从 964.7 MiB 回到 1220.7 MiB | 0 |
| `--serialize-frames` | 本帧图形工作等上一帧完成（T-04b）。默认随合成一张自动启用；单独打开可量「排开两帧」本身带来的 +3.8% | 0 |
| `--no-serialize-frames` | 只用于诊断：故意让两帧重叠，复现「同帧目标合成一张会竞争」这个事实（配 `--validation-features sync` 会报 `errors`） | 0 |
| `--parallel-prepare` | Pass 准备阶段丢进 JobSystem 并行（实测更慢，见 TM-10） | 0（默认串行） |
| `--alias-report` | 退出时打印资源别名候选与预估可省显存（只读报告） | 0（关时 endFrame 整段不执行） |
| `--light-stress <n>` | 铺 n 盏点光源做压力场（配合 `--clustered-lighting` 看聚簇收益） | 0 |
| `--light-stress-radius <m>` | 压力场铺开半径（米，默认 60，夹到 1~5000）。两个作用：① 决定灯铺多开；② 决定铺多远 —— 灯的中心放在相机前方 `max(22, 半径)` 米处，半径越大铺得越远。单灯半径固定 12 米、强度 2；铺开半径与单灯半径故意解耦：spread 管"密度"、单灯半径管"每盏灯影响多大"，绑在一起会让聚簇对比失真（半径跟着 spread 走时 512 灯聚簇掉到 39 FPS）。灯会按体素地形高度贴地（抬 1.2 米），否则铺在半空的灯离可见片元二三十米，看起来就是"加了灯画面不变" | 0 |
| `--clustered-lighting` | 点光源按 16×9×24 簇取灯（默认关闭，见决策 32） | 0 |
| `--clustered-gpu-build` | 簇表改由 `cluster_build.comp` 每帧一次 dispatch 生成（需同时给 `--clustered-lighting`）；定长槽位占 3.4 MiB/帧槽，见决策 40 | 0 |
| `--fireflies <n>` | 区域内点亮 n 个萤火虫式光源（形状 + 颜色 + 照亮地面），夹到 0~256。**默认 0 = 关闭**，不影响默认画面；形状由 `ParticlePass` 的 billboard 画（程序化圆形 + 加法感的软边），光照由 `LightSources` 喂给光照 Pass | 0 |
| `--fireflies-radius <m>` | 萤火虫群铺开的半径（米，默认 12，夹到 1~500）。群的中心沿视线方向摆在相机前方 25 米处，屏幕上就落在画面中段；单盏灯的照亮半径是 6~9 米，与发光点的直径（0.4~0.85 米）是两件事 | 12 |
| `--auto-exposure` | 自动曝光：每帧统计 HDR 平均对数亮度并缓慢适应（目标中灰 0.18，速度 1.5/s，夹到 0.05~20）。**默认关**；曝光值不写入 `config/engine.json`，只走 `FrameInfo::exposureOverride`，见决策 42 | 0 |
| `--stats-clusters` | 退出时打印簇构建次数 / 使用簇数 / 最大簇 / 丢弃灯数 / 半径 | 0 |
| `--list-options` | 打印选项表后退出（与编辑器「帮助 → 命令行选项」同源） | 0 |
| `--print-formats` | 打印本机对引擎用到的十个格式的能力（字节/颜色/深度/采样/存储/blit/线性）后退出 | 0 |
| `--bloom` | 强制打开 Bloom（默认跟随场景组件；量测与演示用） | 0 |
| `--print-assets` | 打印可执行目录与 shader / 资源 / 配置三个根的解析结果（继续跑，配 `--selftest N` 看） | 0 |
| `--print-events` | 打印 latched 事件的当前值与订阅者数量（交换链重建 / 渲染目标尺寸） | 0 |
| `--hot-reload` | 每帧检查 `.spv` 的修改时间，变了就重建对应管线（改 binding 数量需重启） | 0 |
| `--probe-transient` | 打印 6 个候选中间目标的惰性分配（transient attachment）能力后退出；只读，不改分配策略 | 0 |
| `--abba-cvar <name>` | 同进程 ABBA（工程项 1，决策 229）：让 `--selftest` 循环按 A,B,B,A 块交替翻转一个**布尔 CVar**（如 `r.render.barrierBatch` / `r.gpuscene.noMergedBuffers`）。同进程消掉进程启动/驱动缓存/频率爬升的批次差；arm A = 命令行/默认值，arm B = 取反。退出打印 `[abba] in-process | cvar=… A=… B=… | warmup=… block=… blocks=… rounds=…`、每块的 `median/mean/fps` 与 `barriers/entries/draws`（先证明两臂真不同）、每轮配对差与末行 `[abba] paired mean diff=…% | <verdict>`（所有轮同号且 \|均值\| ≥ 0.5% 才给 faster，否则 `not separable within noise`）；配 `tools/AbBa.ps1 -InProcess` 用 | 空（关） |
| `--abba-block <帧>` | 每块帧数（A,B,B,A 每段），只在 `--abba-cvar` 打开时有意义；至少 `warmup + 4 × block` 帧才出得了 1 轮 | 300 |
| `--abba-warmup <帧>` | 第一段 A 之前的预热帧数（仍跑 arm A，不计入统计） | 0 |
`--validation-features` 的取值：

| 值 | 等价别名 | 说明 |
|---|---|---|
| `bp` | `best-practices` | 性能反模式提示（噪声较多，仅报告） |
| `sync` | `synchronization`, `syncval` | 同步 hazard（**门禁项**） |
| `printf` | `debug-printf` | 着色器内 `printf` |
| `gpuav` | `gpu-assisted` | GPU 侧越界（bindless 专项，重，且**不并入 `all`**） |
| `all` | — | bp + sync + printf（**不含 gpuav**） |

## 3.1 P6 meshlet 与几何（默认全关）

| 参数 | 作用 | 默认/代价 |
|---|---|---|
| `--meshlet-asset <clusters.idx>` | 只装载并打印统计（簇数 / 顶点 / 索引 / LOD / sourceTriangles），用于验证装载器 | 0（不装载） |
| `--meshlet-selftest` | 纯 CPU 的打包位域往返自检，不建窗口；退出码即判据 | 0 |
| `--meshlet-cull` | 打开簇剔除的 GPU 命令表路径（`SceneGpuCull`）。**录在动态渲染作用域外**，每帧按 `kFramesInFlight` 分槽 | 0；`--meshlet-render` 未开时无绘制消费者 |
| `--meshlet-cull-selftest` | 簇剔除自检：CPU 参考 + 真设备 GPU parity，26 条（第 26 条依赖 `build\meshlet\teapot.idx`，缺资产时跳过 → 25 条）；每条 parity 文本带 `serial=same|DIFFERS` 用于并/串行压缩逐字节比对 | 0 |
| `--meshlet-render <clusters.idx>` | 装载 meshlet 资产并把整批簇画进 G-Buffer（5 附件对齐、视图空间 +Z 朝前） | 0 |
| `--meshlet-render-asset <clusters.idx>` | 只给资产路径，不打开绘制（配合其它开关用） | 0 |
| `--meshlet-render-selftest [clusters.idx]` | 整批簇绘制自检（资源、管线、线框/实体热重建、离屏像素覆盖），11 条 | 0 |
| `--meshlet-instances <n>` | **成本模型探针，不是特性**：把每条 meshlet 命令的 `instanceCount` 设成 n，同簇数下每簇顶点工作翻 n 倍，用来分辨「每命令固定成本」与「每顶点成本」。> 1 时画面是错的（同一簇叠 n 遍） | 1；见决策 107 |
| `--meshlet-visibility` | P6-5 ⑤：meshlet 片元把 (簇号, 簇内三角形号) imageStore 进单张 R32_UINT 可见性图（等价 `--set r.meshlet.visibility=true`，决策 228）；需配 `--meshlet-render`，诊断多一行 `[visbuf]` | 0；只写图，不解析材质 |
| `--visibility-buffer-selftest` | 可见性缓冲（15 位簇 + 16 位三角形 + present 位）自检，15 条 | 0 |
| `--draw-command-list-selftest` | 绘制命令表（稳定桶排序 + sortKey + 切换统计）自检，50 条；**目前只有数据层，没有运行时消费者** | 0 |
## 3.2 CVar：名字入口、控制台命令与 ini（决策 129/130/145/151/152）

同一个注册表（`src/Core/CVar.h`）有四个入口：命令行 `--set`、专用开关（`--no-bloom` 这类，内部也写同一张表）、
编辑器控制台、ini 文件。名字、类型、范围只在注册表里定义一次，所以四处的行为一致。

| 参数 | 作用 | 备注 |
|---|---|---|
| `--set <name=value>` | 按名字赋值，可重复 | **解析期就校验**：坏名字/越界/类型不符时退出码 2，不会带着半套配置开窗口 |
| `--cvar-list` | 打印注册表（名字 / 类型 / 当前值 / 说明）后退出 | 找名字用 |
| `--cvar-selftest` | 注册表 + 旧开关别名表的纯逻辑自检 | `PreCommit` 的 Standard 档会跑 |
| `--cvar-load <path>` | 读 ini，逐行 `name = value` | 未知名字只警告（前向兼容），已知名字赋值失败 → 退出码 2 |
| `--cvar-save <path> [all]` | 写 ini | 缺省只写「与注册默认值不同」的项，`all` 写全表 |
| `--exec <命令>` | 执行一条控制台命令，可重复 | 在命令行的位置上生效：`--set` 在它后面的不会被它看到 |
| `--exec-file <path>` | 逐行执行命令脚本（`#`、空行跳过） | 任一行失败 → 退出码 2，成功行仍然生效 |
| `--cvar-console-selftest` | 命令源的纯逻辑自检（25 条） | 会先 `clear()` 注册表，只在早退路径里用 |
| `--water-refract-selftest` | 水下折射算术的 CPU 镜像自检（垂直 / 30 度 / 临界角两侧 / 波面倾斜 / 梯度 / 水下 Snell 窗反射率与 alpha） | 早退参数，`exit 0` = PASS；GPU 侧由金标 `p9-underwater-snell-on/off` 覆盖，见决策 217 / 220 |
| `--cli-parser-selftest` | 命令行表驱动的纯逻辑自检（262 条：表项名字/成员指针/两表不重名/条目数/每个表项都在帮助表里） | `PreCommit` 会跑；改表后先跑它 |
| `--scene-json-selftest` | 场景存档的纯 JSON 自检：材质差分 + 地形雕刻/材质差分往返 | 早退参数，`exit 0` = PASS；`PreCommit` 步骤 `scene-json` |
| `--scene-roundtrip-check <in> <out>` | 用正式 `SceneSerializer` 读一份场景再写一份，打印 `entities/sculptCells/paintCells` | `paintCells` 为 0 当失败；`PreCommit` 步骤 `scene-roundtrip` 跑夹具 `tools/scenes/fixtures/td10-terrain-paint.scene.json` |

旧参数与 CVar 的对应（决策 152：这些开关现在只是一个别名，写进同一张注册表）：

| 旧参数 | CVar | 旧参数 | CVar |
|---|---|---|---|
| `--no-bloom` | `r.render.noBloom` | `--no-vsm` | `r.render.noVsm` |
| `--bloom` | `r.render.bloom` | `--vsm` | `r.render.vsm` |
| `--no-ssao` | `r.render.noSsao` | `--no-csm` | `r.render.noCsm` |
| `--no-taa` | `r.render.noTaa` | `--no-hiz` | `r.render.noHiz` |
| `--no-water` | `r.render.noWater` | `--no-shadows` | `r.render.noShadows` |
| `--no-ssr` | `r.render.noSsr` | `--no-shadow-batch` | `r.render.noShadowBatch` |
| `--no-origin-rebase` | `r.streaming.noOriginRebase` | `--no-terrain-batch` | `r.render.noTerrainBatch` |

诊断类 `--dump-*`、`--no-validate*` 等仍在 `src/Core/CliParser.cpp` 的 `kDiagFlags` 表里：它们服务于「跑一次就走」的排查，没有运行期改值需求。

命令语法（编辑器 Console 面板底部的输入行、`--exec`、脚本文件三者完全一致）：

```text
set <名字> <值>      值取整行剩余部分，所以字符串可以带空格
get <名字>           当前值 + 类型 + 默认值 + 说明
list [前缀]          列条目，非默认值会标出默认值
reset <名字> | all
save [路径] [all]    缺省 config/cvars.ini
load [路径]
exec <文件>
help
```

ini 格式：`name = value`，`#`/`;` 起注释，`  #` 之后是 `save` 写的 `default:` 尾注（读回时会被剥掉）。
文件是 UTF-8 无 BOM；路径带空格时命令行要加引号（`save` 之后整段都当路径，只有末尾的 ` all` 被当关键字）。

## 4. 常用组合

```powershell
# 正常窗口
.\\build\\Debug\\TinyEngine.exe

# 基础自检
.\\build\\Debug\\TinyEngine.exe --selftest 120

# 关 Bloom + 动态分辨率 0.5
.\\build\\Debug\\TinyEngine.exe --selftest 120 --no-bloom --render-scale 0.5

# 同步校验（必须 0 errors / 0 warnings）
.\\build\\Debug\\TinyEngine.exe --selftest 30 --validation-features sync

# GPU 计时 + 截图 + 验证层落盘
.\\build\\Debug\\TinyEngine.exe --selftest 90 --gpu-timing --screenshot shot.png --validation-jsonl val.jsonl

# 地形 G-Buffer 端到端 + 截图
.\\build\\Debug\\TinyEngine.exe --selftest 30 --empty-scene --terrain-test `
  --screenshot terrain.png --screenshot-frame 20

# 独立 compute 回归
.\\build\\Debug\\TinyEngine.exe --selftest 20 --compute-test
```

## 5. 加新参数的约定

1. 参数名用正向命名（`--gpu-timing` 而不是 `--no-gpu-timing`），**默认关闭**；
2. 解析放在 `main.cpp` 的参数循环里，状态放 `diag::Options` 或 `FirstApp` 的 setter；**同时把这一行加进 `src/Core/CliCatalog.cpp` 的表** —— `--help` / `--list-options` / 编辑器的「帮助 → 命令行选项」面板都渲染同一份表；
3. 若属调试能力，必须遵守 [zero-overhead](../60-debug-profiling/zero-overhead.md)；
4. 更新本文件对应小节（§1~§3 的表格与 `CliCatalog.cpp` 是两份必须同时改的地方：表面向使用者，本文件补"为什么"与关闭时的成本）；
5. 若它开启一条新分支，在 [test-matrix](test-matrix.md) 里加一项回归。

## 6. 选项表的单一来源

三处显示的是同一份数据（`src/Core/CliCatalog.cpp` 的 `kCatalog`）：

| 入口 | 用途 |
|---|---|
| `TinyEngine.exe --help`（或 `-h`） | 命令行查看，带分组与说明 |
| `TinyEngine.exe --list-options` | 同上，语义更明确（脚本里可读性更好） |
| 编辑器「帮助 → 命令行选项」 | 搜索框 + 分组下拉筛选，边跑边查 |

因此"加参数忘写帮助"这件事在结构上不存在；但**反过来会漏**：只加进表、没更新本文件时，
文档会缺"为什么这么设计"和"关闭时成本"。`Chore` 提交里补上这一段即可。

`CliCatalog` 的自检（`--selftest` 会跑）：选项数不少于 70、每行三个字段非空、开关不重复、
必含 `--light-stress-radius` 与 `--list-options`。面板的自检另外验搜索的大小写折叠与分组去重。
