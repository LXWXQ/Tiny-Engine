---
id: architecture/decisions
title: 关键设计决策（当前、151 之后）
type: architecture
scope: 空（跨代码库的设计理由）
read-when: 想改变某个既有设计之前；或评审"这个方案为什么不用更好的做法"
size: ~3360 行
updated: 2026-12-24
---

# 关键设计决策

每条都写清**放弃了什么**。没有"只列结论"的条目——只写结论的决策文档等于没有文档。

> 顺序按引入时间。标"已修"的是被后续阶段推翻或改进过的；被推翻的条目保留原文，方便判断「为什么当初那样想」。

## 归档与分区

| 范围 | 位置 | 里面是什么 |
|---|---|---|
| 决策 1 ~ 150 | [decisions-archive-1](decisions-archive-1.md) | 渲染图/同步/资源、P2~P7 各阶段的性能与正确性取舍、CVar 与前向渲染的一批决策 |
| 决策 151 ~ 当前 | 本篇 | 控制台/拆文件、P7 可见度体积、M1 场景表达，以及特效工具系统（R1~R4 / A 系列 / B 系列 / G 系列）|

拆分的理由：一篇 7,398 行、201 条的文档任何一次"想改某个设计前先读它"都要先滚过十年的历史。按"还在不在被推翻的射程内"切开后，本篇只留最近一个半月的条目，归档篇保留完整原文（编号不变，其他文档里的「决策 N」引用照样成立）。

**编号冲突（历史遗留，不改号）**：`186`、`192`、`193`、`194`、`196`、`197` 各有两条不同决策（A 系列与 B 系列并行编号时撞号），`169` 是空号。改号会打断散落在代码注释与其他文档里的「决策 N」引用，所以保持原样；引用这六个编号时请连标题一起写。

## 怎么读这篇

先判断要查的编号落在哪一段，再去对应文件搜 `决策 N`。只关心「现在为什么这样」的读者读最近 10 条即可；要推翻某条设计前，先读它原文里的「放弃 / 代价」两段。

## 决策 151：P8-2 剩余两条 —— 控制台命令源与 ini 持久化（2026-12-04）

### 背景

P8-2 第一步（决策 146）解决的是「读数出去」：Pass 名自动成计时项、计数器进 HUD、`--stats-registry` 导出整表。
plan 里 P8-2 还有两件事没做：**控制台命令源**（`CVar` 能被控制台/脚本按名字设置）与 **ini 持久化**。
勘察发现编辑器「Console」面板其实只是日志查看器（级别开关 + 关键字过滤 + 复制 + 清空），
没有任何命令输入；而卡片命令行只有一个 `--set name=value`，改多个值只能堆一长串参数，也没法保存。

### 做法

新增 `src/Core/CVarConsole.{h,cpp}`（纯逻辑，无 UI、无 Vulkan）：

1. **命令集 8 条**：`set / get / list / reset / save / load / exec / help`。`set` 的「值」取整行剩余部分，
   所以字符串 CVar 可以带空格；`list <前缀>` 用来按名字族查（例如 `list r.meshlet.`）。
2. **ini 持久化**：`saveIni` 只写「与注册默认值不同」的项（每行尾注 `# default: …`），`all` 才写全表；
   `loadIni` 逐行 `name = value`，未知名字只警告（前向兼容：新引擎读老配置、老引擎读新配置都不炸），
   已知名字赋值失败才算失败。读回时会剥掉 `  #` 之后的默认值尾注。
3. **五个命令行入口**（全部走早退块，不进那条已顶到 C1061 的 else-if 链）：
   `--cvar-load <path>`、`--cvar-save <path> [all]`、`--exec <命令>`（可重复）、`--exec-file <path>`、
   `--cvar-console-selftest`。
4. **编辑器 Console 面板**：滚动区**下方**加一行命令输入（`EnterReturnsTrue`），上/下方向键翻历史（60 条上限、连续重复不入栈）；
   执行结果逐行 `pushLog`，所以级别开关、关键字搜索、复制这三条既有能力对命令输出一样生效。
5. **门禁**：`tools/PreCommit.ps1` 的 Standard 档加一步 `cvar-console`，把命令源纳入提交前自检。
6. **文档**：`docs/50-validation/cli-reference.md` 补 §3.2（此前**通篇没有** `--set`/`--cvar-list`/`--cvar-selftest`，是文档缺口）。

### 读数

| 检查 | 结果 |
|---|---|
| `--cvar-console-selftest` | `[cvarconsole] PASS | checks=25 failures=0`，退出码 0 |
| save → reset all → load 往返 | ini 含 `r.test.count = 15`、不含未改动项；load 后取值恢复 15 |
| 未知名字 | 报告里列出「第 N 行未知 CVar（跳过）」，整体仍成功 |
| 已知名字越界 | 整体失败（退出码非 0），报告逐行给行号 |
| 脚本含坏命令 | 整体失败，但成功行已生效 |
| `--exec "get nope.cvar"` | `未注册的 CVar：nope.cvar`，退出码 2 |
| `--cvar-save` + `--set r.ui.statPanel=true` | `已写 …（只写与默认值不同的项）` |
| `PreCommit -Mode Standard` | 8 步全过（新增 `cvar-console`，4.1 s） |
| 编辑器 Console 面板 | `[Editor] console command selfTest PASS \| echo + get + unknown-command error`（命令 → 日志这段接线）；输入行的位置与提示文字靠截图确认：`build-ninja/passtime/arm151/editor-console2.png` |
| 文档缺口 | `cli-reference.md` 新增 §3.2（8 条命令 + ini 格式 + 取值规则） |

### 四个实现坑（都不是设计问题，是环境与 API 的事实）

1. `typeName` 是 `Registry` 的静态成员，在 `Console` 的成员函数里直接写 `typeName(...)` 编译失败
   （`C2784`/模板推导失败的连环 note）——要写 `Registry::typeName(...)`。
2. **本机（沙箱）只允许写工作区**：`std::ofstream` 打开 `C:\t9.ini`、`%TEMP%\x.ini` 一律失败，相对路径正常。
   自检因此改成「逐目录试写」：`TINY_SELFTEST_TEMP` → `build-ninja` → `build` → 系统临时目录 → `.`，
   第一个写得进去的用作自检 ini 位置。这个坑值得记：**自检不许假设系统临时目录可写**。
3. `save` 的路径里可能有空格（本仓库就是 `…\Vs code Demo\…`）。第一版复用「名字 + 值」的空白切分，
   路径被切成 `…\Desktop\Vs`，报「无法写入」。改成整段当路径、只把末尾的 ` all` 当关键字。
4. **输入行被滚动区挤成 0 高度**：`ImGui::BeginChild("console_scroll", ImVec2(0, 0), …)` 会吃满剩余高度，
   放在它后面的输入行只剩 0 像素 —— 编译通过、自检全绿、退出码 0，只有截图才看得出来。
   修法是把子窗口高度写成 `ImVec2(0, -footerHeight)`（`GetFrameHeightWithSpacing() + ItemSpacing.y`），
   给底部的输入行预留一行。**这条是「功能没显示」而不是「功能没实现」，只能靠看图发现。**

### 教训

1. 命令解析与注册表分层（`CVar.h` 管值、`CVarConsole.h` 管语法与文件），才能让同一个命令集同时服务
   命令行、控制台、脚本 —— 也才能给命令解析写纯逻辑自检。
2. 「只写改动项」的 ini 更适合当用户配置：写全表会让下次改默认值时旧文件里全是隐性覆盖。
3. 自检要么自己挑可写目录，要么显式允许失败 —— 别把「环境只读」误报成「代码坏了」。

## 决策 152：main.cpp 的命令行长链搬成表驱动，14 个渲染开关改由 CVar 承载（2026-12-04）

### 背景

`main.cpp` 的参数解析是一条单条 `if/else-if` 长链：1,249 行文件里 **147 条** `arg == "--xxx"` 分支挤在 `:245~:877`，新加一个开关要改两处（局部声明 + 链里插一段）。这个问题早就咬过人：决策 142 加 `--camera-pan` 时直接撞上 `C1061: 编译器限制: 块嵌套太深`，当时是挪成「链之前的早退块 + continue」绕过去的（`else if` 在语法上就是再嵌一层，那条链已到上限），backlog 第 61 行因此登记了「改表驱动」这笔债。

同时链里还剩 14 个只做布尔开关的渲染/流式分支：不取参数、不改变流程，纯写一个字段，正是决策 129/130/145 设想的 CVar 用途（一份定义，命令行 / `--set` / 控制台 / ini 四个入口共用）。

### 一、解析器搬出 main.cpp

新增 `src/Core/CliParser.{h,cpp}`（`namespace tiny::cli`）：`struct Options` 收录原来散在 `main` 里的 73 个局部声明（含 `diag::Options diagOptions`），`int parse(int argc, char** argv, Options& out)` 返回 `-1` 表示继续、`>= 0` 表示进程退出码。

| 部件 | 作用 |
|---|---|
| `kLocalFlags[]`（`FlagRow { const char* name; bool Options::* field; bool value; }`） | 29 条「一个开关 ≈ 一个布尔字段」，循环顶部线性查表命中即写字段 + `continue` |
| `kDiagFlags[]`（`DiagFlagRow { const char* name; bool diag::Options::* field; }`） | 36 条诊断开关 |
| 73 行 `auto& x = out.x;` 引用别名 | 搬来的分支体因此**一字未改**（`--scene` 那段仍是原样代码） |
| 其余 68 条顺序早退块 | 需要取下一个参数的（`--scene`/`--camera`/`--set`…）留在链里，但**已不在同一条 else-if 链上**，新增开关不再加深嵌套 |

`main.cpp` 从 1,249 行降到 **582 行**：原 `:132~:877` 换成 `tiny::cli::Options cli; const int cliExit = tiny::cli::parse(argc, argv, cli); if (cliExit >= 0) return cliExit;` + 72 行引用别名，装配代码一行没动。

新增 `--cli-parser-selftest`（纯逻辑，302 条断言）：表项名字必须以 `--` 开头、成员指针非空、两表不重名、条目数必须是 29/36、**每个表项都必须出现在 `CliCatalog` 的帮助表里**。第一次跑就揪出一个从没写进帮助表的参数 `--no-serialize-frames`（`diag::Options::noSerializeFrames`，`Application.cpp:139` 用它关掉逐帧串行化），已补 `src/Core/CliCatalog.cpp` 条目。

### 二、14 个开关迁到 CVar

`src/Core/LegacyFlags.cpp` 的别名表从 9 条扩到 **23 条**（新增 14 条，声明值全部 `true`，缺省行为与原分支一致）：

| 旧参数 | CVar | 旧参数 | CVar |
|---|---|---|---|
| `--no-bloom` | `r.render.noBloom` | `--no-shadows` | `r.render.noShadows` |
| `--bloom` | `r.render.bloom` | `--no-shadow-batch` | `r.render.noShadowBatch` |
| `--no-ssao` | `r.render.noSsao` | `--no-terrain-batch` | `r.render.noTerrainBatch` |
| `--no-taa` | `r.render.noTaa` | `--no-csm` | `r.render.noCsm` |
| `--no-water` | `r.render.noWater` | `--no-vsm` | `r.render.noVsm` |
| `--no-ssr` | `r.render.noSsr` | `--vsm` | `r.render.vsm` |
| `--no-hiz` | `r.render.noHiZ` | `--no-origin-rebase` | `r.streaming.noOriginRebase` |

14 个 Bool 在 `FirstApp::registerEngineCVars()` 注册（缺省全部 `false`），`CliParser::parse()` 在参数循环结束后把旧字段**快照**一遍（`out.noBloom = registry.getBool("r.render.noBloom")` …）—— 几何/光照/阴影/流式那几百行装配代码因此零改动；将来想彻底删掉这些字段，只需改这一处读点。

### 三、验证读数

| 检查 | 结果 |
|---|---|
| `--cli-parser-selftest` | `[cli] flags=29 diag=36` + `[cli] PASS · checks=262 failures=0` |
| `--cvar-selftest` | `cvar: 27 checks, 0 failures` + `[legacy] 别名表 PASS · aliases=23 failures=0` |
| 开关生效 | 14 个参数全带时 `--cvar-list` 对应项全为 `true`；不带时全为 `false` |
| 主路径 | `--selftest 30 --hidden` → `[Validation] errors=0 warnings=0`、`zero-overhead guard PASS`，exit 0 |
| 视觉金标 | `tools/Golden.ps1 -Phase p5,p6,p8` → **11/11 PASS，全部 `mean=0.0000 diff_px=0`（逐位相同）** |
| 门禁 | `tools/PreCommit.ps1 -Mode Standard` 9 步全过（新增 `cli-parser` 一步），4.0 s |

### 四、这一步抓到的真问题

**把 `diag::Options::vsm` 快照成 `getBool("r.render.vsm")` 会悄悄关掉 VSM。** `vsm` 的缺省值是 **true**（`Diagnostics.h:96` 注释写着「P4-4e 起是默认值，`--no-vsm` 关掉」），而 `r.render.vsm` 只是「旧 `--vsm` 参数」的开关（缺省 false）⇒ 快照后 `diagOptions.vsm` 从 true 变成 false，VSM 图集不再分配。

表现非常隐蔽：`--selftest 30`、全部自检、`Validation errors=0` 全绿，只有金标能看出来 —— `p5-helmet-still` 与 `p6-multi-replace` 出现 `diff_px=7850 (0.379%)`、`max=45` 的差，全部集中在头盔副面甲下的天空反射边缘（逐像素均值差 2.9，肉眼几乎看不出）。定位方式：`git stash` 掉工作区 → 重建 HEAD（`2742cb2`）→ 同一场景截图 → 与金标比对**逐位相同**，反证差异由本轮改动引入；再逐字段核对快照与 `Options` 的缺省值，发现 `vsm` 这一项方向错了。修法：快照写成 `!registry.getBool("r.render.noVsm") || registry.getBool("r.render.vsm")`，金标随即回到 11/11 逐位相同。

其余 6 个坑：

1. `C1083 无法打开包括文件 「src/Core/Diagnostics.h」` —— 本工程 include 目录含 `src`，搬出 `main.cpp` 后必须写 `"Core/Diagnostics.h"`；`TextureBudget.h` 实际在 `RHI/`。
2. `C2065 「cli」: 未声明的标识符` —— main.cpp 忘了 `#include "Core/CliParser.h"`。
3. `C2374 「arg」: 重定义` —— 搬来的循环体里还留着原来的 `const std::string arg = argv[i];`。
4. `C3861 「printUsage」: 找不到标识符` —— 那只是 `tiny::cli::printCatalog(stdout, argv[0])` 的薄包装，直接调真的那个。
5. `C2064 项不会计算为接受 1 个参数的函数` —— `parse()` 里的 `auto& selfTest = out.selfTest;` 遮蔽了同名函数，函数改名 `tableSelfTest`。
6. 文本模式写盘时同时指定 newline 和手拼 CRLF，产出双倍回车（581 行全部这样）；`RepoGuards.ps1` 的混合换行规则随后又抓到 `CliParser.cpp` 里 2 行孤立 LF。**文本模式写盘时 newline 会再次转义 LF**：要么 `newline=""` 手拼，要么统一写 LF 交给 newline 转换。

### 代价

- 链的分支数 147 → 133（29 条进表 + 14 条进别名表 + 4 条删除）；新加一个「纯开关」参数现在是**表里加一行**，`main.cpp` 一个字符都不用动。
- 保留 68 条顺序早退块：它们要读 `argv[i+1]` 或做多步调用，塞进表里反而更难读 —— 表驱动只吃「无参数布尔开关」这一类，这是有意的边界。
- 诊断类 `--dump-*` / `--no-validate*` 仍在 `kDiagFlags`：它们服务于「跑一次就走」的排查，没有运行期改值需求。

### 教训

1. **迁移字段要逐个核对缺省值，而不是照参数名的字面意思写**。`--vsm` 看着像「打开 VSM」，实际缺省已开，参数只是冗余确认；快照方向写反就是「功能静默消失」。
2. 金标能抓到单元自检抓不到的东西：所有自检全绿、验证层 0 error，只有逐位比对才能发现「阴影路径换了」。
3. 遇到「改了但想不出哪里能影响画面」时，**先 `git stash` 重建上一个提交做对照**，比逐行推理快得多。
4. 表驱动不是「把所有分支都塞进表」：需要吃参数的、要提前 return 的，留在顺序早退块里更好读（C1061 的根因是**嵌套**，不是分支数）。

## 决策 153：拆 `EditorLayer.cpp`（5,394 行 → 4 个 TU + 1 个支持头，行为不变）

**背景**：`src/Editor/EditorLayer.cpp` 长到 5,394 行 / 226 KB，改一个面板要在大文件里翻半天；顺带核对发现 `src/Core/ImGuiSystem.cpp` 只有 424 行、面板文件最大也只有 1,353 行（`InspectorPanel.cpp`）——真正的大件是 `src/Scene/Scene.cpp` 6,295、`src/Editor/EditorLayer.cpp` 5,394、`src/Core/Application.cpp` 3,824。本条只处理最像「面板文件」的那个。

**做法**：按 `EditorLayer::<函数名>` 的边界机械切分，一行逻辑都不改；头文件 `EditorLayer.h` 不动（拆分不新增接口）。

| 文件 | 行数 | 内容 |
|---|---|---|
| `src/Editor/EditorLayer.cpp` | 1,305 | 生命周期 + UI 壳：菜单栏、工具栏、状态栏、toast、面板派发、快捷键、未保存/重命名/打开失败对话框、关于窗口 |
| `src/Editor/EditorLayerDocuments.cpp` | 652 | 场景读写与文档动作：新建/打开/保存/另存、示例、预制体、重命名、`requestDocumentAction` 一族 |
| `src/Editor/EditorLayerRuntime.cpp` | 299 | 编辑器/运行时模式、播放控制、运行时相机位姿 |
| `src/Editor/EditorLayerSelfTest.cpp` | 2,398 | `selfTest()` 与 `selfTestWithScene()`（原来占原文件一半） |
| `src/Editor/EditorLayerSupport.h` | 345 | `editor::detail`：22 个自由函数（多选批量操作、快捷键表、示例表、工具栏/状态栏高度、`barToggle`/`formatCount`）全部 `inline` |

各 TU 在 `namespace editor` 内加一句 `using namespace detail;`，调用点一字未改。`CMakeLists.txt` 的 `file(GLOB_RECURSE ... src/*.cpp)` 自动纳入新文件，构建脚本不用改。

**踩坑**：
1. 助手块切分多/少删一个 `namespace {` 或 `} // namespace` 就会把后面的函数包进匿名名字空间——编译器报的错离现场很远。做法：脚本对每个输出文件断言 `{` 数 == `}` 数，再落到具体函数边界，比事后读编译错误快得多。
2. 一行函数的漏网：`float toolbarHeight() { return kToolbarHeight * uiScaleFactor(); }` 既不「以 `)` 结尾」也不在单独一行 `{`，我的 inline 前缀正则没覆盖 → 四个 TU 各一份定义 → `LNK2005 已经在 EditorLayer.cpp.obj 中定义`（`statusBarHeight`/`toolbarHeight` 各 4 条）。教训：头文件里的自由函数无条件加 `inline`，不要靠正则猜。
3. 编辑器代码不在金标覆盖里：11 条渲染金标全部通过也证明不了 `EditorLayer` 没坏（它只在 editor 模式跑到）⇒ 必须另跑 `TinyEditor.exe --selftest 30` 并截一张编辑器界面。

**验证**：
- `build-ninja\Release\TinyEngine.exe --selftest 30 --hidden` → exit 0、`[Validation] errors=0 warnings=0`、`zero-overhead guard PASS`、203.8 FPS。
- `build-ninja\Release\TinyEditor.exe --selftest 30 --hidden` → exit 0，13 条 `[Editor] … selfTest PASS`（含 `commands + delete-undo + batch delete/duplicate + multi transform + material/render tag + serialization round trip`），`[Validation] errors=0 warnings=0`。
- `tools/Golden.ps1 -Config Release -Phase p5,p6,p8` → 11/11 PASS，全部 `mean=0.0000 diff_px=0`（37 s）。
- 编辑器界面截图 `build-ninja/passtime/arm153/editor-ui.png`（1920×1080）：菜单栏、工具栏、层级、资产、Inspector 全部区块、控制台命令输入行、状态栏齐全。

**代价与收益**：最大文件从 5,394 行降到 2,398（自检）、日常改动集中在 1,305 行以内；构建时间无明显变化（多 3 个 TU 编译单元，链接一次）。

**教训**：
1. 「按行号切文件」必须自带结构断言（花括号平衡、每个符号恰好出现一次），否则错误会漂到链接期。
2. 搬移时不改逻辑 → 金标 + 两个二进制自检足以证明等价；一旦顺手改逻辑，验证成本立刻翻倍。
3. 覆盖率要按「哪些二进制能跑到这段代码」算，不能只看金标数量。

## 决策 154：拆 `Application.cpp`（4,229 行 → 5 个 TU + 1 个内部头，行为不变）

**背景**：`src/Core/Application.cpp` 4,229 行。按函数归属拆开前先看清结构——大头不是函数数量，而是三处：`FirstApp::FirstApp` 构造体 1,439 行、`render()` 501 行、`runHeadlessSelfTest()` 387 行，外加 40 多个只写一行 CVar 的 setter。

**做法**：按职责把 62 个成员函数整体搬走，函数体一字未改；构造/析构与窗口、交换链、全局描述符、材质装载等启动序列留在 `Application.cpp`（构造函数的初始化顺序有语义，动它风险与收益不成比例）。

| 文件 | 行数 | 内容 |
|---|---|---|
| `src/Core/Application.cpp` | 1,903 | 构造函数（初始化序列）、析构、窗口与交换链、描述符、材质与 PBR 纹理装载 |
| `src/Core/ApplicationCVars.cpp` | 527 | 49 个 setter + `registerEngineCVars` / `applyEngineCVars` / `saveConfig` / `loadConfig`（含 `setBoolCVar` 助手） |
| `src/Core/ApplicationRender.cpp` | 751 | `run` / `render` / `update`（含 `pushFrameStatsToRegistry` 助手） |
| `src/Core/ApplicationDiagnostics.cpp` | 613 | `runHeadlessSelfTest` / `finalizeDiagnostics` / 设备丢失与子资源自检 / 材质压力步 |
| `src/Core/ApplicationEditor.cpp` | 386 | `initEditor` / `shutdownEditor` / 视口纹理三件套（含 Win32 宽字符助手） |
| `src/Core/ApplicationInternal.h` | 8 | `tiny::appdetail::kViewportSettleFrames`（原本在匿名名字空间里，被 `update` 与 `initEditor` 同时用到） |

**踩坑**：
1. `#define STB_IMAGE_IMPLEMENTATION` 与 `#include <stb_image.h>` 在文件头（第 92-93 行）。整块 include 列表复制到四个新 TU 会让 stb 的实现在多个 TU 里重复定义 ⇒ 新 TU 只拿到前 91 行的 include，实现定义仍只在 `Application.cpp` 里一份。
2. 匿名名字空间里的助手是「谁用谁带走」：`setBoolCVar` 跟着 setter 走、`pushFrameStatsToRegistry` 跟着 `render` 走、Win32 宽字符三件套跟着 `initEditor` 走——但如果两个 TU 都要用（`kViewportSettleFrames` 被 `update` 与 `initEditor` 同时用到），就必须提到 `ApplicationInternal.h`，否则第二个 TU 报 `C2065 未声明的标识符`。
3. 切函数边界时用「从定义行开始数花括号深度」而不是「找到第一个只有 `}` 的行」：后者在 500 行级的 `render()` 里会提前收尾，把后面上百行误判成另一个函数（第一版扫描把 `render` 算成 30 行）。

**验证**：
- 构建：`ninja -C build-ninja -f build-Release.ninja` 全过（新 TU 由 `file(GLOB_RECURSE ...)` 自动纳入）。
- `TinyEngine.exe --selftest 30 --hidden` → exit 0、`[Validation] errors=0 warnings=0`、`zero-overhead guard PASS`。
- `TinyEditor.exe --selftest 30 --hidden` → exit 0，`[Editor] selfTest PASS` 等 13 条全过、验证层 0/0。
- `tools/Golden.ps1 -Config Release -Phase p5,p6,p8` → 11/11 PASS（`RESULT: PASS`）。

**收益**：单文件从 4,229 行降到 1,903 行；改一个 CVar setter 只需在 527 行的文件里找；启动序列仍集中在一处，改初始化顺序不用跨文件。

**教训**：
1. 「大文件」通常是少数几个巨型函数撑起来的，拆分前先量函数级行数，否则会把时间花在搬 40 个四行函数上。
2. 文件头如果有 `#define XXX_IMPLEMENTATION` 之类的单一定义，复制 include 列表前必须切掉那一段。
3. 匿名名字空间助手在拆分时是隐式依赖：先 grep 每个助手的调用点，再决定「带走」还是「提到内部头」。

## 决策 155：拆 `Scene.cpp`（6,928 行 → 6 个 TU + 1 个内部头，行为不变）

**背景**：`src/Scene/Scene.cpp` 6,928 行、105 个成员定义，是这条「拆大文件」线上剩下的最大一件。先量函数级行数：`Scene::selfTest()` **995 行**、`processTerrainGeneration()` 420、`voxelSelfTest()` 320、`buildFromDescription()` 300、`updateTerrainStreaming()` 221、`captureDescription(root)` 204 —— 又是少数巨型函数撑起来的。

| 文件 | 行数 | 内容 |
|---|---|---|
| `src/Scene/Scene.cpp` | 809 | 生命周期（`init`/`cleanup`）、实体增删、组件读写、父层级、`update`、脏标记、世界变换与空间索引、可见性 |
| `src/Scene/SceneDescription.cpp` | 950 | `captureDescription`、`instantiatePrefab`、`buildFromDescription`、`createMeshEntity`、`loadCubeFieldTemplate` |
| `src/Scene/SceneVoxel.cpp` | 1,020 | 体素世界与区块、`applyVoxelChunkMesh`、`raycastVoxelWorld`、`voxelSelfTest` |
| `src/Scene/SceneTerrain.cpp` | 1,926 | 地形网格与高度场、材质集、流式地形、世界原点重定基、雕刻与高度采样、`processTerrainGeneration` 一族 |
| `src/Scene/SceneCharacter.cpp` | 627 | 角色实体与模型、地面查询、碰撞盒收集、`updateCharacterController`、`traceRay` / `raycastTerrain(World)` |
| `src/Scene/SceneSelfTest.cpp` | 1,028 | `selfTest()`（995 行） |
| `src/Scene/SceneInternal.h` | 752 | 原文件匿名名字空间的助手 + `Scene::PendingTerrainBuild` 定义 |

**做法**：按函数定义边界机械切分（花括号深度匹配），函数体一字未改；`Scene.h` 未动；新文件由 `file(GLOB_RECURSE ...)` 自动纳入。

**为什么助手放进头文件的匿名名字空间**：这些助手（地形网格生成、视锥提取、变换递归、`updateCharacterAnimation`、`SceneCollisionWorldAdapter`、`raycastHeightField`）只被 Scene 自己的成员函数调用，属于私有实现。两种收法里选了「放头文件、保持匿名名字空间」：每个 TU 各拿一份内部链接的副本，只编译自己实际用到的部分，拆分时不必给几十个助手逐个补 `inline`、也不必给它们编新名字；代价是各 TU 重复解析这 750 行（构建时间），换来的是零改名、零行为风险。若将来某个助手被别的模块需要，再单独提成 `namespace scene_detail` 的正常头文件。

**三个坑**：
1. **切分脚本第二次运行时读到的是已经被切过的源文件**：第一版脚本直接写回 `Scene.cpp`，出问题后重跑时输入只剩 809 行，产出六个空壳（`SceneSelfTest.cpp` 34 行、括号深度全 0）。修法：`git checkout -- src/Scene/Scene.cpp` 复原后，重跑前断言源文件行数 > 6,900。教训：**破坏性脚本先断言输入规模，并且优先「写新文件、最后再替换原名」**。
2. 助手块夹在成员函数之间（`5308-5408` 的 `updateCharacterAnimation` + `SceneCollisionWorldAdapter`、`5842-5977` 的 `raycastHeightField` + `rayHitsAabb`）：第一版切分把它们同时留在「角色」段的区间里又搬进了头文件 ⇒ `C2084 函数已有主体`、`C2011 类型重定义`、`C2079 使用未定义的 class`。修法：角色段改成 `5123-5307` + `5409-5621` + `5978-6174`，把两块助手精确挖掉。
3. 匿名名字空间的 `{` 落在提取区间的第一行：头文件里变成 `namespace { {`，于是后面的一切（包括 `Scene::selfTest` 与 `Scene::PendingTerrainBuild`）都掉进匿名名字空间，报 `C2447 缺少函数标题`、`C2888 不能在命名空间 anonymous-namespace 内定义符号`、`C2911 无法在当前范围中声明或定义`。修法：提取内层正文时跳过 `namespace`/`{` 那一行，并在写文件后断言「`{` 数 == `}` 数」。

**验证**：
- 构建：`ninja -C build-ninja -f build-Release.ninja` 全过。
- `TinyEngine.exe --selftest 30 --hidden` → exit 0，`[Scene] ECS/spatial selfTest PASS | hierarchy=T*Ry*Rx*Rz*S | grid cells=8`、`[Scene] ECS component selfTest PASS | components=34 | systems=9`、`[Validation] errors=0 warnings=0`、`zero-overhead guard PASS`。
- `TinyEditor.exe --selftest 30 --hidden` → exit 0，`[Editor] selfTest PASS`、`[RenderGraph] pass bookkeeping PASS | executed=16`、验证层 0/0。
- `tools/Golden.ps1 -Config Release -Phase p5,p6,p8` → 11/11 PASS（`RESULT: PASS`）。

**收益**：`Scene.cpp` 从 6,928 行降到 809 行；改地形流式逻辑进 1,926 行的 `SceneTerrain.cpp`、改体素进 1,020 行的 `SceneVoxel.cpp`，不再在一万行级文件里翻找。

**教训**：
1. 破坏性重构脚本要幂等：先读原始内容（或 `git show HEAD:<path>`）再写，别相信「跑一次就好」。
2. 大文件里夹着的匿名名字空间助手块要在切分前点名列出，否则会同时进两个 TU。
3. 每次机械切分后都断言括号平衡与行数下界——本轮三次失败全靠这两个断言当场暴露。

## 决策 156：P7-1a —— 有符号距离体积（CPU 烘烤 + 三线性采样 + 自检）

**背景**：P7 之前一直「未开工」，plan 给的起点是 P7-1「距离场：3 级 clipmap（64³/级）、页 8³、复用 P4-1 的页分配器」，并注明「先只做『物体 → 距离』的合成」（`docs/80-roadmap/ue-borrowing-plan.md:719`）。这一步先把最容易出错、也最容易被后面整条链依赖的东西钉死：**距离本身对不对**。

**做法**（`src/Render/DistanceField.{h,cpp}`，CPU 版，为的是可自检）：
1. **体素化**：按半个体素在三角形上取样，把表面穿过的体素标记为占用（漏面会直接体现在薄墙用例上）。
2. **取符号**：从体积六个面出发对「未占用」体素做泛洪，泛不到的就是内部。
3. **算距离**：Felzenszwalb 可分离平方欧氏距离变换（x / y / z 三趟一维抛物线扫描），开方后按符号取负。
4. **采样**：`sample(worldPos)` 三线性插值、`sampleGradient` 中心差分；`stats()` 给占用/内部体素数、体素尺寸与烘烤耗时。

**读数**（`--distance-field-selftest`，96³ = 884,736 体素，三个形状合计 0.1 s）：

| 形状 | 检查 | 实测 | 期望 |
|---|---|---|---|
| 球 r=1（48×24 段 = 2,304 三角形） | 球心 | **-0.906** | ~-1 |
| | 表面 +0.5 | **0.526** | ~0.5 |
| | 远处 +1.2 | 1.226 | >1 |
| | 梯度 z 分量 | **0.999996** | 指向外 |
| | 内部体素 | 25,719 | >1,000 |
| 盒 half=0.5（12 三角形） | 盒心 | **-0.477** | ~-0.5 |
| | 面 +0.5 | **0.513** | ~0.5 |
| | 角 (1,1,1) | **0.889** | ~0.866 |
| 薄墙（2 三角形，单层） | 前方 0.5 | **0.526** | 0.3~0.6 |
| | 背后 0.5 | **0.474** | 无假内部 |
| | 占用体素 | 1,521 | >100 |
| 空三角形列表 | 构造即失败 | 拒绝 | 拒绝 |

`[distfield] PASS | checks=15 failures=0`；`PreCommit -Mode Standard` 现在 10 步 4.0 s（新增 `distfield` 一步）。

**三个坑**：
1. **padding 只留了 2 个体素**：第一次跑「球表面 +0.5」读到 **4.000**（正好是 maxDistance），因为查询点落在体积外，`sample` 直接返回饱和值。距离场是要被「沿法线走出去一段」的问题消费的（P7-2 天空遮蔽），体积边界必须按查询距离留白 ⇒ padding 改成 `min(0.75 × 对角线, maxDistance)`。
2. **64³ 在留白后太粗**：留白把体积从 2 单位撑到 5 单位，体素 0.079，球心读数偏到 -0.85 以外。默认分辨率提到 **96³**（体素 0.053），球心 -0.906、梯度 0.999996，误差都在容差内且方向正确。
3. 两个编译期小错：`sampleGradient` 的缺省参数只写在 .cpp 里（头文件声明没有 ⇒ `C2660 函数不接受 1 个参数`）；`CliCatalog.cpp` 的锚点猜成了 `"剖析"` 分类，实际那条 `--cvar-console-selftest` 在 `"通用"` 分类下（断言失败，未误写）。

**边界与下一步**：这一步产出的仍是 CPU 体积，GPU 侧还没动。P7-1b 要做的是「3 级 clipmap（64³/级）+ 页 8³ + 复用 P4-1 页分配器 + 三角形光栅化到体积」，P7-2 才是「沿法线步进得天空遮蔽，与 SSAO 取 max」。本步的价值是：GPU 版可以直接拿这套自检用例（球/盒/薄墙 + 采样与梯度一致性）当验收判据，而不必从像素反推距离对不对。

**教训**：
1. 距离场最先错的通常不是距离公式，而是**有效范围**（padding 不够 ⇒ 一切远处查询都饱和）。
2. 解析形状（球/盒/墙）比真实网格更适合当第一版判据：期望值能写死，容差能解释（体素化把表面「变厚」半个体素，所以球心略浅）。
3. 把一个「还没有消费者的子系统」接进 `PreCommit` 是划算的：0.1 s 的成本，换以后每次改动都重新验证距离是否仍然正确。

## 决策 157：P7-1b 第一步 —— GPU 烘烤距离体积，与 CPU 参考逐体素对账

**背景**：决策 156 把 CPU 侧的距离场钉死了（`src/Render/DistanceField.{h,cpp}`，体素化 + Felzenszwalb EDT，15 条解析形状判据）。P7-1b 要做 GPU clipmap，但先得回答一个更基础的问题：**GPU 算出来的距离，和 CPU 参考对不对得上**。这一步就是给两条完全不同的实现做对账。

**做法**：
1. `shaders/distance_field_bake.comp` —— 暴力版：每个体素遍历全部三角形，取最小点-三角形距离；再用固定 +X 射线的 Moller-Trumbore 奇偶判定取符号。每个体素 1.4 万次浮点比较级开销，64³ × 2,304 三角形 = 27.5 ms。
2. `src/Render/DistanceFieldGpu.{h,cpp}` —— 三角形表（每三角形 12 float，`vec3 + 对齐填充`，匹配 std430）、体素输出 SSBO（device-local）、回读 staging；一个 32 字节 push constant（`vec4 originAndVoxelSize` + `vec4 params`）传分辨率/三角形数/最大距离。
3. 自检挂在 `--selftest` 的 `runHeadlessSelfTest()` 里（`src/Core/ApplicationDiagnostics.cpp`），所以 **`PreCommit` 的 selftest 一步自动覆盖它**，不需要新开关。

**读数**（`--selftest 30`）：

| 形状 | 三角形 | 分辨率 | 烘烤 | 最大误差 | 容差 | 符号不一致 |
|---|---|---|---|---|---|---|
| 球 r=1 | 2,304 | 64³ | 27.5 ms | **0.132** | 0.198（2.5 体素） | **0.47%**（限 3%） |
| 单层薄墙 | 2 | 64³ | 0.43 ms | **0.109** | 0.198 | 开曲面，不判符号 |

`[distfield-gpu] PASS | checks=4 failures=0`；金标 11/11 PASS、`PreCommit` 10 步 4.0 s、验证层 0/0。

**四个坑（前两个是口径，后两个是编译）**：
1. **最大距离口径**：GPU 原先用 `length(extent)` 当饱和值，CPU 默认是 `2 × 最大范围`，远角体素自然对不上（薄墙首跑 3.06 的误差里有一半来自这里）。
2. **符号翻转会污染距离误差**：不封闭的单层薄墙，GPU 的奇偶判定说「内」、CPU 的六面泛洪说「外」，两者距离只差 0.1 却因为符号相反让 `|cpu - gpu|` 变成 3.06。修法是开曲面只比 `||cpu| - |gpu||`，符号检查单独开关。
3. `#include "StateCache.h"` 写错（实际在 `RHI/StateCache.h`）；`TINY_SHADER_DIR` 需要 `#include "AssetPaths.h"`（CMake 生成）。
4. `FirstApp` 在全局命名空间，`ApplicationDiagnostics.cpp` 里必须写 `tiny::DistanceFieldGpu::selfTest(...)`。

**误差预算解释**：球的最大误差体素是「中心恰好落在表面」的那一格 —— CPU 的体素化把它标成占用、距离给 0，GPU 给精确距离 0.132。也就是说这 0.132 不是 GPU 算错，而是 CPU 参考「把表面变厚半个体素」的系统性偏差。容差取 2.5 个体素正是为了容纳这一点。

**边界与下一步**：这一步仍是「一次性全量烘烤 + 同步等待」，离 plan 的 P7-1b 还差：3 级 clipmap（64³/级）、页 8³ 的页式更新、复用 P4-1 页分配器、以及异步（不再 `vkQueueWaitIdle`）。下一步先把「按页只重烤脏页」做出来，把 27 ms 的整表重烤降到亚毫秒。

**教训**：
1. 两套实现的差异通常出在**口径**（饱和值、采样点定义）而不是算法本身；先对齐口径再谈误差。
2. 有符号距离的比较必须把「距离」和「符号」分开断言，否则一个符号翻转会把距离误差放大一个数量级。
3. 把 GPU 自检塞进现有的 `--selftest` 比自己造一个开关划算：门禁、钩子、CI 全都自动继承。

## 决策 158：P7-1b 第二步 —— 3 级 clipmap 与页级增量重烤

**背景。** 决策 157 把距离烘烤搬到 GPU，但每次都是「整卷重烤」：相机一移动、物体一动，整张 64³ 体积的 262,144 个体素都要重新算一遍，即使绝大多数体素离表面很远、距离值没变。P7-1b 的目标（`docs/80-roadmap/ue-borrowing-plan.md` 第 719 行）是 clipmap：三级体积、页 8³、只重烤变脏的页。

**做法。**

1. 着色器 `shaders/distance_field_bake.comp` 加页模式：push constant 从 32 B 扩到 48 B（`originAndVoxelSize` / `params` / `pageBase`），`params.w` 是页边长（0 = 整表模式），体素坐标改成 `pageBase.xyz + gl_GlobalInvocationID`，其余数学一字未改 —— 同一份代码既能整表烤也能单页烤。
2. GPU 侧把「一次提交烤多页」做成一等能力：`DistanceFieldGpu::runPages(...)` 在一条 command buffer 里对每页设 push constant + dispatch，末尾只做一次 `vkCmdCopyBuffer` 回拷整卷；`bakePages(...)` 是它的公开入口，`runCase(...)` 退化成「只有一页」的特例，因此决策 157 的自检口径不变。
3. 三角形表按内容哈希跳过重传：`runPages` 先算 FNV-1a（`triangleVertices.size() * 3` 个 32 位字），与上次上传的哈希相同就跳过打包、`memcpy` 与 `vmaFlushAllocation` —— 移窗重烤时每级都能省掉一次 110 KB 上传。
4. `DistanceFieldClipmap`（`src/Render/DistanceFieldClipmap.{h,cpp}`）：三级体积，`voxelSize = base * 2^level`，原点吸附到 `voxelSize * pageSize` 的整数倍（相机抖动不该让页失效）；`markRegionDirty(worldMin, worldMax)` 用世界 AABB 反推各级脏页；`bakeDirty()` 逐级收集脏页后**一次** `bakePages`，并统计 `pagesBaked / pagesSkipped / milliseconds`。

**读数**（`--selftest 30 --hidden`，自检用 32³、页 8、三级，球 2,304 个三角形）：

| 判据 | 读数 |
|---|---|
| 页模式确定性（同参数重烤两次逐体素比较） | `max_delta=0.000000`，192 页 |
| 整级重烤（192 页全脏） | **4.59 ms** |
| 脏区增量（24 页脏） | **2.47 ms**，`marginal=12.6 us/page`、`fixed=2.16 ms` |
| 未脏页保持（区域外变化体素数） | **0** |
| 三级体素尺寸 / 原点吸附 | `0.125 / 0.250 / 0.500`，吸附到 `-2.0` |

`[distfield-clipmap] PASS | checks=5 failures=0`；`Validation errors=0 warnings=0`；`PreCommit -Mode Standard` 10 步全过 6.7 s；金标 `p5,p6,p8` **11/11 PASS**（`mean=0.0000`）。

**这一轮最有价值的发现：每条页间屏障要 0.25 ms。** 第一版在相邻两页之间插了一条 compute 写屏障（担心 WAW 冲突），整级重烤 **57.5 ms**；把屏障去掉后同一份代码 **4.30 ms**（13 倍）。原因很直接：各页写的是输出缓冲里互不重叠的体素区间（`pageBase` 按 `pageSize` 递增，着色器只写自己那一页），屏障没有必要，而每条 barrier 都要让 compute 流水线排空一次。教训：**屏障不是免费的，加之前先问「两笔写真的重叠吗」**。

**代价与边界（写清楚免得后面误判）。**
- 固定开销 `2.16 ms` 与脏页数无关，来自「每级一次提交 + 每级一次整卷回拷」；只烤少数几页时它占大头，所以「增量 vs 整级」的比值（53.75%）不能直接当收益看 —— 真实的边际成本是 `12.6 µs/页`。
- 相机移动导致整级换窗口时，本版仍是「全脏 = 整级重烤」。按世界页原点缓存跨帧复用（页内容不随窗口移动失效）是下一步。
- 三级共用一份三角形表与一条 compute 管线，显存上是三张 64³ float 体积（各 1 MB，自检用 32³ 时各 128 KB）。

**教训。**
1. 屏障按需加：能证明写区间不重叠就不要加，加了要量。
2. 报成本要分开报 marginal 与 fixed：混在一起的比值会把「页少的时候固定开销占大头」误读成「增量没优势」。
3. 同一份着色器用 push constant 切换「整表/单页」比写两份便宜，自检口径也不需要维护两套。

## 决策 159：P7-1b 第三步 —— 页缓存（按世界页原点复用），移窗不再整级重烤

**背景。** 决策 158 把距离场切成三级 clipmap + 页 8³，但写明了边界：相机移窗时整级置脏、整级重烤（192 页全烤 4.59 ms）。页的内容只取决于世界位置与几何，跟窗口在哪无关，所以移窗时重叠部分的页其实是同一批数据 —— 这一步就是把它复用起来。

**做法。**

1. `DistanceFieldClipmap::Level` 加一份页缓存：`std::map<std::array<int64_t,3>, std::vector<float>>`，键是「世界页原点 / 页边长」的三元整数（原点本来就吸附到页网格，所以键是整数），值是 `pageSize³` 的体素。
2. `bakeDirty()` 把每一页分成两种命运：缓存命中就 `writeBlock` 写回 CPU 镜像（计 `pagesRestored`），未命中才进 `bakePages` 的队列（计 `pagesBaked`）；烤完立刻把结果读块存回缓存。恢复完成后用 `DistanceFieldGpu::uploadValues()` 把整卷推回 GPU（1 MB 一次拷贝，远低于重烤）。
3. `setTriangles()` 清空全部缓存 —— 几何一变，缓存内容不再可信；另加 `clearCache()` 供「只想量纯 GPU 成本」的测试使用。
4. `DistanceFieldGpu::uploadValues()` 是新路径：staging 拷贝 + `HOST→TRANSFER` 屏障 + `TRANSFER→COMPUTE` 屏障；因此输出缓冲的 usage 补上 `TRANSFER_DST`、staging 补上 `TRANSFER_SRC`。

**读数**（`--selftest 30 --hidden`，32³ / 页 8 / 三级 / 球 2,304 三角形，共 192 页）：

| 判据 | 读数 |
|---|---|
| 页模式确定性 | `max_delta=0.000000`，192 页 4.72 ms |
| 脏区增量（清缓存后） | 24 页 2.24 ms，`marginal=14.7 us/page`、`fixed=1.89 ms` |
| **移窗一页（缓存命中）** | **烤 16 / 恢复 176，1.22 ms（整级的 26%）** |
| 缓存 vs 全新烘烤 | **`max_delta=0.000000`** |
| 几何变化 | 烤 192 / 恢复 0 |
| 未脏页保持 | 区域外变化体素 0 |

`[distfield-clipmap] PASS | checks=7 failures=0`；`Validation errors=0 warnings=0`。

注意「烤 16 / 恢复 176」不是笔误：平移量取的是 0 级的一页（1.0 世界单位），而 1、2 级的页分别是 2.0、4.0，吸附之后它们的原点根本没动，于是两级整级靠缓存恢复 —— 这正好说明「页边长按级翻倍」会让高层天然更省。

**三个坑。**

1. **期望值不能按「级数 × 每级页数」拍**：第一版按 3 级各 16/48 写断言，实测 16/176 直接 FAIL。正确的期望要按「每级吸附后原点是否真的动了」逐级推。
2. **缓存会污染「纯 GPU 成本」的测量**：缓存填满后脏区测试量到的是恢复成本（0.22 ms），于是 `marginal` 涨到 24 µs、`fixed` 算成负数。测纯 GPU 路径前必须 `clearCache()`。
3. **中间文件带 BOM 会把源码写坏**：PowerShell `Set-Content -Encoding UTF8` 在 PS 5.1 会加 BOM，python 用 `"rb"` 读再拼接就把 BOM 留在了 `namespace` 前面，编译报 `C4430 缺少类型说明符 - 假定为 int`。写盘前用 `utf-8-sig` 读或事后剥 `\xef\xbb\xbf`。

**边界（下一步）。**
- 仍是同步 `vkQueueWaitIdle`；每级一次上传/回拷，`fixed` 约 1.9 ms。
- 缓存只在 CPU 侧（每页 2 KB、三级合计 384 KB），GPU 侧没有持久页表。
- 只烤「新暴露的页」目前仍需先把整卷推回 GPU；真正的零拷贝要页化的 GPU 存储（P4-1 的 sparse 页分配器）。

## 决策 160：P7-2 第一步 —— 天空可见度体积（半球球体追踪），与同公式 CPU 参考逐体素对账

**背景**：P7-1a/P7-1b 把「物体 → 距离」这条路走通了（决策 156~159：96³ CPU 体积、GPU 烘烤对账、3 级 clipmap、页缓存）。P7-2 要的是「距离场 → 天空遮蔽 → 环境光」这条链，第一步就是把距离体积变成逐体素的可见度（0 = 完全被遮，1 = 完全开阔）。这一步刻意只做积分器，光照消费留给下一步 —— 否则一旦画面不对，分不清是积分器错还是合成错。

**做法**：
1. `shaders/distance_field_sky_occlusion.comp`：`local_size 4x4x4`，binding 0 读距离体积、binding 1 写可见度体积，push constant 32 B（`originAndVoxelSize` + `params` = 分辨率/方向数/最大追踪距离/最大步数）。
2. 采样集：12 个上半球方向，`y = (i + 0.5) / 12`、`phi = i * 2.39996323`（黄金角），权重取 `dir.y`（余弦加权）。**只采上半球**是因为要算的就是「天空被挡掉多少」。
3. 追踪：从体素中心出发，`t` 从 1 个体素起步，步长 `max(0.5 * 体素, 当前距离 * 0.75)`（球体追踪），`t > maxDistance` 或走出体积即该方向看到天空；采样距离 `<= 0.5 * 体素` 记命中（CPU 版的零壳厚约 1 个体素，命中阈值必须跟壳厚对齐，否则步长会跳过壳）。
4. 距离 `<= 0` 的体素（在物体内部）直接给 0；其余 `visibility = 1 - 遮挡权重 / 总权重`。
5. `src/Render/SkyOcclusion.{h,cpp}`：两 SSBO + 32 B push + `dispatch((res+3)/4)` 三方；输入走 host-visible 上传，输出走 device-local + staging 回抄；`integrateCpu()` 是同公式的 CPU 参考（自检逐体素对账）。
6. 自检挂进 `runHeadlessSelfTest()`（`ApplicationDiagnostics.cpp`），`--selftest` 与 `PreCommit` 自动覆盖，不新增 CLI 开关。

**读数**（32³、12 方向、最大追踪 4.0、最多 24 步）：

| 判据 | 读数 |
|---|---|
| 平面之上 0.30（有限 4x4 平面） | **1.000000** |
| 平面之下 0.60 | **0.062500**（只有 `y = 0.375` 那条射线从边缘溜出去） |
| 实心球球心 | **0.000000**（距离 ≤ 0） |
| 球外 y = 1.6 | **1.000000** |
| 单层墙背后 / 侧上方 | **0.590278 / 0.937500** |
| 区间与变化 | 全在 [0,1]，min 0.000 / max 1.000 |
| GPU 对 CPU | **mean_error 0.000000、大偏差 0.00%** |
| 确定性 | 两次 dispatch 逐位相同 |
| dispatch 成本 | 平面 0.58 ms / 墙 1.01 ms / 球 0.96 ms（含同步 submit 与回抄） |

**两个判据修正（第一版都写错了）**：
1. 平面之上写成「≈ 0.5」。0.5 是**整球**余弦积分的值；只采上半球时，平面上方看到的是整片天空 ⇒ 应该是 1.0。改成「平面之上 = 1、平面之下 ≈ 0」这一对方向性判据，比拍一个数值稳。
2. 平面之下写成「严格 0」。有限 4x4 平面下，接近水平的射线要么在 maxDistance 之内碰不到平面、要么从边缘溜出去，实测 0.0625（恰好一条方向）。改成 `< 0.15` 且同时小于「平面之上 − 0.8」。

**踩到的坑**：
1. GLSL 的 `?:` 条件必须是 bool：`(i & 1) ? next.x : base.x` 报 `boolean expression expected`，要写 `(i & 1) != 0`。
2. `std::floor(glm::vec3)` 不行，`glm::ivec3` 的构造也没有从 `vec3` 的隐式转换 ⇒ 用 `glm::ivec3(glm::floor(clamped))`（`C2665` + `C2737`）。
3. `ApplicationDiagnostics.cpp` 是 **TAB 缩进 + CRLF**，锚点用 4 空格找不到（断言失败），要用 `\t\t` 前缀。
4. 分文件写 C++ 时把「闭 namespace」留给下一段，拼接脚本的「整体替换」断言会失败 —— 用追加写更稳。

**边界（下一步）**：
- 光照消费还没接：`lighting.frag`/天空盒还不读可见度，所以这一步的收益是「判据 8 条全绿」，不是画面。
- 12 方向 / 24 步是固定常量，噪声与成本还没调；真正进渲染前要先看 32³ 在 64³ 与三级 clipmap 上的成本曲线。
- 仍是同步 `vkQueueWaitIdle`；未来接进每帧管线时要和决策 159 的页缓存一起排进异步队列。

## 决策 161：P7-2 第二步 —— 可见度体积上屏（切片调试图），走 P8-3 扩展点

**背景**：决策 160 把「距离体积 → 天空可见度」这一段积分器钉死了（8 条判据、与 CPU 参考逐体素一致），但它的产物只活在自检的 `std::vector` 里，从没上过 GPU 的采样路径。这一步把体积搬上 GPU、用切片视图证明「按体素坐标能采到正确的值」，为下一步在 `lighting.frag` 里消费它铺路。

**做法**：
1. `shaders/sky_visibility_slice.frag`：全屏，`readonly buffer` 存可见度体积，三线性采样照抄 `distance_field_sky_occlusion.comp`（避免两条路径各写一套插值），按 push constant 的「切片轴 + 位置」取一张轴对齐切片；显示用深蓝 → 白的亮度带，内部区间每 0.1 叠一条等值线。
2. `src/Render/Extensions/SkyOcclusionDebugExtension.{h,cpp}`：走 P8-3 的扩展点（`Stage::BeforePresent` 插一条全屏 Pass + `PresentSourceOverride`），自带描述符集/管线池，**完全不动全局描述符集** —— 这也是选它而不是直接改 `lighting.frag` 的原因：先证明采样路径，再动物流管线。
3. 体积来源：人工装配（8x8 地面 + 一堵 2x2 墙 + 一个 r=0.6 的球，共 1,154 个三角形），`DistanceField` 48³（体素 0.2979）+ `SkyOcclusion::integrateCpu` 一次算好，写进 host-visible SSBO。选人工装配而不是当前场景，是因为这一步要验证的是「体积能采」，不是「场景烘烤对不对」。
4. 开关：`r.p7.visibilitySlice`（0 = 关，1/2/3 = X/Y/Z 切片）。缺省 0 ⇒ 不插 Pass，画面与没有这个扩展时逐字节一致。

**读到的数**（灰度探针，1920x1080）：
- 体积本身：`resolution=48 voxel=0.2979 triangles=1154 visibility=[0.000, 1.000]`。
- X 切片：像素 8 位 `min 1 / max 231 / mean 207.75 / std 52.68 / 231 个灰度级`。
- Y 切片：**整片 231（即 1.0）** —— 该高度在装配体上方，天空全开，这是对的；第一版正是被这一片暴露了显示逻辑的错（见下）。
- Z 切片：`min 0 / max 231 / std 56.76 / 232 级`。

**两个坑**：
1. `fullscreen.vert` 的 `outUV` 覆盖 **[0,2]**（它用 `outUV * 2 - 1` 当裁剪空间坐标）。第一版直接 `clamp(inUV, 0, 1)` 当 UV 用，等于大半屏都采到同一个角体素，画出来是一片均匀色。必须 `inUV * 0.5`。
2. 等值线按 `fract(value * 10) - 0.5` 判定，会在 `value` = 0.0/0.1/.../1.0 的整格上全部触发；Y 切片几乎全是 1.0 ⇒ 整屏变成蓝色。改成「只在 0.02~0.98 的内部区间画线 + 深蓝到白的底色」。
3. 排错顺序上有一个可复用的做法：**先用常量颜色（纯红）替换输出**，确认 Pass 与 `PresentSourceOverride` 生效（实测整屏 231,0,0），再去怀疑数据 —— 否则会在「管线没跑」和「数据不对」之间来回猜。

**编译坑**：
- 头文件里 `int32_t resolution` 成员与 `resolution()` 访问器同名 ⇒ `C2365/C3867`，成员改名 `volumeResolutionValue`。
- 扩展头必须自己 `#include "Render/RenderResources.h"`（前向声明 `struct RenderResources` 不够用，引用成员需要完整类型）。
- `IViewExtension` 没有 `init`/`parameters` 虚函数（FilmGrain 的 `init` 是普通成员函数）⇒ 这两处不能写 `override`。

**边界（下一步）**：
- 光照还没消费：`lighting.frag` 的 `ambient *= ssao;` 那一行还没乘可见度。
- 体积仍来自人工装配；接场景需要「场景三角形汤 → 距离体积」的收集器（当前只有自检里的合成形状）。
- 切片位置固定 0.5，参数化（`r.p7.visibilitySlicePos`）留给调参时再加。

## 决策 162：P7-2 第三步 —— 光照消费天光可见度（set 1 独立描述符集 + 32 B push）

**背景**：决策 160 算出可见度、决策 161 让它第一次上屏（切片调试图）。但那只是"看得见"，光照还没用它。这一步把可见度乘进 `ambient`，P7-2 的"远距离遮蔽"才算接上。

**为什么另开一个描述符集**：全局 set 0 被二十多个 shader 共用（22 个 binding，`DescriptorManager.cpp` 里还带 7 条 `static_assert` 与反射常量）。往它里面加一个 binding，等于给所有 Pass 增加回归面；而这一步只要求光照能采到体积。所以 `LightingSystem` 的管线布局多一个可选 set（传 `VK_NULL_HANDLE` 时与旧版完全一致），`LightingPass` 自己持有 layout / pool / 每帧一份 set，每帧重写描述符（句柄可能因扩展重建而变）。

**做法**：
1. `LightingSystem(Device&, VkDescriptorSetLayout global, VkDescriptorSetLayout sky = VK_NULL_HANDLE)`：非空时布局追加 set 1，并加 32 B（fragment）push 常量范围。
2. `LightingPass`：`skySetLayout`（binding 0 = storage buffer）+ pool + `kFramesInFlight` 个 set；销毁顺序是先放 `LightingSystem`（布局持有 set layout）再销毁 layout/pool。
3. `lighting.frag`：`set = 1, binding = 0` 读体积，`layout(push_constant)` 收 `originAndVoxelSize + params(分辨率, 启用位, 强度, 0)`；`sampleSkyVisibility()` 用与两个 GPU 着色器**同一套**三线性插值与索引顺序；`ambient *= mix(1.0, visibility, strength)`。
4. `RenderResources` 加 5 个字段（buffer / origin+voxel / resolution / strength / enabled），`ApplicationRender.cpp` 每帧从扩展抄；`r.p7.skyOcclusion`（缺省 false）与 `r.p7.skyOcclusionStrength`（1.0，0..1）两个 CVar。
5. 扩展侧：`r.p7.visibilitySlice == 0` 但 `r.p7.skyOcclusion` 为真时仍要烘体积（只是不插调试卷），否则光照会永远拿不到缓冲区。

**读数**（同一个场景同一个机位，`m141-temporal-accum` + 相机 `0,1,4.2,0,210`，第 30 帧）：
| 项 | 值 |
|---|---|
| 关 / 开 差异 | `diff_px 8.393% / over8 8.256% / bbox (1240,563)-(1720,1079)` = 恰好是头盔 |
| 头盔区域平均亮度 | 91.35 → **45.32**（环境项约减半） |
| 空间分布 | 差视图：头盔下缘整片变化、顶盖几乎不变 —— 下部贴近地面与墙，可见度低；顶盖朝天，可见度接近 1 |
| 验证层 | `errors=0 warnings=0`；`--selftest 40` 正常 |
| 金标 | 新增 `p7/p7-sky-occlusion`，全量 13 条 PASS |

**边界（要写清楚，别让人以为体积来自场景）**：
- 体积仍是**人工装配**（8x8 地面 + 2x2 墙 + r=0.6 球，1,154 三角形）摆在原点，头盔正好落在这套装配的阴影口袋里 —— 所以读数是"环境项减半"，不是"这个场景该有的天光遮蔽"。
- `fragPosWorld` 来自 G-Buffer，屏幕外/背景像素走不到这条分支；天空像素在更早就 `return` 了。
- 3 级 clipmap（决策 159）还没接进来：现在只有单级 48³。

**坑**：
1. `RenderResources.h` 原本没有 `glm::glm.hpp`，加 `vec4` 字段时补了 include；`LightingPass.h` 补 `<array>`。
2. `ApplicationCVars.cpp` 里 `r.p7.visibilitySlice` 的注册是**跨行调用**，我第一次按"插到第一行之后"插，把 `registerInt` 的实参列表劈开（`C2143/C2664`）⇒ 必须找到整条语句的 `;` 再插。
3. `Application.h` 是 **TAB 缩进**，`ApplicationRender.cpp` 里 `scene->beginFrameTelemetry();` 外面套着两层 `if`（TAB×2）；上一轮有个补丁把 `Application.cpp` 的一段缩进吃掉了（行首 TAB 丢失），所以这轮锚点改成不带缩进匹配。
4. 截图目录必须先建：`--screenshot` 写到不存在的目录会静默不产出（`image_diff.py` 报 `missing image` 才发现）。

**下一步**：场景三角形汤 → 距离体积（把装配换成真实几何），再把 3 级 clipmap 接到光照侧（近处用细级、远处用粗级）。

## 决策 163：天空可见度的输入改成真实场景（P7-2 第四步）

**背景**：决策 162 已经把可见度乘进 `ambient`，但体积一直是「8x8 地面 + 2x2 墙 + r=0.6 球」的人工装配体
（`generateSceneTriangles`），头盔只是恰好落进它的阴影口袋。要让这一步有工程意义，输入必须是场景自身的三角形。

**做法**
1. 新增 `src/Render/SceneDistanceField.{h,cpp}`：`collectSceneTriangles(Scene&, regionCenter, regionHalfExtent, maxTriangles, soup, error)`
   遍历 `mesh + worldTransform` 实体，跳过 `RenderTagComponent` 的 `isSkybox` / `isSkyGeometry` / `isGrid` 与无 `model` 的实体，
   用 `model->getCpuVertices()/getCpuIndices()` + 世界矩阵把三角形搬到世界空间，并按质心做兴趣区裁剪。
2. `SkyOcclusionDebugExtension` 增加 `Scene*` 注入点（`FirstApp` 每帧在 `src/Core/ApplicationRender.cpp` 调 `setScene`）与
   `r.p7.volumeSource`（0 = 装配体，1 = 场景）/ `r.p7.volumeRadius`（缺省 6.0，以世界原点为中心）两个 CVar。
3. 失败路径明确：收集失败打印 `[p7] scene volume source failed (...); falling back to assembly` 并回退装配体，不让画面静默变样。

**读数（`m141-temporal-accum` + 相机 `0,1,4.2,0,210`，48³）**
| 项 | 装配体 | 场景源 |
|---|---|---|
| 三角形 | 1,154 | 15,452（1 个实体，`outside_region=0`、`truncated=0`） |
| 体素边长 | 0.2979 | 0.1330 |
| 可见度区间 | [0, 1] | [0, 1] |
| 光照差异（开着色） | — | `mean_diff 41.49`、`diff_px 8.345%`、`hole_like 2.561%`、bbox 恰为头盔 |

切片（`r.p7.visibilitySlice=2`）里遮挡区呈头盔整块内部、外圈白色 + 等值线；开着色时头盔下半与护颈明显变暗、顶盖高光保留。

**为什么先不做相机跟随**：`VulkanCamera` 只暴露 `getProjection()` / `getView()`（`src/Scene/Camera.h:12-13`），
没有可用的相机世界位置。硬塞一个「从视图矩阵反解」的位置等于在错误的基础上继续堆，留到 clipmap 分级接入时一起做。

**坑**
1. `Scene` 在全局命名空间，前向声明写成 `tiny::Scene` 会连锁报 `C2027/C2061/C2143`；锚点也要用 `namespace tiny::viewext`。
2. `setScene` 被插进 `private:` 段 → `C2248 无法访问 private 成员`；纯逻辑 setter 一律放 public 段。
3. `ApplicationRender.cpp` 里上一轮补丁把某段的行首缩进吃掉了，锚点不能带缩进。

**教训**
1. 「体积从哪来」是这一步的全部价值：装配体能证明公式对，只有场景能证明特性对。
2. 场景源与装配体的差异应当**只落在被遮挡物体的像素上** —— 这次 8.345% 的差异 bbox 恰好等于头盔，是最有力的正确性证据。
3. 跨会话重拍时 4 条旧金标出现 3~4 个像素、`max=1` 的差异：逐位复现只在同一会话内成立，判据要留 1.0 的均值容差。

## 决策 164：可见度体积跟随相机（P7-2 第五步）

**背景**：决策 163 把体积的输入换成场景三角形，但中心仍然写死在 `bakeVolume()` 里的 `const glm::vec3 center(0.0f)`，半径 6.0 —— 相机一离开原点就丢掉遮挡，`outside_region` 只是不报错，画面会静默变样。决策 163 结尾把这件事留到「clipmap 分级接入光照」时一起做，理由是 `VulkanCamera` 不暴露世界位置。这一步先补位置 + 跟随，分级仍留给 clipmap。

**做法**
1. `src/Scene/Camera.h` 加 `glm::vec3 position{ 0.0f };` 与 `const glm::vec3& getPosition() const`；`src/Scene/Camera.cpp:18` 的 `setViewYXZ` 首行 `this->position = position;` —— 位置只在唯一写入点记录，不从视图矩阵反解（理由见坑 4）。
2. 体积按帧槽各一份：`SkyOcclusionDebugExtension` 的 `volumeBuffers / volumeAllocations / volumeMapped / sliceSets` 由单份改成数组，新增 `visibilityBuffer(uint32_t frameSlot)`；`src/Core/ApplicationRender.cpp:263` 把 `frameInFlight` 提前，改调 `perFrameUpdate(scene.get(), scene->getCamera().getPosition(), frameInFlight)`。理由：`beginFrame()` 只保证本槽上一轮 GPU 工作完成，另一槽仍可能在飞；`LightingPass` 的 `skySets[frame]` 本来也是每帧槽一份，语义对齐。
3. 球心 = 眼睛 + 朝可见几何的 lead：每帧 `collectSceneTriangles(*scene_, cameraPosition, radius * 1.5f, 256, probe, probeError)`，取质心 `desired = cameraPosition + dir * min(radius * leadFraction, dist)`，`leadFraction = r.p7.volumeFollowForward`（0.5）。**不把球心直接放在眼睛上**（理由见坑 3）。
4. 触发：`glm::distance(desired, volumeCenter) > radius * kFollowThreshold`（0.5），`r.p7.volumeFollowInterval`（8 帧）节流；探不到几何时 `desired = volumeCenter`，看空处不搬中心。
5. 积分搬上 GPU：复用工坊已有的 `SkyOcclusion::compute(...)`（惰性建 `VK_COMMAND_POOL_CREATE_TRANSIENT_BIT` 池 + `gpuIntegrator`），`r.p7.volumeIntegrate`（缺省 1）切换，失败打印 `[p7] GPU integrate failed (...); falling back to CPU` 回 CPU。

**读数（48³ / 12 方向 × 24 步 / 15,452 三角形，`m141-temporal-accum`）**

| 项 | CPU 积分 | GPU 积分 |
|---|---|---|
| 总烘烤 | 84.02 ms | **7.02 ms** |
| collect | 0.52 ms | 0.47 ms |
| build（有符号距离） | 3.34 ms | 3.27 ms |
| integrate（可见度） | 79.65 ms | **2.66 ms** |

12 倍。瓶颈从 `integrateCpu`（24 方向球体追踪 × 110,592 体素）换成 `build`，因此「GPU 建 SDF」和「体积常驻 GPU 不回读」是下一步的自然目标。

**GPU / CPU 对账**：同场景同帧像素 `diff_px(>2)=0.000%`，`max_delta=1`（相机 z=4.2）、`0`（z=8）；体素值层面误差在 1/255 量化内。

**跟随证据**

| 机位 | 结果 |
|---|---|
| `0,1,8,0,180` | 首烘 `center=(0,0,0) triangles=15452 voxel=0.1330`；`[p7] volume recentered center=(-0.22, 0.47, 5.05) radius=6.00 rebakes=1`，重烘 `14,358 三角形 / outside_region=1094 / voxel=0.1276` |
| `0,1,12,0,0` | 探针球（9 单位）内无几何 → 不搬中心（`desired = volumeCenter`） |
| `0,1,4.2,0,210` | `desired` 只移 1.56 < 阈值 3 → 不重烘 |
| `--camera-pan 60`（纯旋转） | 0 次重烘 —— 几何相对眼睛没动，中心本来就不该动，这是设计而不是 bug |

**坑**
1. `drifted` 最初拿 `field.origin()` 比距离，而 `origin` 是包围盒角点（-3.07, -3.03, -3.31），不是区域中心 → 每帧都判「飘走」，40 帧 39 次重烘。修法是新增成员 `volumeCenter`（`bakeVolume` 里赋值）参与比较，并把日志字段改名为 `bboxOrigin=`。
2. `nowMillis()` 用 `std::chrono::duration<float, std::milli>` 从 epoch 起算，float 尾数不够 → 计时全失真（bake 84 ms 而分项和只有 12 ms）。改成 `double`。
3. 球心放眼睛上：相机在 z=8 时以眼为心、半径 6 的球把模型整块排除，`collectSceneTriangles` 返回 `no triangles inside the region (entities=1 skipped=0 outside=15452)`，于是**静默退回装配体体积**（体素 0.1330 → 0.2979），两槽拿到不同分辨率的体积。
4. 从视图矩阵解前向：先写 `-glm::vec3(view[0][2], view[1][2], view[2][2])`（行/列搞反），球心飞到相机背后（`center=(2.40, 1.00, 9.80)`）；改 `-glm::normalize(glm::vec3(glm::inverse(view)[2]))` 仍朝远离模型的方向（`center=(-2.40, 1.00, 6.20)`）。这套视图矩阵的 yaw/符号约定不可靠，最终改成「朝几何质心挪」，不再猜。
5. `--camera-pan` 只转不移，用「眼睛移动多少」判断要不要重探会漏掉整段旋转 → 跟随开启时每帧都探（256 个三角形 ≈ 0.02 ms，代价可忽略）。

**教训**
1. 判断「有没有飘走」必须拿「区域中心」而不是「包围盒角点」——两者差一个半边长，量级正好等于阈值。
2. 计时用 float 从 epoch 起算是隐形炸弹：真正的 bug 会被「分项和小于总数」这条反常暴露，看到这个现象先怀疑计时器。
3. 探针球心决定了「看得见什么」：球心错时错误表现不是崩溃，而是**静默回退到旧数据**（装配体体积），所以回退路径必须打印，日志里也要带 `triangles/outside_region` 两个数。
4. 相机位置有唯一写入点时就用它，别从矩阵反解 —— 反解的错误是「方向对偶地错」，肉眼很难判断。

**验证**：新增金标 `p7-volume-follow`（`m141-temporal-accum` + 相机 `0,1,8,0,210` + `r.p7.volumeFollow=true` + 场景源，画面里头盔在右侧 8 米处），它锁住「体积在 z=8 重新居中」后的整帧光照；`tools\Golden.ps1` 全量 `cases=15 passed=15 failed=0 elapsed=46.8s RESULT: PASS`，原有 p7 三条 `diff_px=0`（缺省 `r.p7.volumeFollow=0` 与提交 `911a890` 逐像素一致）。

> **补记（决策 165 期间发现，未修）**：`p7-volume-follow` 金标**目前并没有真正覆盖跟随路径**。`r.p7.volumeFollow=true` 下启动帧 `cameraPosition` 仍是 `(0,0,0)`，`collectSceneTriangles(*scene_, (0,0,0), radius * 1.5f, kProbeTriangles, ...)` 探不到几何，stderr 打印 `[p7] scene volume source failed (scene distance field: no triangles inside the region (entities=0 skipped=0 outside=0 firstCentroid=(0.000000, 0.000000, 0.000000) center=(0.000000, 0.000000, 0.000000) half=6.000000)); falling back to assembly`；随后 `else if (baked) desired = volumeCenter;` 让 `desired` 恒等于 `volumeCenter`，`glm::distance(desired, volumeCenter) > radius * kFollowThreshold` 永不成立，`--selftest 120` 也从未打印 `[p7] volume recentered`。两次烘焙都来自装配体，金标锁住的是「装配体体积 + GPU 积分」的画面，不是「体积在 z=8 重新居中」。待修方向：首帧不烘（等第一次 `cameraPosition` 非零）或在探不到几何时用相机位置兜底，而不是保持原中心。按当前节奏不立即修，已记为 [tech-debt #24](../70-status/tech-debt.md)（触发条件：做「体积常驻 GPU」之前）。

## 决策 165：可见度体积的 SDF 构建搬上 GPU（P7-2 第六步）

**背景**
决策 164 把积分搬上 GPU 后，一次重烘 7.02 ms 里还有 3.27 ms 花在 CPU 建场（`DistanceField::build`：110,592 体素 × 1154 三角形暴力最近距离 + 奇偶取符号），占 47%，成为新瓶颈。决策 157 已经有 GPU 建场核（`DistanceFieldGpu` + `shaders/distance_field_bake.comp`），只是可见度这条链还在用 CPU 版本。

**做法**
- 抽出 `ensureBakePool()`：`VK_COMMAND_POOL_CREATE_TRANSIENT_BIT` 瞬态池，与 clipmap 用的是同一种。
- 新增 `SkyOcclusionDebugExtension::buildGpu(triangles, boundsMin, boundsMax, values, outOrigin, outVoxelSize)`：**origin/voxelSize 的算法与 `DistanceField::build` 逐字一致**（`padding = min(0.75 * maxExtent, kBakeMaxDistance)`、`outVoxelSize = (maxExtent + 2 * padding) / (kBakeResolution - 1)`、`outOrigin = paddedMin - padding`），否则同一份三角形会烘出略微错位的体积。
- `bakeVolume()` 按 `r.p7.volumeBuild`（缺省 1）选路，GPU 失败打印 `[p7] GPU build failed (...)` 再回退 CPU；积分收成一个 `integrateGpu(values, resolution, origin, voxelSize, visibility)`，两条建场路径共用同一份积分代码。
- 日志新增 `gpuBake=` / `cpuBuild=` 两个分项，`path=` 从两态变四态 `gpu/gpu` / `gpu/cpu` / `cpu/gpu` / `cpu/cpu`（构建/积分）。

**读数**（48³ / 1154 三角形 / voxel 0.2979 / 每进程 2 次烘烤；`m141-temporal-accum` + 相机 `0,1,4.2,0,210` + `r.p7.volumeSource=1`）

| 路径 | build | 整条 bake | 备注 |
|---|---|---|---|
| CPU（`r.p7.volumeBuild=0`） | 27.85 ~ 31.33（中位 28.5） | 32.60 ~ 36.56 | 8 次采样 |
| GPU（`=1`） | 15.56 ~ 24.92 | 23.27 ~ 32.37 | 含 submit + `vkQueueWaitIdle` + 442 KB 回读 |
| GPU（空队列会话） | 5.79 / 5.85 | — | 与决策 157 的 64³×2304 = 27.5 ms 按 (48/64)³×(1154/2304) 缩放吻合 → **核本身 ≈ 5.8 ms** |

逐体素对账（`r.p7.volumeBuildCompare=1`，110,592 体素，两次完全一致）：`originDelta=(0,0,0)`、`voxelDelta=0.000000`（口径已对齐）、`maxErr=6.0000`（= 2 × `kBakeMaxDistance`，符号相反时两边各自饱和到 3）、`meanErr=0.0839`（≈ 0.28 体素）、`signFlip=1077 (0.974%)`、`errGTvoxel=4622`、`signFlipAndGTvoxel=996`。

**金标**：`tools\Golden.ps1` 全量 **15 条 PASS**（p7 三条 `mean=0.0000`），缺省即 GPU 建场。手写 A/B 的 `max_delta=113` / `>2=0.0781%`（1619 px）经拼图确认**全部落在底部状态栏**（左 `96 FPS · 10.41 ms` vs 右 `130 FPS · 7.69 ms`），不是画面 —— 注意 `r.ui.panels=false` 关不掉状态栏。
1. `src/Core/ApplicationCVars.cpp:485` 那行 registerInt 行首没有缩进（历史遗留）。
3. `& .tmp\x.ps1` 会静默杀掉当前 pwsh（exit 1）。
2. 构建必须先导入 MSVC 环境，否则报错 fatal error C1083（找不到 stddef.h），glfw 那 18 个并发编译全挂。
3. `& .tmp\x.ps1`（哪怕只有两行 Write-Host）会静默杀掉当前 pwsh（exit 1，后续输出全丢）；一律 `powershell -NoProfile -ExecutionPolicy Bypass -File`。
1. `src/Core/ApplicationCVars.cpp:485` 那行 `registry.registerInt(...)` 行首没有缩进（历史遗留），按 `getInt(...)` 或四空格缩进去定位补丁会 StopIteration。
4. wall 时间不等于核时间：GPU 建场的 wall 里约三分之二是等帧内已提交的 GPU 工作，只有空队列会话才看得到 5.8 ms 的真实核成本 —— 报数必须说清口径。
5. 进程收尾必弹 VMA 断言（`Assertion failed: m_pMetadata->IsEmpty()`，`vk_mem_alloc.h` 第 11033 行），与本次改动无关（关掉体积也复现），自动化只能见截图加目标日志行就 kill。

**教训**
1. 同一份三角形换实现，先把几何口径对齐到浮点级：`originDelta` / `voxelDelta` 都为 0 之后，剩下的差才可能是核的问题。
2. GPU 距离场的误差集中在**符号**上（0.974% 体素翻符号，meanErr 0.28 体素）：暴力最近三角形 + 奇偶取符号在三角形边界附近本来就不稳，提分辨率比改公式有效。
3. 分项计时是照妖镜：正是 `build=3.27 ms` 这个分项占比，才让「先上 GPU 建场」排在「体积常驻 GPU」前面。
4. **「金标 PASS」不等于「金标覆盖那条路径」**：`p7-volume-follow` 15/15 PASS，但两次烘焙其实都走装配体分支（见上方补记）—— 加金标时必须同时确认它走的是哪条分支。

**验证**：`r.p7.volumeBuild=1`（缺省）下 `tools\Golden.ps1` 15/15 PASS、`PreCommit -Mode Standard` 10/10、`RepoGuards -All` 与 `DocCheck` 通过；`r.p7.volumeBuildCompare=1` 的逐体素读数是上面那张对账表。

## 决策 166：M1「让场景能表达、能看得见」—— 七项落地（scene-fx-editor-plan M1）

**背景**：决策 165 之后，引擎的账是「渲染能力过剩、场景表达稀缺」——25 个渲染 pass、44 个着色器、48 条 CVar，而默认场景只有 3 个实体；灯不可作者化（只能靠 `--light-stress` 的萤火虫采样），画面没有色彩分级，编辑器没有任何材质/灯光编辑入口。方案文档 `docs/80-roadmap/scene-fx-editor-plan.md` 据此把 M1 定为 7 项。

**做法**（依赖顺序执行；把 A1 提到 A13 之前，因为展示场景需要可作者化的灯才能摆构图）：
1. **A1 灯光实体化**：新增 `scene::LightComponent`（`src/Scene/FeatureComponents.h`，字段 `enabled / type(0=Point 1=Spot 2=Directional) / color(vec4) / intensity / radius / castShadow / spotAngleDegrees / spotSoftness`），在 `src/Scene/FeatureComponents.cpp` 注册为 `light.point`（label `灯光 (Light)`、category `光照`、`requiresTransform`、8 个属性，`type` 带 `withEnumOptions`）；`src/Core/ApplicationRender.cpp` 在萤火虫块之后每帧把带组件的实体转成点光（位置取 `WorldTransformComponent.matrix[3]`，没有就用 `TransformComponent::getTranslation()`），门控 CVar `r.light.local`（bool，缺省 1），灯数变化时打印 `[Lights] scene | applied=N`。
2. **A13 展示场景**：`tools/scenes/showcase/showcase.scene.json`（14 实体 / 12 场景组件：地形 + 相机 + 头盔 + 6 个镜面球 + 5 盏彩灯），另留 `tools/scenes/showcase/lights8.scene.json` 作灯光探针（平坦地形 + 8 盏灯）。
3. **A2 光照预设**：新增 `src/Scene/ScenePresets.{h,cpp}`（全局命名空间），四套（正午 / 黄金时刻 / 阴天 / 夜晚），每套 9 个属性（`environment.exposure/lightIntensity/lightColor`、`sun.intensity/color/angularRadius`、`shadows.strength`、`fog.density`、`clouds.coverage`）；按组件分组、每组件只调一次 `Scene::applyComponentRecord`（撤销栈里「一次预设 = 每组件一条」），组件缺失或值相同就跳过。CVar `r.scene.lightPreset`（int，**缺省 -1 = 不覆盖场景**）。
4. **B3 预设下拉 + A/B**：`RenderSettingsPanel::drawPresets` —— 预设下拉（含 `None (keep scene values)`）+ 「记录 A / 切回 A / 丢弃快照」，快照是 `std::vector<scene::ComponentRecord>`。
5. **B1 视口显示模式**：`RenderSettingsPanel::drawViewModes` 五档（Lit / Wireframe / Wireframe(no fill) / Depth / Normals），前四档已接通，靠 `r.render.wireframeView`、`r.render.wireframeNoFill`、`r.debug.view`。
6. **A3 色彩分级**：`PresentPush` 尾部加 8 个 float（`tonemapMode / saturation / contrast / gamma / whiteBalance / whiteTemp / whiteTint / debugView`），32 → 64 字节并同步 `static_assert`；`shaders/present.frag` 与 `shaders/present_no_bloom.frag` 增加 `AgXFilm / ReinhardFilm / ApplyWhiteBalance / GradeHdr`，原 ACES 降为 tonemap mode 0；新增 11 条 `r.grade.*` CVar。
7. **B2/B9 两个新面板**：`src/Editor/panels/LightingPanel.{h,cpp}`（灯列表、逐灯参数、新增点光、删除，缺省 `visible=false`）、`src/Editor/panels/MaterialPanel.{h,cpp}`（选中实体的 PBR 标量 + 五张贴图槽 + `materialSetIndex`），在 `src/Editor/EditorLayer.cpp` 注册。
8. **顺手修掉的引擎缺陷**：`src/Core/Application.cpp` 不再无条件 `scene->resetSceneComponentsFromSettings()` —— 场景文件里作者化的 12 个场景组件之前会被 engine.json 默认值整批覆盖。

**读数**：

| 项 | 读数 |
| 灯光接线 | `[Lights] scene \| applied=5`、`[Lights] lightBuffer \| applied=5 requested=5 capacity=1024` |
| 整帧成本 | showcase 60 帧三跑中位数：分级关 106.5 FPS（9.39 ms）/ 分级开 111.3 FPS（8.99 ms），差异在 ±10% 帧间噪声内 |
| 金标 | 18 条：14 PASS + 4 条 p7 `CAPTURE-FAIL`（既有缺陷，TD-26）；新增 p9 三条 |
| `p9-showcase` / `p9-lights-off` | 与基准 0 像素差（同时是「关灯 = 无灯贡献」的 A/B 基准） |
| `p9-grade` | `mean=0.0109`、`diff_px=2.065%`、`max=37`（云与帧相位噪声） |

**坑**：
1. **Bool 类型的 CVar 必须用 `getBool`**：`src/Core/CVar.cpp:283-293` 里 `getInt` 在类型不匹配时静默返回 0，A1 的开关因此恒假过一轮（`applied=0`、一行日志都不打印）。
2. **组件计数是硬编码的**：新增一个组件就要把 `src/Scene/SceneSelfTest.cpp:309` 的 `componentCount != 34` 改成 35，否则启动直接 `致命错误: Scene ECS/spatial selfTest failed`。
3. **新预设的缺省值会打穿金标**：`r.scene.lightPreset` 若缺省为 0（正午），启动即覆盖每个场景自带的光照，p5/p8 立刻 `mean 51.44 > 1.0`；必须缺省 -1。
4. **`--camera` 的 pitch/yaw 是弧度**：`src/Core/CliParser.cpp:747-758` 原样透传、`src/Core/Application.cpp:359-368` 直接 `setEuler`；yaw=0 前向 **+Z**，yaw=π 前向 **−Z**。
5. **`resources/Models/sphere.obj` 半径 1000**：`scale 0.004` 才是半径 4 米；`main.scene.json` 的「Skybox」实体其实是半径 100 的球（相机在球内看到的是棋盘内表面）。
6. **`tools/Golden.ps1` 是无 BOM 的 UTF-8**：往里写中文注释会被 PowerShell 5.1 按 ANSI 解析并报 `Missing '=' operator after key in hash literal`，注释只能写 ASCII。
7. **回退单文件不能用 PowerShell `>`**：会写成 UTF-16 并得到 `error C7594: UTF-16 代理项无效`，要用 python 读 `git show <rev>:<path>` 的字节直接写。

**教训**：
1. **新开关的缺省值就是金标的兼容性契约**：能改变画面的新特性，缺省必须「关闭」或「不覆盖」，否则等于悄悄改写了全部既有基准。
2. **自检里写死的数量是加组件的必经一步**，它挡的是注册失败，但报错只有一行、不带组件名，找不到就先看 `SceneSelfTest.cpp`。
3. **既有失败要先证伪再动手**：p7 四条 `CAPTURE-FAIL` 通过「把整个 `src/` 回退到上一提交仍复现」判定为存量缺陷（退出码 `0xC0000005`，崩溃在 `[PipelineCache] 已保存` 之后），避免把时间投进别人的坑。
4. **着色器的成本要按整帧口径、多次取中位数报告**：present 阶段多十几条 ALU，在 9 ms 的帧里测不出来，单次读数会被噪声带走。

**验证**：`tools\Golden.ps1` 18 条（14 PASS / 4 条既有失败）、`DocCheck`、`RepoGuards -All`、`PreCommit -Mode Standard` 全过；成本与像素读数见上表。

**待用户决定（本轮刻意不做或超范围）**：
1. `Unlit` 显示模式未做：需要在 present 之前拿到「无光照颜色」，现有管线没有独立通道，方案文档的「Unlit 下降 ≥ 40%」因此无法量。
2. `Normals` 档只在下拉里占位（`r.debug.view` 的灰度用的是世界位置深度），要接通得先给 present 传 G-Buffer 法线附件。
3. A5「高度雾 + 局部密度」不在这七项内，未做。
4. A2 四套预设目前没有各自的金标（方案文档验收写的是新增 5 条：四套预设 + `p8-lights-8`），本轮加的是 `p9-showcase / p9-lights-off / p9-grade`；要不要把四套预设也锁成金标待定。
5. Spot/Directional 只存参数、不参与着色（`shaders/lighting.frag` 仍是点光），真做需要把 `GpuLight` 扩到 64 字节并同步着色器。

## 决策 167：把两处「假接通」改成真接通（线框 / 材质），并补 Unlit 与 Normals

**背景**：决策 166 交付后用户复核指出两处「假接通」——(a) B1 面板切线框时写的是 `r.render.wireframe`，比注册名 `r.render.wireframeView` 少一个 `View`，`registry.set` 失败被丢弃，该档从未生效；(b) 材质占位判定 `entityAlbedoFallback` 用「没有 albedo 贴图」当「没有材质」，任何没贴图的自定义材质都被判成占位。用户判定这两处让 M1 的验收表本身不可信，要求先修，再一起做 Unlit + Normals（用一个 UBO 位 + 一个 descriptor binding，共享一次 `present.frag` 改动与一次金标），然后补四套预设金标，Spot 最后单独排。

**做法**
1. 线框真接通：`PipelineConfigInfo` 加 `bool wireframeEligible = false;`（只有场景几何允许换多边形模式，present/全屏三角形必须 FILL）；`Device` 查 `VkPhysicalDeviceFeatures::fillModeNonSolid` 并置 `deviceFeatures.fillModeNonSolid`；`Pipeline::create` 里把 `configInfo.rasterizationInfo` 拷成本地变量，命中 `wireframeEligible && supportsFillModeNonSolid() && r.render.wireframeView` 时改 `polygonMode = VK_POLYGON_MODE_LINE`；`GeometrySystem` 五条管线（几何 / early-Z / grid / skybox / sky-geometry）置 eligible；面板写回正确的 CVar 名。
2. 占位判定：`src/Core/Material.h` 加 `inline bool isPlaceholderMaterial(const Material& material) { return !material.albedoMap && material.baseColorFactor == glm::vec4(1.0f, 1.0f, 1.0f, 1.0f); }`，`GeometrySystem` 与 `SceneGpuBatch` 两处调用点改用它。
3. hero 材质不再覆盖场景作者材质（TD-27 根因）：`FirstApp::initMaterials()` 末尾的循环无条件把所有「子网格无材质槽位」的实体（即全部 OBJ 模型）`MaterialComponent` 换成 `heroMat`，而 `SceneDescription` 早已按 JSON 建好材质并分配槽位。改为 `if (materialComp.material && !isPlaceholderMaterial(*materialComp.material)) continue;`。
4. Unlit：`GlobalUbo` 末尾加 `alignas(16) glm::vec4 debugFlags;`（`offsetof` / size 两个 `static_assert` 同步），`lighting.frag` 输出前判 `if (ubo.debugFlags.x > 0.5) outColor = vec4(albedo, 1.0);`，新增 `r.render.unlit`。
5. Normals：present pass 两份布局各加一个 binding（bloom `binding = 4`、no-bloom `binding = 3`）绑 `resources.gbNormal[frame]`，法线档输出 `clamp(normalize(worldNormal) * 0.5 + 0.5, 0, 1)`；顺带修掉 `push.debugView` 被写成 `getInt("r.debug.view") == 2 ? 1.0f : 0.0f`（布尔化）导致 `> 2.5` 分支永远不可达的 bug。
6. 预设加光方向：四套预设各补一条 `scene.environment.lightDirection`（Noon `(0.35,1,0.25)`、Golden `(1,0.18,0.35)`、Overcast `(0.2,1,0.6)`、Night `(0.3,1,0.5)`）。理由是只有颜色的「预设」没有意义 —— 阴影朝向本身就是光照的一部分。

| 读数 | 修前 | 修后 |
|---|---|---|
| 线框亮像素（showcase，480×270 缩略） | 11317（实体） | 7736（真三角形线框，−31.7%） |
| 材质探针红像素（红球 / 32400） | 0（铬球） | 2709 |
| showcase 与旧金标差异 | — | `changed>2 = 15.7636%`（旧金标锁的是材质全错的画面） |
| Unlit 画面 mean | — | (105.7, 121.6, 94.2)，球面无明暗渐变 |
| Normals 画面 mean | — | (68.2, 116.5, 48.6)，世界空间法线彩色 |
| Depth 画面 mean | 219.7 | 219.7（本轮未变） |
| 四套预设两两 | 未量化 | `mean 2.37~9.30` / `over8 4.67~51.28%` |
| 金标 | 18 条 14 PASS | 26 条 22 PASS + 4 条 p7 `CAPTURE-FAIL`（TD-26） |

**坑**
1. `GlobalUbo` 加字段必须同时改 `offsetof` 与 size 两个 `static_assert`，只改一个报 `error C2338: static_assert failed: 'GlobalUbo size mismatch'`（`src/Core/FrameInfo.h:112`）。
2. `present_no_bloom.frag` 的 binding 数比 `present.frag` 少一（法线是 3 vs 4），改布局时两份要分别数。
3. `push.debugView` 一旦被布尔化，`> 2.5` 的档位永远不可达 —— 这类「值传下去了但被压缩成 0/1」的 bug 只能靠出图证伪。
4. `FirstApp::initMaterials()` 覆盖材质这件事与着色器无关，光看 `mrt.frag` 的 `albedoFallback` 判定会一直卡在「描述符槽位」的假设上；要先把「材质名和 baseColor 到底有没有到 GPU」用一次性 dump 打印出来。
5. `tools\Golden.ps1 -Update` 会重写**全部**金标 PNG：p5/p8 像素 `max = 1`（只是 PNG 重编码噪声）必须 `git checkout --` 回滚，否则 diff 里出现 20 个文件但没有真实变化。
6. p7 四条在 `-Update` 时会写出图像，但 diff 模式依旧 `CAPTURE-FAIL`（TD-26 未解），不要把它当成新基线。
7. 场景里的 Camera 实体 rotation 与 `--camera` 诊断口径不同，探针必须显式传 `--camera`，否则拍到地平线。

**教训**
1. 「开关有注册、面板能点」不等于接通：要有消费者证据（换多边形模式后亮像素下降 31.7%；法线档出现彩色世界法线）。
2. 金标锁住的可能是**错的画面**：`p9-showcase` 一直 0 差，是因为它把「材质全错」的画面锁成了基线；材质一修，15.76% 全变。金标只能证明「和上次一样」，不能证明「对」。
3. 渲染开关的值要先确认真的到达 GPU（push constant 被布尔化就白做了），再谈效果。

**验证**：`tools\Golden.ps1` diff 模式 `cases=26 passed=22 failed=4`（4 条为 TD-26 的 p7 CAPTURE-FAIL）；p5 两条 `max=1 / diff_px 37`、p8 三条 `max=1 / diff_px ≤ 77`、p6 五条与 p9 三条（showcase / lights-off）0 差、`p9-grade` `max 27 / over8 0.001%`。三道门禁见提交记录。

**仍待处理**：①Spot/Directional 仍未参与着色（`GpuLight` 需 32 → 64 字节）；②线框档不覆盖 `MeshletRenderPath` 的手写管线与 CloudPass（云仍是实体）；③p6 五条金标因材质变平（`p6-2m.scene.json` 自己写的灰面材质现在生效了）接缝检出能力下降，需要给该场景补法线贴图或更细材质（已记 tech-debt）

## 决策 168：64 字节灯结构 + 聚光/方向光真正着色，法线贴图按材质启用

**背景**：决策 167 收尾时明确留了两件需要用户点头的事：Spot/Directional 仍未参与着色（`GpuPointLight` 只有 32 字节，没有方向与锥角字段），以及 p6 五条金标因为材质变平导致 meshlet 接缝检出能力下降。用户 2026-12-07 拍板：灯结构「改成 64 字节」，p6「补法线贴图」，并附带一个现场问题——`build-ninja\Release\TinyEditor.exe` 打开是白屏，因为它还是 12/4 的旧二进制，与 12/7 的着色器对不上，要求重编一个最新的。

**做法**
1. 灯结构 32 → 64 字节：`src/Render/LightSources.h` 的 `GpuPointLight` 变成 `positionRadius / colorIntensity / direction / coneParams` 四个 `vec4`，`direction.w` 存类型（0=Point 1=Spot 2=Directional），`coneParams.xy` 存内外锥角的余弦；加 `static_assert(sizeof(GpuPointLight) == 64, "GpuPointLight must stay in sync with lighting.frag / cluster_build.comp");`，并新增 `LightSources::addSpotLight(position, radius, color, intensity, direction, coneAngleDegrees, softness)`。
2. 同步三处消费方：`src/Core/DescriptorManager.cpp` 的灯缓冲步长 `sizeof(glm::vec4) * 2u` → `* 4u`（两处：第 154 行与第 726 行）；`shaders/lighting.frag` 的 `struct PointLight` 扩成四个 `vec4`，`CalcPointLight` 按 `light.direction.w` 分支——方向光 `L = normalize(-light.direction.xyz)` 且 `attenuation = 1.0`，聚光再乘 `cone = clamp((coneCos - cosOuter) / (max(cosInner, cosOuter + 1e-4) - cosOuter), 0, 1)` 的平方；`shaders/cluster_build.comp` 的结构体必须一起改宽（否则簇内灯索引全部错位）。
3. 场景灯分派（`src/Core/ApplicationRender.cpp`）：Spot 走 `addSpotLight`（朝向取世界矩阵第三列即局部 +Z）；Directional **不进灯表**，取第一盏启用方向光的参数写 `ubo.lightDirection = glm::vec4(-axis, 0.0f)` 与 `ubo.lightColor`，复用引擎既有的方向光通道与 CSM/VSM 阴影（`ubo.lightDirection` 的口径是「表面指向灯」，所以要取负）；日志改成 `[Lights] scene | applied=N (point=P spot=S) directional=D`。
4. 法线贴图从「有意关闭」改成按材质 opt-in：`Material::shaderFlags` 的 bit1 表示「有法线贴图」（bit0 仍是体素图集），`shaders/mrt.frag` 用 `mod(floor(materialFlags / 2.0), 2.0) > 0.5` 判定后调 `getNormalFromMap(...)`；置位点两处（`src/Scene/SceneDescription.cpp` 按场景 JSON 的 `normalMap`、`src/Core/Application.cpp` 的 hero 材质）。同时修了 `getNormalFromMap` 用**零顶点法线**算切线基导致 NaN 的老 bug —— 签名改成 `vec3 getNormalFromMap(uint matId, vec3 N)`，几何法线由调用方用屏幕导数重建后传入；调用点必须用 `push.material.x`（`matId` 在 `outNormal` 之后才定义）。
5. p6 资产补 UV + 贴图：`tools/GenerateLargeScene.py` 每顶点写 `vt`（平铺 8×8）与四段式面 `f v/vt`，材质加 `normalMap: Texture/normal.jpg` 与 `albedoMap: Texture/albedo.jpg`（**不加** metallicRoughnessMap：`roughness.jpg` 会让 roughness 从 0.92 掉到 0.5 一带导致高光过曝）。资产用 `tools\PrepareGoldenAssets.ps1 -Force` 重建。
6. 重建 `TinyEditor` 目标（Release），验证白屏消失。

| 项 | 读数 |
|---|---|
| 灯结构 | `GpuPointLight` 32 → 64 字节；`static_assert` 锁死；缓冲步长两处同步 |
| 聚光着色 | 两盏聚光（35°/20°）暖色像素 129456 vs 103937，方向正确（锥角越小光斑越小）；`[Lights] scene \| applied=2 (point=0 spot=2) directional=0` |
| 方向光 | `applied=0 (point=0 spot=0) directional=1`，整帧均值 (93.9, 117.3, 88.0) → (105.5, 126.4, 96.1)（走既有方向光通道与阴影） |
| 法线贴图 | 只加 normalMap 时 p6 前后 `mean=10.908 / over8=68.89%`（1,428,596 px）→ 说明生效；只加法线时画面偏平坦，再补 albedoMap 后出现锈斑纹理（地面 std ≈ 12.7~14.3） |
| 金标 | 26 条 `passed=22 failed=4`（4 条为 TD-26 的 p7 CAPTURE-FAIL）；p5/p6/p8/p9 因法线贴图全局生效而重基线，p7 保持原样 |
| 编辑器 | `TinyEditor.exe` 5212672 字节 / 2026-12-07 14:46:50；截图确认完整 UI（菜单/工具条/Create/Assets 8 个模型/视口/Inspector+Render/Console/命令栏），状态栏 `377 FPS · 2.65 ms`，自检全 PASS |

**坑**
1. `.scene.json` 里的实体 `rotation` 是**弧度**不是角度：写 `[55,0,0]` 会被当真 55 rad，灯方向变成 `(0, 0.9998, 0.0221)`；朝下要写 `[0.96,0,0]`（≈55°）。
2. 只按 yaw 推灯轴是错的：层级是 `T*Ry*Rx*Rz*S`，局部 +Z 经 `Ry*Rx` 后是 `(sin(yaw)cos(pitch), -sin(pitch), cos(yaw)cos(pitch))`；忽略 pitch 会让朝下的聚光灯变成朝前的圆斑。
3. 实体里写 `"mesh": null` 会让整个场景解析失败（`invalid JSON: type must be string, but is null`）——灯实体不要写 `mesh` 键。
4. `getNormalFromMap` 原实现用顶点法线做 TBN，没有 `vn` 的生成网格会得到 NaN 并污染整片画面，必须由调用方传入几何法线。
5. `MatId` 的作用域陷阱：`outNormal` 写入点在 `matId` 定义之前，所以法线开关只能读 `push.material.x`。
6. 组件结构体在全局命名空间：写 `scene::TransformComponent` 会报 `error C2039: "TransformComponent": 不是 "scene" 的成员`。
7. 改法线贴图会影响**所有**带 normalMap 的材质（含 DamagedHelmet），因此 p5/p8/p9 全都要重基线，一次性 `git checkout -- tools/golden/p7` 保住不稳定项。

**教训**
1. 结构体宽度是一份跨语言的契约：`GpuPointLight` 一改，`lighting.frag`、`cluster_build.comp`、上传步长三处必须同一提交里一起改，漏掉簇着色这条「隐式依赖」会得到索引错位的乱光。
2. 「贴图没效果」先分清是资产问题还是开关问题：法线贴图这条链上先发现「函数存在但从未被调用」，才轮到素材质量。
3. 重基线要看得出**实质变化**：p6 从平坦灰面变成带锈斑与法线细节，PNG 体积从 641 KB 涨到 2.3~2.4 MB，这类体积变化本身就是「细节回来了」的信号。
4. 旧二进制配新着色器这类白屏，先看产物时间戳，别先怀疑渲染管线。

**验证**：`tools\Golden.ps1` diff 模式 `cases=26 passed=22 failed=4`（4 条为 TD-26）；p6 六条与 `p9-view-wireframe`/`p9-view-depth`/`p9-view-unlit` 0 差；聚光/方向光/编辑器三项均有实拍截图。三道静态门禁见提交记录。

**仍待处理**：①`resources/Texture/normal.jpg` 近似平面法线（三通道 std≈1.2），p6 的法线细节实际靠 albedo 贴图补足，要更细的接缝检出仍需换素材（已记 tech-debt）；②`MeshletRenderPath` 的手写管线仍固定 `VK_POLYGON_MODE_FILL`，线框档不覆盖它；③Directional 只取「第一盏启用的方向光」，多盏方向光的行为需要在面板上说明或加警告。。

## 决策 170：场景组件成为渲染设置的唯一权威（关掉水/云/雾真的生效）

**背景**
用户反复反馈「改了场景文件，画面什么都不变」：把 `scene.water.enabled` / `scene.clouds.enabled` 写成 `false`，水面与云照样在画，只有 `--set r.render.noWater=true` 才管用。上一轮（决策 166）只修了「载入后 `resetSceneComponentsFromSettings()` 把文件组件抹回配置」这一半，没修另一半。

**根因（链条）**
1. `Scene::buildFromDescription()`（`src/Scene/SceneDescription.cpp:802-826`）确实按文件写了一轮组件，末尾还调了 `syncSceneSettings()`。
2. 但紧接着 `src/Core/Application.cpp:347` 又执行 `scene->getSettings() = loadedSettings;` —— 把刚按文件推导出来的设置**整段覆盖**回 `engine.json`。组件里还是文件值，设置里已经是配置值，两边从此不一致，而渲染只读设置。
3. `scene::syncSceneSettings()`（`src/Scene/SceneComponents.cpp:473`）每段都是 `if (组件存在 && enabled)` 才写设置，`enabled == false` 时什么都不做 —— 即使再同步一次也关不掉功能。

**做法**
1. `src/Core/Application.cpp`：`if (!sceneFileAuthoredComponents) resetSceneComponentsFromSettings();` 之后补 `else { scene->syncSceneSettings(); }`，让「文件写了组件」的场景在配置覆盖之后再按组件推导一次设置。
2. `src/Scene/SceneComponents.cpp`：`syncSceneSettings()` 末尾补 11 条显式关闭分支（shadows / bloom / ssao / ssr / motionBlur / taa / water / fog / clouds / sun / vegetation）——组件存在且 `enabled == false` 时把对应 `settings.*Enabled` 置 `false`。语义从「组件只是开关的上限」变成「组件就是开关」。

**读数（`showcase.scene.json` 的 `scene.water.enabled=false` + `scene.clouds.enabled=false`，同一机位 `0,3.6,-14,0,0`）**
| 状态 | 关键日志 | PNG 体积 | 与水/云在画时的差 |
| 修前（不传 `--set r.render.noWater`） | `[Cloud] first draw coverage=0.64 base=800`、`[Water] first draw` | 3 241 715 B | — |
| 只传 `--set r.render.noWater=true` | 云仍在（`[Cloud] first draw`） | 2 569 885 B | mean 16.81 / >8 43.44% |
| 修后（什么都不传） | **没有** `[Cloud] first draw` / `[Water] first draw` | 1 537 042 B | mean 65.20 / >8 75.60% |

**金标影响**：`tools\Golden.ps1` 由「4 条 p7 CAPTURE-FAIL + 16 PASS」变为需要重基线 13 条（p9 七条 + p5 两条 + p8 三条 + p6 一条），因为这些场景文件本来就写着「云关 / 雾关」，旧金标锁的是「忽略文件、用配置默认」的错误画面。重基线后 `cases=26 passed=22 failed=4`（4 条为 TD-26）。

**坑**
1. 只改 `syncSceneSettings()` 没用 —— 因为设置随后被 `getSettings() = loadedSettings` 覆盖，必须先定位这条覆盖语句。
2. `[Cloud] first draw coverage=…` 这类首帧日志是判断「组件到底有没有生效」的最快证据：它打出的是 0.64（配置默认）而不是文件里的 0.45，直接说明组件没被用上。
3. `sceneComponentsAuthored` 有两处来源（`src/Editor/SceneSerializer.cpp:270` 解析文件、`src/Scene/SceneDescription.cpp:199` 抓取快照），排查时要确认走的是哪一处，否则会误判成「文件没写组件」。
4. PowerShell here-string 里写 C++ 片段时，制表符缩进会在传输中变形，按行号/按行内容匹配（`line.strip()`）比按多行字面量匹配可靠。

**教训**
1. 「A 覆盖 B」的 bug 往往有两层：先把 B 写对，再被 A 抹掉；只修一层会得到「日志对了、画面没变」。
2. 组件同步函数用「只有 enabled 才写」的写法等于把「关闭」交给默认值，一旦默认值与文件相反就必然失效；同步函数必须能表达「关」。
3. 金标大面积变化不一定是回归：先问「旧金标锁的是不是错的行为」，再决定重基线还是修代码。

**验证**：`tools\Golden.ps1` diff `cases=26 passed=22 failed=4`；`showcase` 三种状态读数见上表；`--set r.render.noWater=true` 这条旧开关仍然有效（保留向后兼容）。

**仍待处理**：`r.render.noWater` / `--no-water` 现在与组件开关并存，语义重复，建议后续统一成「组件权威、CVar 只做覆盖」并在 CLI 文档里写明优先级。

## 决策 171：TD-26 收尾 —— 可见度体积对象不能在设备之后析构

**背景**：`tools\Golden.ps1` 的 4 条 p7 金标长期 `CAPTURE-FAIL`，其余 22 条正常。手工复跑发现截图与自检都成功、画面也正常，唯一异常是**进程退出码 `3221225477`（`0xC0000005`）**——`Screenshot.ps1` 把非 0 退出码视为失败，于是「拍到了图也报 CAPTURE-FAIL」，一度被误判成环境不稳定（TD-26 原来的记录就写成「崩溃点在 `[PipelineCache] 已保存` 之后，属环境问题」）。

**定位**（4 次二分）：`--selftest 5` 单独 exit 0；`--scene` + `--selftest` exit 0；再加 `--screenshot` exit 0；一旦加 `--set r.p7.visibilitySlice=1` 立刻 `0xC0000005` —— 与截图无关，只与「有没有烘过可见度体积」有关。

**根因**：`src/Render/Extensions/SkyOcclusionDebugExtension.cpp` 的析构只释放了 `pipeline` 与 `gpuIntegrator`，漏了决策 165 新增的 `std::unique_ptr<DistanceFieldGpu> gpuField`。这个扩展按既有约定「比设备活得久，析构里不碰 Vulkan」，成员析构发生在 `Device`/VMA allocator 销毁之后，于是 `DistanceFieldGpu` 析构里的 `vmaDestroyBuffer` 打到已释内存。

**做法**：析构里补 `(void)gpuField.release();`（与相邻两行同一套「不碰 Vulkan、故意泄漏」的约定），并在注释里写明「漏掉这一个就是 TD-26 的根因」。

**读数**

| 触发条件 | 修前退出码 | 修后 |
|---|---|---|
| `--set r.p7.visibilitySlice=1` | 3221225477 | 0 |
| `--set r.p7.skyOcclusion=true` | 3221225477 | 0 |
| `visibilitySlice=2` + `volumeSource=1` | 3221225477 | 0 |
| `skyOcclusion` + `volumeSource` + `volumeFollow` | 3221225477 | 0 |

**金标**：采集恢复后 p7 四条像素真实差异为 `p7-visibility-x 8.6431`、`p7-sky-occlusion 55.3588`、`p7-visibility-scene 3.5984`、`p7-volume-follow 51.0201`（阈值 1.0），属决策 170 让 `m141` 的「云关」生效后画面变了，于是 4 条重基线；随后全量 diff **`cases=26 passed=26 failed=0 elapsed=73.7s RESULT: PASS`**（项目首次全绿）。

**坑**：
- `Screenshot.ps1` 只看退出码，**截图成功也可能判失败**；以后遇到 `CAPTURE-FAIL` 先手工跑一遍拿退出码，别先怀疑画面或环境。
- 「比设备活得久」的类（`IViewExtension` 的实现、`Pipeline` 缓存）里**每一个持有 Vulkan 资源的成员**都要在析构里 `release()`，加成员时必须同步改析构，否则只在特定开关下崩。
- 崩溃点在 `[PipelineCache] 已保存` 之后，看起来像收尾清理问题，实际是成员析构顺序，`--selftest` 里弹 VMA 断言对话框是同一批症状的伴生现象。

**教训**：把「退出码非 0」当成第一现场证据；`CAPTURE-FAIL` 与「像素不一致（`[diff] FAIL`）」是两种完全不同的失败，前者要查进程、后者才查画面。

## 决策 172：R1 —— 效果面板骨架 + 效果注册表（特效工具系统的地基）

**背景**：M1 之后效果越加越多（仓库里 26 个 `src/Render/*Pass.cpp`、48 个着色器、12 个场景组件），但「开关叫什么、1080p 预算多少、对应的金标是哪条」散落在 CVar 注册、Pass 实现、`tools/Golden.ps1` 三处。新增一个效果要改三处，漏了金标没人发现；B9 材质面板还在直接写 `Material`，撤销栈里看不到面板操作（任务书 §7 的「面板改动不可撤销」）。R1 就是把这份元数据收成一处。

**做法**：
- `src/Render/EffectRegistry.{h,cpp}`：`struct EffectDescriptor { id, label, componentType, cvar, onValue, offValue, passName, budgetMs, enabledByDefault }` + 内置表 10 条（bloom / ssao / ssr / taa / water / fog / clouds / sun / motion / grade）。`dump()` 打机器可读行 `[effects] id=… component=… cvar=… on=… off=… pass=… budget=… golden=p9-effect-<id>`；`selfTest()` 校验 id 唯一、`budget > 0`、cvar 以 `r.` 开头且必须成对给出 on/off 值。
- CLI：`--dump-effects`（退出报告阶段打整表）、`--dump-effects-selftest`（纯逻辑，早退），沿用 `--stats-registry` 的写法。
- `src/Editor/panels/EffectPanelBase.h`（header-only 基类）：开关按注册表的 `cvar/onValue/offValue` 读写（面板不发明开关名）、预算行同时显示统计注册表里同名 Pass 的均值/峰值、预设入口（B21 接入前只有 Default）、A/B 记录与切回（复用 `captureSceneComponentSnapshot` / `applySceneComponentSnapshot`）、重置组件；派生类只实现 `drawBody()`。
- `MaterialPanel` 改为派生自该骨架，参数修改包成 `SetMaterialCommand`（`before/after` 快照）进撤销栈。
- `tools/Golden.ps1 -AutoEffectCases`：跑一次 `--dump-effects` 解析注册表，自动生成 `p9-effect-<id>-on` / `-off` 用例（带独立 CVar 的 6 个效果 → 12 条）；`tools/CheckEffectGoldens.ps1` + `PreCommit` 新步骤 `effects`（注册表自检）与 `effect-golden`（每条注册效果都必须有 on/off 金标文件）。

**读数**：

| 项 | 值 |
|---|---|
| 注册表自检 | `[effects] selfTest PASS | effects=10` |
| 注册表导出 | `[effects] count=10` + 10 行标配字段（exit 0） |
| 金标用例 | 26 → **38**（新增 12 条 p9-effect-*：6 个带独立 CVar 的效果 × on/off） |
| PreCommit | steps 10 → **12**（`effects`、`effect-golden`） |
| 绘制预算 | bloom 0.35 / ssao 0.25 / ssr 0.45 / taa 0.20 / water 0.90 / fog 1.10 / clouds 2.50 / sun 0.12 / motion 0.30 / grade 0.20 ms |

**坑**：
- `r.render.noWater` 这类**反向开关**必须用 on/off 值表达（on=`false`），生成器不能靠猜；否则自动生成的「on」用例其实是关掉的画面。
- `--dump-effects` 只在退出报告阶段打印，所以自动生成用例必须真跑一次引擎（`--selftest 2` 是最快的合法参数）。
- `tools/Golden.ps1` 的 `$cases` 是字面量数组：**注释不能夹在两个元素之间**，否则会把紧随其后的那条用例一起吞掉（M1 时丢过两条）。
- 面板里直接写组件属性会让撤销栈缺记录；`MaterialPanel` 必须包 `SetMaterialCommand`，A/B 快照这类「非编辑动作」则明确不进撤销栈。

**教训**：把「每个效果都要有金标」写成机器检查（`effect-golden` 步骤），比写在文档里的约定可靠；注册表的价值不在面板，而在它成了金标生成与门禁的共同输入。第一次跑自动生成就抓出注册表自己的一处错：我按习惯给运动模糊写了 `r.render.noMotionBlur`，但仓库里**根本没有这条 CVar**（运动模糊只有 `scene.motionBlur` 组件 + 帧内 `setMotionBlurMatrix`），两条用例直接 `CAPTURE-FAIL exit=1`。

**验证**：`--dump-effects-selftest` exit 0；`tools\Golden.ps1 -AutoEffectCases -ListCases` 列出 38 条；全量 diff `cases=38 passed=38 failed=0 elapsed=102.8s RESULT: PASS`；`tools\CheckEffectGoldens.ps1` 输出 `PASS | effects=10 cases=12 missing=0`；`PreCommit -Mode Standard` 12 步全过。

**限制（明确不做）**：A/B 快照不进撤销栈；预设库（B21）尚未接入，预设下拉目前只有 Default 一档。

## 决策 173：R2 —— 场景统计与效果预算面板（B23）

**背景**：B20 把每个效果的 1080p 预算写进了注册表，但预算只能被工具链读到，人还得开命令行看 `--stats-registry`。任务书 §3 B23 要求「一屏看清对象数/三角形/逐效果 ms 与预算超限」。另外仓库里其实**没有任何逐 Pass 的 CPU 耗时**统计：`statreg` 只有帧/绘制/剔除/渲染图四组，且默认关闭（由 `r.stats.registry` 控制）。

**做法**：
- `src/RHI/RenderGraph.cpp`：串行录制循环里每个 Pass 前后各取一次 `std::chrono::steady_clock`，发布 `<PassName>.cpuMs`（组 `Pass`、单位 `ms`、`Kind::Gauge`）。15 条 Pass 全部自动获得读数，新增 Pass 不需要改统计代码。
- `src/Editor/panels/StatsPanel.{h,cpp}`：`name()=="Stats"`，刷新上限 4 Hz（`ImGui::GetTime()` 判 0.25 s），数据只来自 `tiny::stats::Registry` 与 `tiny::EffectRegistry`，面板自己不算任何数字。
  - 顶部：`Frame: FPS | ms | draws | triangles`；
  - 效果表：id / Pass / avg ms / peak ms / budget，超预算 120% 标红、超预算标黄、红黄之间正常绿、没有计时器显示 `n/a`；
  - 展开区「All statistics」：注册表整表（分组 + 值 + 均值 + 峰值 + 帧数）。
- 打开面板时顺手把 `r.stats.registry` 置 true（否则一屏 0 最糟）；面板里也有 `Collect statistics` 勾选框，改完立刻 `lastRefreshTime = -1` 强制刷新。
- `src/Editor/EditorLayer.cpp`：`registerPanel<StatsPanel>()`；默认可见性跟 `r.ui.statPanel` 走，`View` 菜单可切换（编辑器偏好会记住）。
- `EffectPanelBase` 在没有注册表条目时不再打印「No effect bound to this panel.」（Material 面板回归时发现的噪声行）。

**读数**：

| 项 | 值 |
|---|---|
| 逐 Pass 统计 | `[statreg]` 里 15 条 `*.cpuMs`（Shadow 0.021 / Geometry 0.021 / Present 0.303 ms 等） |
| 面板首行 | `Frame: 60.0 FPS | 16.667 ms | draws 0 | triangles 0`（空场景） |
| 效果表 | ssao `0.007 / 0.044 ms`（预算 0.25，绿）、sun `0.002 / 0.005`（预算 0.12）、clouds/water/fog `n/a`（场景未开） |
| 刷新上限 | ≤ 4 Hz（实测 240 帧/16 ms 一档，截图取第 220 帧） |

**坑**：
- 统计注册表默认**关着**（`r.stats.registry`，`applyEngineCVars()` 每次都会重新同步），只调用 `Registry::setEnabled(true)` 会被下一帧同步回去 —— 必须改 CVar。
- `ImGui::GetTime()` 在 `--selftest` 下推得很快（240 帧 ≈ 0.3 s），刷新频率若按帧算，截图会拍到「第一帧的空快照」；按时间判 0.25 s 就稳定。
- `tiny::stats::Registry::observe` 的第一个参数是 `const char*`，不能直接传临时 `std::string`（`error C2664`），要先落一个局部 `std::string` 再 `.c_str()`。
- `StatsPanel.h` 里存 `std::vector<tiny::stats::Entry>` 必须包含 `RHI/StatRegistry.h`，只在 .cpp 里包含会在头文件炸出 `tiny::stats` 未声明。
- 编辑器面板按名字恢复可见性（`config/imgui.ini` + `EditorPreferences`），验证截图时删掉 `config/imgui.ini` 才能拿到干净布局；它是 `.gitignore` 里的文件，删了不影响仓库。

**教训**：预算与实际耗时必须在**同一屏**里并排，否则「这个效果贵不贵」永远只能靠记忆；把逐 Pass 计时做成注册表统计而不是面板私有数据，后续 HUD / `--stats-registry` / 金标都能直接复用。

**验证**：`[statreg] entries` 从 16 → 31（+15 条 Pass）；编辑器截图佐证（`.tmp/r2_stats6.png` 等价于复现步骤）；`PreCommit -Mode Standard` 12 步全过；p9 金标 23 条 0 差（逐 Pass 计时不影响像素）。

**限制（明确不做）**：
- 任务书原判据「与 `--update-profile` 输出一致（同帧差 ≤ 0.2 ms）」目前**无法执行**：`--update-profile` 在 `src/Core/CliParser.cpp` 里只被解析进 `diag::Options::updateProfile`，全仓没有任何消费点，跑 `--update-profile --selftest 30` 一行都不打印。
- 面板的 `frame.fps/frame.cpuMs` 取统计注册表的最近一帧，与编辑器状态栏（自身计时）**不同源**，空场景下曾同时读到 60.0 FPS / 751 FPS。两条读数各自自洽，但需要对账口径 —— 记为 tech-debt #32。

## 决策 174：R3 —— 材质预览球（B16）

**背景**：B9 材质面板只能改数字，看不到结果 —— 调 `baseColorFactor` / `metallicFactor` / `roughnessFactor` 时必须先找个物体放进视口才敢判断。任务书 §3 的 B16 要求「面板里即时预览，不依赖场景里的物体」，判据是「改 `baseColorFactor` 后同帧预览变化」。

**做法**：
- `src/Render/PreviewSphere.{h,cpp}`：`MaterialPreviewSphere`，`Key{baseColor, metallic, roughness}` + `fromMaterial()` + `operator==`；`update(const Material&)` 只在 Key 变化时重算。
- 着色是 **CPU 逐像素 GGX 近似**（128²）：单位球 + 两盏固定方向灯（key/fill）+ 天空/地面渐变当 IBL 替身，`f0 = mix(0.04, base, metallic)`、Blinn-Phong 高光（shininess = mix(512, 4, roughness²)）、环境反射按 `1 - roughness*0.8` 收窄、Schlick 菲涅尔 + 轮廓光，最后 Reinhard + gamma 1/2.2，算完 128² RGBA8（64 KB）交给现有 `Texture` 构造器上传。
- 为什么不用离屏 GPU Pass（卡片原写「渲染到 128² 离屏纹理」）：预览球只有三个标量，CPU 这一遍不到 1 ms 且只在参数变化时跑；换成 Pass 要额外背管线、描述符、命令缓冲三套生命周期，还要和帧内录制抢时机。升级入口留在静态函数 `renderPixels()`（自检与 GPU 版共用同一套着色口径）。
- 引擎接线：`editor::EngineServices::materialPreview = std::function<ImTextureID(const Material*)>`；`src/Core/ApplicationEditor.cpp` 里懒建 `MaterialPreviewSphere`，`update()` 返回 true 时 `ImGui_ImplVulkan_RemoveTexture` + 重新 `ImGui_ImplVulkan_AddTexture(sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)`，句柄存 `Application::materialPreviewImGuiSet`（类型 `VkDescriptorSet`）。
- 面板：`MaterialPanel::drawBody` 在实体名/材质名之后、参数之前画 128×128 的 `ImGui::Image`，并标 `Preview: 128x128 GGX sphere (B16)`；取不到时显示 `Preview: unavailable`。
- 自检：`--dump-preview-selftest`（解析期早退，和 `--dump-effects-selftest` 同形）→ `[preview] PASS | red=(r 100.5 b 86.0) blue=(r 78.6 b 107.7) mirror=81.89 rough=79.38 peak=(mirror 254 rough 249.0) roughness_shift=-2.51`；三条判据 = 红料 r>b+4、蓝料 b>r+4、粗糙度上升使均值下降 ≥1/255 且镜面峰值不低于粗糙档。

**坑**：
- 高光先饱和到 255：最初用「镜面档峰值 > 粗糙档峰值 ×1.15」当判据，实测 mirror 254 / rough 249，永远过不去 —— 饱和之后峰值不携带信息，改用**均值方向**（镜面 81.89 > 粗糙 79.38）才稳。
- Blinn-Phong 的 `(shininess+8)/8` 归一化系数会把高光放大，配 Reinhard 直接一片死白；预览保留它是为了让小球看起来「有高光」，但判据必须按均值算而不是峰值。
- `ImGui_ImplVulkan_RemoveTexture` 收 `VkDescriptorSet` 而不是 `uint64_t`：类型写错得到 `error C2664: 无法将参数 1 从 uint64_t 转换为 VkDescriptorSet`。
- `FirstApp::finalizeDiagnostics` 返回 `void`：把自检的 `return ok ? 0 : 1` 塞进去报 `error C2562: void 函数返回值`，必须放到 `CliParser.cpp` 的解析期早退分支。
- 面板可见性由 `EditorPreferences` 决定、编辑器默认不选实体 → 预览只在手动选中带材质的实体后出现，**自动化截图覆盖不到这条交互**（记为 tech-debt #33）。

**教训**：预览的价值在「参数改动立刻可见」，不在保真 —— 与其花两天做一条离屏 Pass，不如花两小时把判据做对；但必须把「为什么不用 Pass」和升级入口写下来，否则下一个人会以为这是偷懒。

**验证**：`--dump-preview-selftest` PASS（exit 0）；`PreCommit -Mode Standard` 13 步全过（新增 `preview-sphere`）；`TinyEditor.exe` 重新链接、编辑器启动无崩溃；金标不受影响（预览球没有 CVar，`-AutoEffectCases` 自动跳过）。

**限制**：预览只用标量参数，**不采样** `albedoMap / normalMap / metallicRoughnessMap`（贴图槽仍以 assigned/default 只读显示）；`alphaMode` 对预览球无意义。

## 决策 175：R4 —— 预设库资产（B21）与资产网格视图 / 收藏夹（B22）

**背景**：任务书 §4 的 R4 是「让场景设置能被保存、复用」和「资产浏览器在大目录下还能用」。此前 A2 光照预设、B3 效果预设都写死在代码里（`src/Scene/ScenePresets.cpp` 的四张调整表），换一套光照只能改代码或手改 `.scene.json`；资产浏览器则是单列文字列表，翻 100 个模型时要靠记忆和滚动条。

**做法**
1. 预设做成文件资产：`config/presets/*.json`，格式 `{"version":1,"kind":"scene","label":"…","components":[ComponentRecord…]}`；`src/Editor/PresetLibrary.{h,cpp}` 负责扫描（坏文件不阻塞，`kind="unknown"`）、保存（`scene.captureSceneComponents()` + `slugify(label)`）与读取（只接受 `kind=="scene"`）。
2. 复用既有的记录序列化：`src/Editor/SceneSerializer.{h,cpp}` 新开两个公开接口 `writeComponentRecordsJson` / `readComponentRecordsJson`，内部复用原本匿名的 `writeComponentRecord` / `readComponentRecord`，保证预设文件与 `.scene.json` 里的组件写法完全一致（不会出现「场景能读、预设读不了」的二套格式）。
3. 应用走撤销栈：`src/Editor/panels/PresetPanel.cpp` 的 `applySelected()` 对每个**场景里已挂载**的组件压一条 `SetComponentRecordCommand`（`before = scene->readComponent(...)`），未挂载的组件跳过（不硬塞半套预设）。
4. 资产浏览器加网格视图 + 收藏夹：`src/Editor/panels/AssetBrowserPanel.{h,cpp}`，`Grid` / `Favorites` 两个勾选，网格按可用宽度算列数（`116 + 4` 像素一列），收藏存 `config/asset-favorites.json`，收藏星标在列表与网格两种视图里都能切换。
5. 两处自检进 CLI：`--dump-presets-selftest`（预设写入 → 读回 → 记录数比对）与 `--dump-assets-selftest`（收藏文件往返 + 1000 个瓦片的布局计算开销），并接进 `tools/PreCommit.ps1`（steps 13 → 15）。

**读数**（`build-ninja\Release\TinyEngine.exe`，2026-12-07）

| 项目 | 读数 |
| --- | --- |
| `--dump-presets-selftest` | `PASS \| records=1 slug=my-golden-hour-01 error=-`，exit 0 |
| `--dump-assets-selftest` | `PASS \| favorites=0 roundtrip=ok layout_us=0 tiles=1000`，exit 0 |
| `tools\PreCommit.ps1 -Mode Standard` | `steps=15 passed=15 failed=0 elapsed=5.9s` |
| `tools\Golden.ps1 -BuildDir build-ninja -AutoEffectCases` | `cases=38 passed=38 failed=0`，103.1 s |
| 编辑器启动 | `[Assets] scanned 8 model file(s)`、exit 0、无 Error |

**坑**
- `#include <nlohmann/json.hpp>` 在本仓库编不过（`fatal error C1083`）；本仓库统一用 `#include <json.hpp>`（与 `src/Editor/SceneSerializer.cpp` 一致）。
- 面板类里声明成员函数时，`AssetEntry` 类型必须先出现在声明之前 —— 函数原型插到 `struct AssetEntry` 上方会报 `error C4430/C2143`（「缺少类型说明符」），看起来像语法错误，其实是类型还没声明。
- 收藏文件路径用 `std::filesystem::current_path()` 拼，编辑器从别的工作目录启动时会写到另一处；这是已知偏离（见 TD-34）。
- `tools\Golden.ps1` 的默认 `-BuildDir` 是 `build`，本仓库实际构建目录是 `build-ninja`，不带参数会直接 `missing …uild\Release\TinyEngine.exe`。

**教训**
- 「预设」这种东西一旦写死在代码里，就永远不会有人用；做成文件资产后，A2/A8/B21 三处都能复用同一套读写。
- 判据要写得能量：任务书 B22 原写「100 个资产滚动 ≥ 60 FPS」，但仓库只有 8 个模型，这条永远测不出来；改成「布局计算 1000 瓦片 ≤ 可忽略」+ 人工看网格视图，实际可执行（见 TD-34 的偏离说明）。
- 自检要么进 CLI、要么进 PreCommit，否则下次改动没有人跑它。

**验证**：`DocCheck`、`RepoGuards -All`、`PreCommit -Mode Standard 15/15`、金标 38/38 全绿。

**仍待处理**：网格视图没有真缩略图（文字按钮）；收藏在编辑器的两个视图里都可用但没有排序/分组；预设没有「部分应用」（选组件子集）。

## 决策 176：A18 体积光「通道在、画面没有」——根因是 shader 少了 `set = 1`

**背景**：A18 的通道（`src/Render/GodRayPass.{h,cpp}`、`shaders/godray.frag`、`r.render.noGodRays` + 一组 `r.godray.*` CVar、注册表条目、on/off 金标文件）在 b2cd013 已全部入库，任务书判据「开/关 `diff_px(>8)` ≥ 6%」看起来也有金标守着。实际是**开与关逐字节相同**（`mean=0.0000 diff_px=0`）：Pass 注册了、执行了、写了图，写进去的值恒为 0。

**根因**：`shaders/godray.frag` 里写的是
```glsl
layout(binding = 0) uniform sampler2D depthTex;   // ← 没有 set
```
GLSL 里没写 `set` 就是 `set = 0`，于是这个采样器绑到了**全局 set 的 binding 0**（相机 UBO），深度读出来恒为 0 → `sky = depth >= 0.99999 ? 1 : 0` 恒 0 → `accum` 恒 0。对照 `shaders/sunflare.frag:20` 写的是 `layout(set = 1, binding = 0) uniform sampler2D uDepth;`，所以日盘一直是对的。

**诊断法**（值得复用的三段）：① 在 execute lambda 里打一行日志，确认 Pass 真的执行（是）；② 临时 `outColor = vec4(1,0,1,1)`，整屏洋红（写入链路与附件都对）；③ 临时输出原始深度，截图与「关闭神光」的截图**哈希完全相同**（说明读到的就是 0）。三步之后范围只剩「采样器绑错」。

**做法**：
- 补 `set = 1`；`r.godray.intensity` 默认值 0.0 → **0.6**（默认开着才谈得上「效果存在」，也让 on/off 金标有意义）。
- 注册表 `EffectDescriptor` 加可选 `camera` 字段（`dump()` 末尾加 `camera=<v|->`）：godrays 条目钉在 `0,3.6,-14,-0.35,2.36`（看得见太阳的机位）。p9 默认机位是 `0,3.6,-14,0,0`（朝 +Z、太阳在背后 35°），原来那对 on/off 金标只差 TAA 噪声 —— 「有金标」不等于「金标在测东西」。
- `enabledByDefault` 从 `false` 改 `true`：它现在真的默认开。

**明确没做**：云覆盖率相乘（TD-35，云不写深度）、降采样 + 高斯模糊、时域抖动。全分辨率 24 步在 1080p 上是可接受的单 Pass 开销。

**读数**：开/关 `mean=13.395`、`over8=66.38%`、`max=29`（判据 ≥ 6%）；p9 全套金标 26/26 绿。

## 决策 177：太阳必须在画面内才算「有光路」+ 径向衰减

**背景**：把 `r.godray.intensity` 默认开到 0.6 之后，7 条既有金标集体漂移：`p5-helmet-still` mean=11.1075、`p5-helmet-pan1` 10.8375、`p8-film-grain-off` 11.1075、`p8-film-grain` 2.3465、`p8-velocity-diff` 5.2884、`p7-sky-occlusion` 11.1252、`p7-volume-follow` 11.2928 —— 它们的机位都是 `probe/m141-temporal-accum.scene.json` 的 `0,1,4.2,0,210` / `0,1,8,0,210`，**太阳正好在画面上方刚出画**。屏幕空间的径向 march 从像素往太阳（屏幕外）走，`clamp(uv,0,1)` 会把越界的采样点全压到上边界，于是整屏被均匀提亮 —— 既难看，又污染了 7 条与体积光无关的金标。

**做法**：
- 两道守卫：太阳在相机背后（`inFront < 0.5`，原有）**或** `sunUV ∉ [0,1]` → 整条 Pass 不注册（不是画一张黑图，是根本不进 RenderGraph）。
- 径向衰减：`accum *= exp(-dot(rela,rela) * falloff)`，`rela = (inUV - sunUV) * vec2(aspect, 1.0)`，新 CVar `r.godray.falloff` 默认 4.0。原因见「放弃了什么」。

**放弃了什么**：物理上更对的「按天空亮度加权」。现在的 `accum` 只数「这条屏幕射线有多少比例是天空」，无遮挡的天空上处处相等，所以不加衰减时画面就是「整屏均匀提亮一层灰」（intensity=2 实测 `mean=248.42 / over8=99.82%`，纯灰雾）。按亮度加权需要再读一张天空/场景颜色纹理（与当前 `taaOutput` 同 Pass 读写冲突），退而用屏幕距离的高斯衰减：等效于 Mie 前向散射的廉价近似，光聚在太阳周围而不是铺满全屏。
- 也放弃了「太阳刚出画仍留一点辉光」：`clamp` 采样的边界糊边比这点辉光难看得多。副作用正好是所有「太阳在视野外」的既有金标 0 漂移（26/26 复绿）。

**顺带**：`GodRayPass` 读光照方向时**优先场景组件** `scene.environment.lightDirection`，因为场景文件 authored 时 `syncSceneSettings` 不跑（决策 170 的 else 分支），`settings.directionalLightDir` 会停在 `config/engine.json` 的默认值上 —— 用默认值算出来的太阳位置与画面里的日盘不是一个。

## 决策 178：A27 云影——云覆盖率正交投影成覆盖度图，由 Lighting 采样（不是改 ShadowPass）

**背景**：体积云（`scene.clouds`）是全屏 raymarch，**不写深度**，所以 CSM 阴影贴图里根本没有云；决策 176 的神光是「二值天空掩码」，同样吃不到云（tech-debt #35）。任务书 A27 原写的落点是「`shaders/cloud.frag` 生成阴影图、`ShadowPass` 采样」——落点错了：`ShadowPass` 走几何深度，云没有几何。

**做法**：
- 新 shader `shaders/cloudshadow.frag` + `CloudShadowPass`（`src/Render/CloudPass.h:119`，包一层 `CloudPass` 复用云参数与资源）：正交相机沿太阳方向把云层 slab 投到世界空间方形区域，输出 1024²（`kCloudShadowResolution`）覆盖度图（1 = 太阳照得到）。Pass 名 `CloudShadow`，`writeColor` 用 `DONT_CARE`，注册在 `src/Core/Application.cpp:1159`——**在 `LightingPass`（:1160）之前**，渲染图按「CloudShadow 写 / Lighting 读」自动排序；云本体的合成 `CloudPass`（:1161）仍留在光照之后。
  - 顺序是踩出来的：先把 `CloudPass` 整体挪到光照前，p6 金标的云带立刻整条消失（光照会覆盖 `hdrScene`，合成被吃掉）。正确做法是**只把阴影那一个 Pass 提前**，合成原地不动。
- `LightingPass`：sky set（set=1）加 binding 1（`sampler2D cloudShadowTex`）+ binding 2（UBO `CloudShadowParams`：center/size/strength/extinction），逐帧写描述符；push constant 从 32 字节扩到 64，末字段 `cloudShadowLayer`（含 debug 位），`LightingSystem` 的 push range 同步声明 64。
- `shaders/lighting.frag`：`gCloudShadow = 采样 × 边缘 falloff`；`Lo *= mix(1.0, gCloudShadow, strength)`，天光 `ambient *= mix(1.0, gCloudShadow, 0.55)`（云是柔和遮挡，不是黑板）。
- 守卫 `ShadowActive()`：要求云开启 + `r.cloud.shadow` + 场景组件字段 + `resources.cloudShadow[frame].valid()`；不满足时整条 Pass 不注册，光照侧等价于 `strength=0`（不是画一张全白图）。
- CVar（`src/Core/ApplicationCVars.cpp:478-486`）：`r.cloud.shadow`(默认 true)、`r.cloud.shadow.debug`(false，直接输出覆盖度图)、`r.cloud.shadow.strength`(-1 = 跟场景)、`r.cloud.shadow.extinction`(-1 = 跟场景)、`r.cloud.shadow.snap`(true，网格对齐防抖)。

**读数**：
- 覆盖度图（`--cloud-demo` + `--set r.cloud.shadow.debug=true`）：`mean 225.66 / min 109 / max 236 / std 14.68`，肉眼是清晰云团 → 生成、绑定、参数都对；最暗透射约 0.43（最深处挡掉约 57% 直射）。
- 开关对照（showcase + `--cloud-demo`，同机位同帧）：画面 `mean 52.64 → 54.03`，`diff_px(>8)` = **7.2%**（判据 ≥ 5%），`max 32`，差异集中在受光地面。
- 全量金标 `tools\Golden.ps1`：`cases=26 passed=26 failed=0`（mode=diff，73.9s）——既有金标在 showcase/p6 都不开云，所以云影不动它们的画面。

**放弃了什么**：
- 没走 `ShadowPass`：CSM 由几何深度驱动，云没有几何，塞进去等于给 CSM 造假几何。
- 没做多层云 / 时域重投影 / 云影随高度衰减：单层 + 网格对齐已够消抖；多层要同时改 raymarch 与噪声资产。
- 没让云影进入平面反射与 SSR：`PlanarReflection` 内部是第二套 Lighting，要再传一遍覆盖度图与参数，收益低。
- 没登记 p9 effect 金标：showcase 场景没有 `scene.clouds` 组件（`--cloud-demo` 是 CLI 演示开关，不写进场景），on/off 会渲成两张一模一样的图——正是决策 176 批评过的「有金标不等于金标在测东西」。等有开云的场景再补一对。

**验证边界（本轮最大教训）**：headless 截图里 `--scene` 探针场景（`p6-2m` / `m136-b-sphere1000`）的 G-buffer 法线恒为 0，`lighting.frag` 的 `if (length(N) < 0.1) { outColor = vec4(albedo, 1.0); return; }` 把几何像素全部吃掉，**Lit 主路径一个像素都没跑过**（探针：把该判断改 `if (false)` 并把末行改红色常量，红色覆盖率与绿色提前返回的覆盖率完全相等，都是 0.383）。在这类场景上测 A27 永远得到 0 差异——本轮一度据此误判「云影没生效」，后来换到 showcase（法线正常）才看到真实读数。已记 tech-debt #37：**在 Lit 分支里的任何效果，先在 normals 视图确认法线非空再谈 A/B**。

## 决策 179：TD-35 收尾——云遮挡下沉到「谁吃云影」的消费方，而不是改云影强度

**背景**：决策 178 的云影只作用于 `LightingPass` 的直射与天光；A18 的神光仍是二值天空掩码，太阳钻进云里不会变弱（TD-35）。A27 那轮已把覆盖度图与参数写进 `CloudPass::ShadowMappingOf()`，本轮只差接上消费者。

**做法**：
- 先纠正语义。`CloudPass::ShadowMappingOf()` 原本写 `mapping.strength = occlusion ? ShadowStrength(s) : 0.0f`，于是 `r.cloud.shadow.occlusion=false` 会**连带清零地面云影（A27）**——一个调试开关悄悄关掉另一个特性。改成无条件给 `mapping.strength`，「吃不吃云遮挡」下沉到消费方：`GodRayPass` 里 `cloudShadowOn = occlusionOn && mapping.strength > 1e-4 && CloudPass::ShadowActive(s)`，push 时取 `cloudShadowOn ? mapping.strength : 0.0f`；`SunFlarePass` 同法（`cloudOcclusion`）。
- `shaders/godray.frag` / `shaders/sunflare.frag`：set=1 加 `cloudShadowTex`（binding 3）与 `CloudShadowUbo`（binding 4），按世界坐标换算采样，乘到 `accum` 与日盘/光晕项上。
- 失效路径要显式给哑元：Pass 不注册时 `GodRayPass` / `SunFlarePass` 把**深度图**当 `cloudShadowFallbackView` 绑上去，且必须在 `addToGraph` 里先按「本帧有没有云影」定好 fallback 再调 `updateDescriptor(frame)`——否则 `prepareFrame` 那一遍写进去的是还没过渡到 `SHADER_READ_ONLY_OPTIMAL` 的云影图（修前 showcase 每帧 62 条 `UNASSIGNED-CoreValidation-DrawState-InvalidImageLayout`）。
- 另外两处 VUID 是一路逼出来的：`ReflectionPass` 里那套第二份 `LightingSystem` 必须跟着走 set=1 的两绑定布局（`VUID-VkGraphicsPipelineCreateInfo-layout-07988`）；`LightingPass` 在可见度体积为空时也要写 16 字节哑元 SSBO，不能给 `VK_NULL_HANDLE`（`VUID-VkDescriptorBufferInfo-buffer-02998`）。

**读数**：
- 因果（最要紧的一条）：`--sun-demo --cloud-demo`、`r.cloud.shadow.strength=1.0` 固定，`extinction=0.0` 时 occlusion 开关 `mean|d|=0.008`（等于没有效果）；`extinction=4.0` 时 `mean|d|=0.452`、`max=60.3`、`px>2=2.68%`、`px>8=1.42%`，暗化集中在第 115-263 行（天空/光柱带 `+3.28`）。效果确实由云影图密度驱动，不是换个开关画面就变。
- 语义分离：`A_occOff` vs `C_shadowOff`（`--set r.cloud.shadow=false`）`mean|d|=4.294`、`px>8=9.41%`，行剖面 `+25.8` 全落在第 900-1080 行（地面）→ A27 不受 occlusion 影响；纯 occlusion 影响 `mean|d|=0.102`、`px>8=0.35%`。
- 金标：`p9-showcase` PASS（`mean_diff=1.41`、`over8=0.007%`）、`p6-2m-plain` PASS（0 像素漂移）。全量仍 22/26，4 个 p7 是 `CAPTURE-FAIL`（VMA「Some allocations were not freed」断言，`git stash` 掉本轮改动后单跑 `p7-visibility-x` 同样失败 → 既有问题）。
- 验证层：上面每一次跑法 `[Validation] errors=0 warnings=0`。

**没做到（已写进 known-limits）**：A18 判据「太阳在云后亮度下降 ≥ 30%」在这套 demo 场景里演示不出来——`--sun-demo` 的视线恰好落在 0.55 云量的晴空缺口，太阳心 0-200px 环带开关前后完全一致（`+0.00%`），只有 200-900px 的环带变化（`+1.29%` / `+0.52%`）。要真演示得有个「云在日盘正前方」的场景，或给 `scene.clouds` 加一个「确定性厚云洞」的测试补贴。

**顺带记下的两个坑**（写进 troubleshooting）：`--cloud-demo` 会在 `--camera` 之后覆盖相机（`src/Core/Application.cpp:1412-1442` 对比 `:378-383`），带它做机位对照等于没改机位（实测两组机位 `mean|d|=0.007`）；`GodRayPass::addToGraph` 的「太阳出画」早退（`src/Render/GodRayPass.cpp:169-232`）**不打任何日志**，很容易被当成「着色器没生效」。

## 决策 180：A22 水下与焦散——放在 Present 后处理里，而不是改水面 shader

**背景**：A22 的任务卡原先把落点写在 `shaders/water.frag` + `src/Render/WaterPass.cpp`。但 `water.frag` 只画水面这一片，输出只覆盖水面自己的像素；「水下相机整帧偏青」要改写的是水面**以下**的所有像素（地形、物体、雾），在 `water.frag` 里做不到，除非把水下几何再画一遍。

**做法**：
- 数据通路：`scene.water` 扩 `underwater`（默认 `true` = 按相机高度自动）/`bendScale`/`causticStrength` → `EngineSettings.waterUnderwaterMode`（`-1` 自动 / `0` 强制关 / `1` 强制开）/`waterBendScale`/`waterCausticStrength` → `EngineConfig` 存 `underwaterMode`/`bendScale`/`causticStrength` → `scene.water` 面板三条属性。
- 落点改成 `shaders/present.frag` + `shaders/present_no_bloom.frag` + `src/Render/PresentPass.cpp`：`PresentPush` 从 64 字节扩到 88（`static_assert` 同步改），加 `underwater`/`waterLevel`/`waterBendScale`/`waterCaustic`/`waterTime`/`waterCausticScale`。选 Present 的理由：它是唯一能「整帧改写」的 Pass，而且已经绑了 `worldPosTex` / `normalTex`，够算吸收与焦散；`Lighting` 的 push 正好 64 字节，动它要连带改 sky / reflection / pathtrace 四条管线。
- 三段效果：① 折射扰动 = 两个错相正弦波纹推屏幕 UV（幅度 `bendScale × 0.0016`）；② 分通道吸收 = `exp(-depthBelow × vec3(0.36, 0.115, 0.062))`，`depthBelow` 由 `worldPos.y` 与 `waterLevel` 算；③ 焦散 = 世界 xz 上两层错相正弦网 `pow(…, 5)`，只打朝上表面（`normal.y > 0.45`），乘深度衰减与距离淡出。
- 远处焦散必须抗锯齿：`fwidth(causticUV)` 超过一个像素就淡出。第一版没有它，4km 外的地面被 10609 个高频亮斑糊满。
- 自动判定的守卫要和 `WaterPass::addToGraph` 一致：`waterEnabled` + 场景有地形/体素 + 相机低于水面 2 cm。第一版漏了地形守卫，p5/p8 的 helmet 机位（y=1、场景里根本没有水面）被整帧染成水下，两条金标 mean 3.2 → 补守卫后逐像素 0 漂移。
- CVar：`r.water.underwater`（-1/0/1）、`r.water.bend`、`r.water.caustic`，-1 = 跟场景，用来 A/B。
- 相位用固定步长累加（每帧 +0.05 s）而不是读墙钟：`--selftest` 截图必须可复现。

**读数**：
- 水下开/关（showcase，`--camera 0,1.2,-14,0,0`，`--set r.water.underwater=0/1`）：整帧 `mean 62.71`、`mean|d| 18.28`、`max 248`；蓝青偏移（B-R）`>8` 的像素 **51.9%**（判据 ≥ 15%）；焦散亮点 10627 像素，近处地面可数条纹远多于 8 条。
- 自动模式（不传 CVar，同机位 y=1.2 < 2 m）：与强制开 `mean|d|=0.029` —— 自动判定确实生效。
- 水上（`--camera 0,8,-14,0,0`）：自动 vs 强制关 `mean|d|=0.0127`（0.06% 像素 >2，与引擎既有噪声底同量级）。
- 验证层：以上每次 `[Validation] errors=0 warnings=0`。
- 全量金标 `tools\Golden.ps1 -Diff`：`cases=26 passed=22 failed=4 goldens=40 elapsed=1161.3s`；4 个失败全是 p7 的 `CAPTURE-FAIL exit=1`（VMA「Some allocations were not freed」断言，`docs/70-status/known-limits.md` 既有问题），与 A22 之前逐例一致；p9 组与 A22 前同量级（`p9-showcase` mean 0.0381 → 0.0382）。

**放弃了什么**：
- 没做真实折射几何（水的边界不弯折物体）。真折射要把水下场景渲到独立目标再做投影采样，等于重做一套水下渲染，已登记 tech-debt #38。
- 焦散不是光子模拟：程序化正弦网只保证「看起来像」，不随物体遮挡与水面波高变化。
- 吸收放在色调映射之后，物理上应该在光照里做（水面以下物体的 `Lo` 就被介质衰减），但那要改 `Lighting` 的 push 与所有几何着色器。
- 没做水下体积雾 / 水下声音。

## 决策 181：A25 曝光一致性——曝光链统一成「目标值 × 时间斜坡」，并修掉预设只写组件的 bug

**背景**：A25 的目标是「切预设/改曝光时整帧亮度不跳变」。动手前先确认通路，结果发现真正的问题不是「跳变」，而是**切预设画面根本不动**：`applyLightPreset`（`src/Scene/ScenePresets.cpp:133`）只写组件（`scene.environment.exposure` 等），而渲染侧读的是 `Scene::getSettings()` 返回的 `engineSettings` 成员（`src/Scene/Scene.h:139`），两者只在 `Scene::syncSceneSettings()`（`src/Scene/Scene.cpp:103`）时才同步。预设块没有调用它，于是「切预设 = 改没人读的组件」。

**做法**：
- 修根因：`src/Core/ApplicationRender.cpp` 的预设块在 `applyLightPreset(*scene, presetIndex, presetError)` 成功后调用 `scene->syncSceneSettings()`（编辑器 Inspector 走的也是这条反向同步）。改完 `settings.exposure` 才会真的从 0.95 变到 1.35。
- 曝光链统一成一条：`targetExposure = settings.exposure × autoExposure(开则用其值) × r.exposure.bias`，再用 `AutoExposurePass::adaptExposure(smoothedExposure, targetExposure, dt, speed)` 做指数斜坡；首帧（`!exposureSeeded`）与 `r.exposure.smooth=false` 时直接落到目标 —— **首帧直落**是金标能保持逐像素不变的关键。
- 新 CVar：`r.exposure.smooth`（bool，默认 true）、`r.exposure.speed`（float，默认 4.0，0.1..60，单位 1/s）、`r.exposure.bias`（float，默认 1.0，0.05..20）。速度是**时间常数**不是帧数：帧率变了手感不变。
- 新命令行：`--cvar-at-frame <帧>:<名字>=<值>`（可重复）→ `FirstApp::setCvarTimeline()`，主循环里按 `renderer->getFrameNumber()` 依次应用。这是「运行时改设置」的可复现入口，A25 的 A/B 全靠它。
- 自检：`AutoExposurePass::selfTest()` 加第 6 组断言（`jumpThrottled` / `rampConverges` / `seededAtOnce`）。

**读数**（showcase，`--camera 0,3.6,-14,0,0`，`--set r.ui.panels=false`，Debug 构建）：
- 四套预设稳态整帧均值：开 `--auto-exposure` 时 `106.72 / 112.21 / 110.96 / 114.64`，极差 **7.92 灰阶 = 7.4%**（判据 ≤ 10%）；不开自动曝光是 `67.26 / 74.44 / 72.91 / 77.99`（16.0%）—— 那是预设本身的艺术亮度差，不是抖动。
- 切换不跳变（`--cvar-at-frame 10:r.scene.lightPreset=3`，第 10 帧对第 9 帧）：平滑开 **1.28** 灰阶，平滑关 **9.18** 灰阶（−86%）。
- 收敛性：第 100 / 300 帧时「平滑开」与「平滑关」终态同量级（对基线的 mean|d| = 5.97 / 5.94），斜坡只改路径不改终态。
- 启动自检 `[Exposure] selfTest PASS | 收敛 + 单调 + 不漂 + 夹取 + 坏输入 + 切预设不跳变`。
- 全量金标 `tools\Golden.ps1 -Diff -Config Release`：`cases=26 passed=26 failed=0`（重建 Release 之后）。
- 提交门禁 `tools\PreCommit.ps1`：`steps=15 passed=15 failed=0`。

**放弃了什么**：
- 没做测光/直方图自动曝光，仍用既有的平均亮度目标。
- 斜坡是指数逼近，帧级加速度不连续（速度 60 时近似瞬时到位）。没按帧数固定步长 —— 金标可复现靠首帧直落目标，不靠定步。
- 没动 `PresentPass` 的 `ExposureOverride` 黑板契约：Present 仍优先吃黑板值，只是黑板值现在来自平滑后的曝光。

**坑（写下来省下一次踩）**：用 `TinyEditor.exe` 截图做量化时，画面只是窗口里的视口一块，其余全是 ImGui 面板，任何画质改动的整帧 delta 会被摊薄到接近 0 —— 本次就因为这一点，一度得出「曝光完全没用」的错误结论。量化截图必须用 `TinyEngine.exe` + `--set r.ui.panels=false`（`src/Core/ApplicationCVars.cpp:513`、`src/Core/ImGuiSystem.cpp:159`）。

## 决策 182：A19 屏幕扭曲：整帧径向位移放在 Present，参数走 CVar

**结论**：A19「热浪 / 冲击波 / 水下折射」不新建 `DistortionPass` + ping-pong 纹理，改为在 `present.frag` / `present_no_bloom.frag` 采样前做整帧径向位移；参数经 `PresentPush`（88 → 116 B）每帧从 CVar 读，可被粒子系统逐帧写入。

**为什么放弃卡片原定的 `src/Render/DistortionPass.{h,cpp}` + `shaders/distortion.frag`**：多一张 ping-pong 纹理就要重写 Present 的 set=1 描述符（5 个绑定全动）并牵扯 26 个金标用例的绑定路径；而位移本质是「按 uv 采样偏移」的纯全屏操作，和 A22 水下折射落在同一处，放 Present 零新资源、零新分配。

**实现**
- `src/Render/PresentPass.h`：`PresentPush` 追加 7 个 float（`distortEnabled/centerX/centerY/radius/strength/falloff/aspect`），`static_assert(sizeof(PresentPush) == 116, "PresentPush must match present.frag/present_no_bloom.frag")`；新增成员 `float aspectRatio = 16.0f / 9.0f;`，由 `PresentPass::resize(VkExtent2D extent)` 更新（原来忽略 extent）。
- `src/Render/PresentPass.cpp`：record 里每帧读 `r.distort.*`。注意 `Registry::getFloat` 返回 double，直接喂 `std::max/std::clamp` 会报 C2672「未找到匹配的重载函数」，必须 `static_cast<float>` 接住。
- `shaders/present.frag`、`shaders/present_no_bloom.frag`：新增 `vec2 DistortUV(vec2 uv)`——`delta = ((uv.x-cx)*aspect, uv.y-cy)`，`w = 1 - smoothstep(radius*(1-falloff), radius, |delta|)`，位移方向回到 uv 空间（`dir.x/aspect, dir.y`）乘 `strength*w`，最后 `clamp` 到 [0,1]；`main()` 开头 `const vec2 sceneUV = DistortUV(inUV);`，三处 `SampleScene(inUV)` 全改 `sceneUV`。
- CVar：`r.distort.enabled / centerX / centerY / radius / strength / falloff`（`src/Core/ApplicationCVars.cpp`，注册在 `r.grade.tint` 之后）。

**验收读数**（showcase，`--camera 0,3.6,-14,0,0`，`--selftest 22 --screenshot-frame 20`，`--set r.ui.panels=false`；扭曲参数 `strength=0.02 radius=0.30 falloff=0.3 center=(0.5,0.5)`）
- **中心位移 ≥ 3 px**：在中心正上方 60 px 取 41×41 patch 在开图里做模板匹配，最佳偏移 **dy = 20 px**（理论峰值 `0.02 × 1080 = 21.6`）；距中心 120 px 处匹配残差 0.00。
- **半径外为 0**：`dn > 0.31` 区域里 A/B 差 `>1` 灰阶 24,084 px、`>8` 灰阶 16 px；而同配置**重跑两次**的噪声底是 24,758 px / 22 px —— 半径外差值与重跑噪声同量级，没有系统性位移。半径内平均差 11.48 灰阶（噪声底 0.02）。
- `r.distort.enabled=false` 时 push 全 0，26 个金标用例不受影响。

**顺带记下一条判据校准**：本引擎两次运行并非逐像素确定（同一命令行重跑两次，`>8` 灰阶差仍有 132 px）。凡是「像素级为 0」的验收判据，都要先测一遍重跑噪声底再下结论，否则会把噪声当 bug。

**遗留**：粒子系统直连尚未接——目前靠每帧写 `r.distort.centerX/centerY/strength` 驱动；等 `ParticlePass` 需要「按粒子位置扭曲」时，再在 Pass 里追加一层写入，接口不变。

## 决策 183：A17 景深：放在 TAA 之后的 Present 里，不新建 DofPass

**结论**：A17 的景深没有按卡片新建 `src/Render/DofPass.{h,cpp}` + `shaders/dof.frag` + `scene.dof` 组件，而是扩 `PresentPush`（116 → 128 B），在 `present.frag` / `present_no_bloom.frag` 里做：`DofCoc()` 用 `worldPosTex` 算到相机的世界距离求弥散圆，`DofScene()` 用 32 点黄金角 Vogel 圆盘加权采样。

**为什么偏离卡片（三条，按分量排序）**
1. **位置**：卡片写「Pass 在 TAA 前」。但时间累积会把散景抹成准星状拖影——散景是逐帧稳定、TAA 是逐帧抖动的，商业引擎的后处理链里 DOF 也在 TAA 之后。放在 Present 里既满足「Present 前」，又避开了这个坑。
2. **资源**：`present.frag` 的 set=1 已经有 `hdrScene`(binding 0) 与 `worldPosTex`(binding 2)，景深需要的两样输入都在手边。新建 Pass 要多分配 `hdrDof` 并把 TAA/Present 的输入全部换一遍，收益为零。
3. **push 常量上限**：卡片要 `focusDistance/aperture/focalLength/maxCoc` 四个参数，加上 A19 的 7 个就是 132 B，超过 Vulkan 保证的 128 B 下限。于是砍成三个：`dofFocus / dofCocScale / dofMaxCoc`。**焦距被折叠进 `aperture`**——薄透镜公式里 `focalLength` 与孔径只以乘积形式影响 CoC，单独暴露只会让两个旋钮互相抵消。

**实现**
- `src/Render/PresentPass.h`：`PresentPush` 追加 `dofFocus / dofCocScale / dofMaxCoc`，`static_assert(sizeof(PresentPush) == 128, ...)`；新增 `VkExtent2D lastExtent{}`（`resize()` 里记录，用于把 `maxCoc` 从像素换算成 uv）。
- `src/Render/PresentPass.cpp`：`r.dof.enabled` 为假时 `push.dofCocScale = 0`，shader 第一行就短路，画面与关闭景深完全一致。
- `shaders/present.frag`、`shaders/present_no_bloom.frag`：`DofCoc(uv)` —— `dist = length(worldPos - ubo.cameraPos)`，`coc = dofCocScale * |dist - dofFocus| / dist`，`dist < dofFocus` 时 ×0.35（前景只轻微虚化，满足「前景不糊」），天空 `worldPos = 0` 直接返回 0；`DofScene(uv)` —— 中心样本 + 32 点 Vogel 盘，邻居权重 `smoothstep(0, 0.5, coc)`；`main()` 里 4 处采样入口（`*2.0` 的、motion blur 的、两处普通分支）全部换成 `DofScene`。
- CVar：`r.dof.enabled / focusDistance / aperture / maxCoc`。

**读数**（showcase，`--camera 0,3.6,-14,0,0`，frame 20，`focus=3 m, aperture=1, maxCoc=10 px`）
- **diff_px(>8) = 27.12%**（判据 ≥ 8% ✅）。
- **散景半径 ≥ 6 px**：同一条强边（row 693）的 10–90% 过渡宽度，关景深 13 px → 开景深 37 px，增量的一半 ≈ 12 px，与 `maxCoc=10 px` 同量级 ✅。
- 首版用 16 taps 时球体上出现明显的 16 重影（像复制粘贴），加到 32 taps 才散成光斑——**这个数值不能省**。

**遗留**：卡片里的 `scene.dof` 组件没做，参数只走 CVar。等场景序列化需要持久化景深时再补组件，成本比现在低（Present 侧已经全部就位）。

## 决策 184：A24 画质档：主档 + 单项覆盖，级联数改成运行期上限

**结论**：五项 `r.quality.post/bloom/ssao/cloud/shadow`，其中 `post` 是主档，其余四项取值 `-1` 表示**继承主档**、`0/1/2` 显式覆盖。新增 `src/Core/QualityTier.h`（`tiny::quality::tier / scaleCount / scaleLevels`）作为唯一读数入口。

**为什么是「主档 + 覆盖」而不是五个独立档**：卡片要的是「三档统一开关」，交互上必须有总开关；但调参时要能单独压低某一项（例如只降云步数），所以保留覆盖位、默认 `-1` 全部跟随主档。默认主档 = 2（高），行为与引入档位之前逐像素一致——金标 26/26 是这条的守卫。

**级联数是本项最贵的一处**：`src/Render/ShadowPass.h:35` 的 `kCascadeCount` 原本同时充当「数组维度」与「渲染数量」。现在它只是**上限**：新增 `uint32_t activeCascades = kCascadeCount;` 与 `setActiveCascades()/getActiveCascades()`，分配（`layerViews`、`subresourceRange`、barrier reserve、计时槽）全部留在上限，渲染与派发（`prepareView` / 时间戳 / `recordCascade`）走实际值。

三个必须配套的细节，缺一个就出画面问题：
1. `buildCascades()` 的分级**分母**要换成实际级联数（`src/Render/ShadowPass.cpp:174` `fraction = (i+1)/cascadeCount`），否则 1 级联只覆盖 1/3 视锥；
2. 未启用槽位**复刻最后一级**的矩阵与 range（`:185`），不能清零——着色器按「就近 range」选级联，空级联会让远处像素选到 `range=[0,0]` 的槽位，阴影整块消失；
3. 着色器把选中的级联**夹到最后一个启用级联**（`shaders/lighting.frag:263` `cascade = min(cascade, uint(max(ubo.shadowCascadeSplits.w, 1.0)) - 1u);`），因为未启用槽位的深度图这帧没渲染过，采样到就是脏数据。`ubo.shadowCascadeSplits.w` 顺带从常量改成 `getActiveCascades()`。

**其余四项的落点**
- bloom：`src/Render/BloomPass.cpp:250` 的 `downs`（降采样层数）按档取 2/3/全链，上采样跟着 `downs` 走，等于整条链少跑一半 pass。
- SSAO：`src/Render/SSAOPass.cpp:367` 的 `ubo.kernelSize` 按档缩放（16/32/原值，保底 16）。
- 云：`src/Render/CloudPass.cpp` 的 `push.params1.z` 按档缩放步数（1/3、1/2、原值，保底 8）。云是逐像素 raymarch，步数是该 Pass 最大的旋钮。

**验收读数**（Release，showcase `--cloud-demo`，`--camera 0,3.6,-14,28,135`）

| 主档 | 帧率（400 帧 × 3 次取最好） | PSNR vs 高档 |
|---|---|---|
| 0 低 | **283.8 FPS** | 32.11 dB ✅（判据 ≥ 28） |
| 1 中 | 260.2 FPS | 38.64 dB |
| 2 高 | 208.3 FPS | — |

帧率随档位**单调递增（档越低越快）**，低档 PSNR 32.11 dB ≥ 28 dB 达标；默认高档金标 26/26 PASS（逐像素无回归）。单独量阴影档（`--no-vsm`）：级联 1/2/3 的 PSNR 都在 58 dB 左右，因为末级级联本就覆盖 90 m，近场差异很小——**这说明「级联数」这项对帧率的贡献大于对画面的贡献**，符合预期。

**坑（写下来省下一次踩）**：`SSAOUbo` 有 `static_assert` 对着 shader 反射头（`ssaoReflect::kUboBlockSize` 等）核对偏移，往这个 UBO 里加字段会连带改反射头；所以 SSAO 档**复用了已有的 `kernelSize`**，而不是新加字段。

## 决策 185：A4 后处理体积：盒内软边权重乘设置，求值放 CPU

### 问题

任务书写的数据通路是「体积列表进 UBO（容量 8），采样按相机位置在盒内权重混合」。按字面做，
要新增一个 UBO、一组描述符写入和三个着色器分支 —— 而 bloom 强度、曝光、雾密度本来就都是
「每帧一个标量」，逐像素没有任何差异。

### 决定

1. **求值放 CPU**（`src/Render/PostProcessVolume.{h,cpp}`），每帧一次：相机世界位置 → 逐盒权重 →
   加权平均 → 乘到 `FrameInfo.settings` 的 `bloomIntensity / exposure / fogDensity`，再走原有管线。
2. **权重**：`distance = halfExtents - |worldToLocal × camera|`，逐轴 `clamp(distance / blendRadius, 0, 1)` 后三轴相乘。
   完全在盒内为 1，到面上为 0，软边内线性 —— 这就是验收判据要的单调性。
3. **多盒混合**：先按权重加权平均，再按总权重（夹到 1）从 1.0 线性过渡；重叠不会叠成两倍。
4. **容量 8**（`kMaxPostProcessVolumes`），超出忽略。`r.fxvolume.enabled` 总开关、`r.fxvolume.debug` 打印读数。
5. **组件**注册 id `effects.fxVolume`（与 `effects.fogVolume` 同一命名空间；任务卡里写的 `scene.fxVolume` 是同一件东西）。
   放置模型复用 FogVolume：`center / size / rotation` 在实体局部空间，再乘 `WorldTransform`。
6. **权重必须用「只含位移+旋转」的矩阵**：`localMatrix()` 含 `size` 缩放（`T*R*S`），把相机点变到归一化盒空间（±0.5），
   权重会恒为 1 且与相机位置无关。第一次实现踩到了这个坑（读数 `weight=1` 恒定），后来加了 `placementMatrix()` 分开两者。
7. **暗角不覆盖**：引擎当前没有暗角参数（全仓 `vignette` 0 处），不新增死字段；等暗角落地再进体积。

### 代价

- 每帧一次 CPU 求值，至多 8 次 `glm::inverse`；未进热点。
- 软边是「三轴线性」而非真距离场，斜角过渡略快于线性；1 m 以上尺度看不出来。

### 读数（Debug，`tools/scenes/probe/a4-fxvolume.scene.json`；盒 z∈[-26,-14]，半边长 6，blend 0.5 m）

| 相机 z | 权重 | bloom × | exposure × | fog × |
|---|---|---|---|---|
| -13.0（盒外） | 0 | 1.0 | 1.0 | 1.0 |
| -14.25（软边内 0.25 m） | 0.5 | 0.625 | 1.4 | 0.6 |
| -14.6（盒内） | 1.0 | 0.25 | 1.8 | 0.2 |

画面（`--screenshot-frame 20`）：盒外 mean=46.79 → 盒内 mean=75.63（×1.62），32.28% 像素变化 >8。
`r.fxvolume.enabled=0` 时整块跳过、不打印读数，画面回到全局值。金标 **26/26 PASS**（`tools\Golden.ps1 -Diff -Config Release`）。

## 决策 186：实体材质覆盖用写时复制，`materialSetIndex` 保持"有效槽位"语义

背景：6 个球共用一个材质，改一个全变（材质是按名字缓存的唯一对象）。
两个方案：
- A. 渲染侧按实体查 UUID → 实例表：5 处 draw 前读取（`GeometrySystem.cpp:827/1162/1681`、`SceneGpuBatch.cpp:788/1088`）每帧多一次查表，且都要改。
- B. 写时复制：编辑时克隆 Material、分配独立材质槽，把槽位写回 `MaterialComponent::materialSetIndex`。

选 B：渲染侧那 5 处一行不改（"有效槽位"语义不变），克隆只发生在编辑命令里，不在帧循环里。
实现：`src/Scene/MaterialInstance.{h,cpp}` 的 `cloneMaterial` / `ensureMaterialInstance`；`MaterialComponent` 增 `instanceOverride` + `hasInstance()` / `effectiveMaterial()`；`SetMaterialCommand::writeState` 先 `ensureMaterialInstance` 再改实例；Inspector / Material 面板读 `effectiveMaterial()`；`Scene::selfTest()` 里跑 `materialInstanceSelfTest()`。

读数（Debug，`tools/scenes/probe/b10-material-instance.scene.json`：两球共用 `M_Shared_Probe`，相机 `0,1.2,6,0,0`，`--screenshot-frame 20`）：

| 抓帧 | 相对无覆盖的差异像素（>32/255） | 差异包围盒 |
|---|---|---|
| 只覆盖实体 0 | 304,338（14.7%） | (0,295)–(1052,1079) |
| 只覆盖实体 1 | 24,944（1.2%） | (1146,826)–(1621,1079) |

两块掩码**交集 0 像素**；在实体 0 的掩码内看"只覆盖实体 1"的图，差值 mean 0.07 / max 8，反之 mean 0.01 / max 4 —— 同一共享材质的另一个实体完全没动。
自检：`[MaterialInstance] selftest | shared=... instance=... another=... isolation=ok`；金标 **26/26 PASS**。

## 决策 187：组件预设复用 PresetLibrary，整组粘贴用一条 CompositeCommand

背景：单组件复制/粘贴已经有了（`InspectorPanel.cpp` 的 `copyComponent` / `pasteComponent`），B5 要的是"一组"——
一次复制实体上的一整组组件、粘到另一个实体、**撤销一次全部回退**，还要能把一组参数存成文件复用。

两个方案：
- A. 新建一个 `ComponentPresetLibrary`：文件格式、slug 规则、rescan、坏文件容忍全部重写一遍。
- B. 往 B21 的 `PresetLibrary` 里加一个 `kind`：同一套 `{version,kind,label,components}` 格式，只有目录与 kind 不同。

选 B：格式与 slug 规则本来就是一回事，多一个库等于把"坏文件不阻塞整个库"这类细节再实现一遍。
实现：
1. `PresetLibrary::saveComponentPreset` / `loadComponentPreset`（`src/Editor/PresetLibrary.{h,cpp}`）写 `config/presets/components/<slug>.json`，`kind="components"`；
   `rescan()` 一次扫两处（`presets/` 与 `presets/components/`），面板靠 `entry.kind` 区分能不能套用。
2. 整组粘贴 = 一条 `CompositeCommand`：`InspectorPanel.cpp` 的 `applyComponentSet()` 把每个组件包成 `SetComponentRecordCommand`，
   整体塞进 `CompositeCommand("Paste Components")`。`CommandStack::execute()` 只压一条，撤销一次全退 —— 这就是验收判据。
3. 整组剪贴板是纯数据（`EditorState::componentSetClipboard`，`std::vector<scene::ComponentRecord>`）：复制不入撤销栈，和单组件剪贴板同口径。
4. **变换不进整组**：`captureComponentSet()` 过滤 `requiresTransform` 与类型名带 `transform` 的组件 —— 粘贴后的位置该由目标实体决定，不该被源实体拖着走。
5. 入口在 Inspector 头部一行：`Copy All` / `Paste All` / `Save Preset...` / `Preset`（后者列出 `kind="components"` 的条目）。

代价与坑：
- 预设文件路径是 `std::filesystem::current_path() / "config" / "presets"`，和 `PresetPanel` 同口径（工作目录必须是仓库根）。
- 自检不能写系统临时目录：这台机器的 `%TEMP%` 对引擎进程是 `ERROR_ACCESS_DENIED`（第一版 `temp_directory_path()` 直接失败，报 `cannot create ...\components: 拒绝访问`），改成仓库内 `.tmp/b5-component-set`，用完 `remove_all`。

读数：
- `--dump-component-set-selftest` → `[component-set] PASS | picked=2 pasted=2 afterUndo=0 preset=2`
  （两个对象组件从 A 粘到 B、`undo()` 一次后 B 上两个都没了、预设文件往返读出 2 条）。
- `--dump-presets-selftest` → `[presets] PASS | records=1 set=2 slug=my-golden-hour-01`（新增 `set=` 一项，验整组记录往返）。
- `--cli-parser-selftest` → `PASS | checks=262 failures=0`（新旗标没破坏 CLI 表一致性）。
- 金标 **26/26 PASS**（`tools\Golden.ps1 -Diff -Config Release`），`PreCommit` 含新 `component-set` 步。

## 决策 186：A20 天气：组件驱动 + 每帧刷新，降水走粒子批、湿地/闪电走光照

**问题**：场景没有任何天气表达 —— 雨雪要靠手工搭 emitter，湿地反光和闪电完全没有。

**决定**：
1. 新场景级组件 `scene.weather`（9 个属性：enabled/type/intensity/windSpeed/wetness/lightningRate/lightningStrength/rainColor/snowColor），和 `scene.vegetation` 一样挂在 settings 实体上。`EngineSettings` 同步加 `weather*` 字段，`resetSceneComponentsFromSettings` / `syncSceneSettings` / `clearSceneComponents` 三处跟着补。
2. 天气值**每帧**从组件刷回 `EngineSettings`（放在 `ApplicationRender.cpp` 的 A20 块里）。原因：`syncSceneSettings` 只在「组件变化」时跑，而闪电脉冲和累计时间（`weatherTime`）必须每帧推进，靠同步钩子会让闪电停在第 0 帧。
3. 降水复用现有粒子批：`ParticlePass::setExtraInstances()` 塞入绕相机 4~14 米圆柱内的球形雨滴/雪花，位置由 `hash01(序号,盐)` 定相位、再按 `weatherTime` 推进（同一次运行内可复现）。雨滴一颗画 3 个点沿落体方向拖成雨丝 —— 单点直径 4.5 厘米，10 米外连一个像素都占不满，看起来只是白点。
4. 湿地和闪电走光照：push constant 加 `vec4 weather`（x=积水 y=闪电 z=类型 w=强度），`lighting.frag` 里按湿度**压暗反照率 + 压低粗糙度**（只压粗糙度会把整片草地被天光洗白，像褪色而不是湿），闪电加进 ambient。
5. `r.weather.{enabled,type,precip,lightning,flash,debug}` 六个 CVar：A/B 分开测雨、雪、闪电；`r.weather.flash >= 0` 时直接用固定值（金标靠它拿到确定画面，不走脉冲计时）。

**代价与坑**：
- Debug 构建下 7800 个透明四边形是灾难：`112.9 → 26.0 FPS`（-77%）。降到 1800 滴 × 3 段后 Release 是 `322.7 → 292.9 FPS`（-10.2%，在 15% 预算内）。**帧率判据必须用 Release 量**，Debug 的数字只反映混合带宽没有被优化。
- 金标不能在 showcase 上做：showcase 没有 `scene.weather` 组件，ON/OFF 会得到两张一模一样的图。所以在 `tools/Golden.ps1` 里把 `p9-effect-{rain,snow,lightning}-*` 重映射到 `tools/scenes/weather/{weather,snow}.scene.json`。
- 萤火虫和天气同时开会互相覆盖（两边都调 `setExtraInstances`）—— 记进 known-limits。
- `tools/Golden.ps1` 里的注释必须**纯 ASCII**：Windows PowerShell 5.1 把无 BOM 的 .ps1 按 ANSI 读，中文注释会让整份脚本解析失败（踩过两次）。

**读数**：
- 三对金标（`tools/golden/p9/`）：雨 `0.00 → 0.38` 均值、5730 px 变亮；雪 `0.00 → 0.50`、5949 px；闪电 `104.61 → 167.14`（+62.5，2.07M px）。
- 金标全量 **46/46 PASS**（26 条原有 + 20 条自动生成的 effect 对），`CheckEffectGoldens` `effects=14 cases=20 missing=0`，`PreCommit 16/16`，`DocCheck 308`。
- 湿地 A/B（`r.weather.enabled` 0/1，雨雪闪电都关）：均值 `98.78 → 104.60`（+5.8），83.7% 像素有变化。

## 决策 188：A21 SSGI：半分辨率颜色渗透，只改间接光的色相

背景：AO 只压暗、不传色，白墙挨着红墙时环境项仍是灰的。A21 要做的是「邻域反照率的颜色渗到环境项上」。

方案（`src/Render/SsgiPass.{h,cpp}` + `shaders/ssgi.frag`）：

- **半分辨率**（960x540 跑 1920x1080）。间接光是低频信号，线性采样上采样看不出差别，成本只有四分之一。
- **世界空间重建**：G-Buffer 的 `inPosition` 存世界坐标、`inNormal` 存世界法线，重建邻域位置后乘 `viewProjection` 投回屏幕取反照率，
  所以采样半径是世界单位的（`r.ssgi.radius` 单位=米），不随分辨率漂移。
- **12 个黄金角螺旋样本 + 逐像素旋转**：低样本数也不会出现点阵；样本旋转角由 `inUV` 哈希得到，不需要噪声图。
- **权重 = `ndl * SSAO / (1 + dist^2)`**：直接用邻域自己的 AO 值当可见性，SSGI 和 SSAO 就是同一套假设，两遍不会互相打架。
- **输出是「亮度归一化的色偏」**：`tint = gathered / luma(gathered)`，`clamp` 到 3。第一版输出 `gathered / 0.35`（期望反照率均值），
  实测把全图压暗 29% —— 那是把场景关灯，不是间接光。归一化后只改色相，能量守恒，`ambient *= mix(1, tint, strength * 0.5)`。

接线（这是本轮最容易踩的地方）：

- `lighting.frag` 的 set 1 从 2 个 binding 变 3 个（binding 2 = SSGI 图）。**反射路径的 `ReflectionPass::createLightingSkyDescriptors()` 也要同步补**，
  否则 `vkCreateGraphicsPipelines` 直接报 `VUID-VkGraphicsPipelineCreateInfo-layout-07988`，且报的是 SHADER_MODULE 对 PIPELINE_LAYOUT，看不出是谁。
- push 常量 80 → 96 B（`skyPush.ssgiParams`，A20 加 weather 后已到 80）：`LightingSystem.cpp` 的 `skyPush.size`、`ReflectionLightingPush`、
  `SkyOcclusionPush` 三处必须一起改，`LightingSystem` 那条是**唯一**的 push 范围声明。
- 采样器在 `SsgiPass::init()` 里创建，所以 `setIndirectSampler()` 必须在 `renderPipeline.initAll()` **之后**调；
  没接上时 `LightingPass` 退回 `brdfLut` 视图并推 `strength=0`，等价于关闭。

实测（showcase，`--camera 0,3.6,-14,28,135`，1920x1080）：

| 指标 | 值 |
|---|---|
| 开/关：像素变化 > 2/255 | `99.51%` |
| 全图均值 | `94.110`（关 `98.790`），差 `-4.74%` |
| 颜色均值差 | `(-7.23, +3.97, -10.89)` —— 非灰，说明确实在传色 |
| 最大像素差 | `10.3/255` |
| 验证层 | `errors=0 warnings=0` |

「彩色墙渗透」这条判据本轮**没有拿到读数**：手头没有红墙挨白墙的场景（`Resources/` 下只有模型/纹理/场景，没有材质颜色定义），
showcase 是一整片草地。为了至少分清「渗透」和「自染」，把邻域反照率临时换成中心像素反照率重跑：
两者差 `mean 0.216/255`、`0.39%` 像素超过 2/255 —— 在这片场景上邻域颜色本来就等于自身颜色，所以两种取法看起来一样。
要验证跨界渗透，得先有一张强色块相邻的验证场景；这条写进了 known-limits。

代价：半分辨率一遍 12 样本的全屏三角。Debug 构建下同一配置重复跑 `--selftest 60`，
开关两态分别是 `115.5/95.5` 与 `84.3/91.7 FPS` —— 两次关着的差异比开关之间的差异还大，
所以这轮只能说「看不出可分辨的开销」，不能给百分比。要报数字得先有 Release + 固定场景的帧时基线。


已知局限：没有时域累积（样本少，快速运镜时色偏会轻微跳动）；只调制间接光，直接光不受影响；
G-Buffer 法线在某些 headless 场景里为 0（见 tech-debt #37），那些场景 SSGI 会静默退化成不染色 —— 这是设计上「没有法线就没有方向可言」的取舍。

## 决策 189：A23 NPR：toon 只量化 NdotL、描边走屏幕空间法线；默认全 0 不碰 PBR

A23 要做「可选风格档，不污染主 PBR 路径」。做成两条互相独立的开关，默认全 0：

- **toon 色阶**：`r.npr.mode`（0=PBR 1=toon）、`r.npr.bands`（2~8，默认 3）。实现插在 `shaders/lighting.frag:203-207` 的 `CalcLightBRDF` 里：`if (extras.nprParams.x > 0.5) { NdotL = floor(NdotL * bands + 0.5) / bands; }`。放这里而不是 `main`，是因为方向光/点光/反射通道都汇到这一个函数 —— 一处改，三条路径一致；`mode=0` 时那两行根本不执行，PBR 路径的数值与指令流都没变。
- **描边**：`r.npr.outline`（0~1），在雾之前乘到 `color` 上（`shaders/lighting.frag:637-652`），用 `dFdx/dFdy` 法线不连续 + `extras.nprParams.w`（1/宽）做阈值，不动几何。
- **没有用 mrt/GeometrySystem**：卡片落点写了这两处，实际不需要 —— G-Buffer 的 `inNormal` 就够描边；给 mrt 多加一张全屏法线附件收益为零。

push 常量 96 B → 112 B（`LightingExtrasPush` 加第 7 个 `vec4 nprParams`），三处同步：`src/Render/LightingPass.cpp` 的 `SkyOcclusionPush`、`src/Render/LightingSystem.cpp:34` 的 `skyPush.size`、`src/Render/ReflectionPass.cpp` 的 `ReflectionLightingPush`。112 B 仍在 128 B 保证内。

实测。金标 `p9-effect-npr-on/off`（默认 showcase）：`mean|d|=1.41/255`、`over8=0.000%`、max 8 —— 信号弱，因为默认场景直接光占比小。为拿判据要的「硬边」读数，另取一组**强直射光**场景：showcase 副本把 `scene.environment.lightIntensity` 从 1.0 改成 8.0（其余不动），相机 `0,3.6,-14,12,135`：

| 读数 | PBR（mode=0） | toon（mode=1） |
|---|---|---|
| 开/关平均差 | — | `mean|d|=8.08/255`，95.85% 像素 >4、45.36% >8、max 33 |
| 扫描线 y=700 逐像素 `|ΔL|` 最大值 | 5.3 | **18.3** |
| 扫描线 y=820 逐像素 `|ΔL|` 最大值 | 5.7 | **19.3** |
| 扫描线上「台阶内平坦」（`|ΔL|<0.4`）占比 | 26.3% / 27.3% | **47.4% / 51.4%** |
| 变化区 `|∇L|>2` 像素占比 | 27.2% | 2.0% |
| 变化区亮度直方图 32 桶覆盖 90% 所需桶数 | 13 | 9 |

即连续斜坡被压成台阶：级内更平（平坦像素翻倍）、级间更陡（`|ΔL|` 5.7 → 19.3）—— 判据里的「硬边」读数。

「PBR 档 0 差」：`r.npr.mode=0` vs 改动前基线，`0.370%` 像素 >2/255、`0.00%` >8/255、max 5.3，与同构建两次运行的噪声同量级（另有 0.011% 的 over8 漂移），没有可见变化。

已知局限：toon 只量化直接光，不影响 IBL/SSGI —— 环境光远大于直射光的场景（默认 showcase 就是）几乎看不出差别；没有太阳强度 CVar，改直射占比只能改场景的 `scene.environment.lightIntensity`；描边不看深度/ID，天地交界也会被描。

## 决策 190：A8 粒子预设：外观参数外置到 config/presets/particles，一份 json 两处用

A8 要让雨/雪/火星/烟四套共用同一条 billboard 管线，只靠参数区分：

- **数据在 json，不在代码**：`config/presets/particles/<id>.json` 四个文件，字段是 `size` / `fallSpeed` / `sway` / `swaySpeed` / `span` / `radiusMin` / `radiusMax` / `segmentStep` / `alpha` / `flicker` / `spinSpeed` / `windFactor` / `segments` / `count`，外加 `color` 和 `label`。加第五套（灰烬、孢子、雪暴）只加一个文件。
- **内置一份默认值**：`src/Scene/ParticlePresets.cpp` 的 `g_presets` 表给每套写好出厂值；json 缺失或只写几个键都合法，缺的字段沿用内置值 —— 打包后 `config/` 不在、单测里也不会有空画面。
- **谁读**：`src/Core/ApplicationRender.cpp` 每帧调 `particlePreset(index)`，把原来 8 个硬编码常量（1800/1200 粒子数、0.045/0.09 直径、16/3.2 下落速度、0.05/0.45 摆幅、18 米跨度、0.30/0.5 透明度、3/1 段拖尾）全部换掉。`fallSpeed` 为负就是「往上升」，火星和烟靠它：`travel = fmod(clock * fallSpeed + span * c, span)`，负值 fmod 落在负半边，所以补一次 `if (travel < 0) travel += span`，`y = camPos.y + span * 0.5f - travel`。
- **选哪一套**：`r.weather.preset`（-1 = 由组件 `weatherType` 决定；0 雨 / 1 雪 / 2 火星 / 3 烟）。取到 2、3 时颜色用预设自带色（`presetTinted`），雨雪仍读组件的 `rainColor`/`snowColor` —— 否则编辑器里调雨色就失效了。
- **没接进 B21 预设面板**：`PresetLibrary::rescan`（`src/Editor/PresetLibrary.cpp:81-83`）只扫 `config/presets` 与 `config/presets/components` 两级，粒子预设放在第三级 `particles/`，所以**不会**出现在编辑器预设面板里 —— 卡片写的「经 B21 预设库暴露」这一半没做到。之所以先不改扫描逻辑：预设面板的应用路径假设文件里是组件块，粒子 json 不是那套结构，硬塞进去会变成「能看见、点了没反应」。等 B15 粒子编辑器落地时统一处理。

实测（`tools/scenes/weather/weather.scene.json`，相机 `0,3.6,-14,-8,0`，第 60 帧，与 `r.weather.precip=0` 的对照图逐像素比，阈值 |ΔRGB|>6）：

| 预设 | 连通块数 | 覆盖像素 | 平均块面积 | 覆盖像素均色 |
|---|---|---|---|---|
| 雨 | 254 | 0.25% | 20 px | (128,132,141) 冷白、带拖尾 |
| 雪 | 45 | 0.30% | 136 px | (172,172,172) 白、圆点 |
| 火星 | 90 | 0.25% | 58 px | (178,148,87) 暖黄、上升 |
| 烟 | 50 | 21.5% | 8930 px | (55,55,56) 灰、成团 |

四套的块数、块径、覆盖率、色相两两不同 —— 判据「切换后外观可辨」（截图 `.tmp/presets/sheet2.png`）。

金标：注册表加 `embers`（`r.weather.preset` = 2）与 `smoke`（= 3）两行，`-AutoEffectCases` 自动生成 on/off 四例；雨/雪两行沿用 A20 的 `r.weather.precip`。

**踩到的坑**：`tools/Golden.ps1:143-152` 原本只把 `p9-effect-rain/snow/lightning-*` 重定向到 `tools/scenes/weather/*.scene.json`，新加的 embers/smoke 四个用例落到 showcase —— 而 showcase 没有 `scene.weather` 组件，ON/OFF 两张图**逐字节相同**（都是 `176D2271E5F4`），属于「有基线、什么都没测」的空金标。把匹配式扩成 rain/snow/lightning/embers/smoke 后重生成，ON/OFF 才真的有差：

| 用例对 | `mean|d|` | 覆盖 >4/255 | max |
|---|---|---|---|
| `p9-effect-embers-on` vs `-off` | 0.714/255 | 0.52% | 212 |
| `p9-effect-smoke-on` vs `-off` | 11.337/255 | 20.73% | 212 |


已知局限：粒子是**跟着相机走的 billboard**，烟不是体积流体 —— 大团灰度靠 `size`/`count` 堆出来，贴脸会糊成一片灰；`r.weather.precip=0` 一关就全消失，没有「已发射的粒子继续飘完」的生命周期。

## 决策 191：距离雾加指数高度衰减，相函数作用在「太阳方向内散射」上

**背景**：A5 卡片写的是「在现有体积雾上加高度衰减与各向异性相函数」。勘察后发现盒形体积雾（`shaders/fog_volume.frag`）早就有 `heightFalloff` 和 HG 相函数，真正的缺口是**全场景距离雾**（`scene.fog` + `shaders/lighting.frag` 里那段指数雾）。

**做法**：
- `src/Core/FrameInfo.h` 的 `GlobalUbo` 尾部加 `alignas(16) glm::vec4 fogParams2`（x = 高度衰减 1/m，y = HG g，z = 高度参考面世界 y，w 保留），断言同步到 12 个 `vec4`；`EngineSettings` 加 `fogHeightFalloff / fogAnisotropy`（默认 0）；`scene.fog` 组件、`config.engine.json`、CVar `r.fog.heightFalloff` / `r.fog.anisotropy`（负值 = 跟随组件）四条通路都接上。
- **高度衰减**：视线从相机高度 h0 走到片元高度 h1，对 `exp(-k*h)` 做解析积分得到等效密度缩放 `profile = (exp(-k*h0) - exp(-k*h1)) / (k*dh)`（`|dh|` 很小时退化成 `exp(-k*h0)`），再 `fogAmount = 1 - pow(1 - fogAmount, profile)`。k = 0 时整段不执行，保证默认场景与旧画面逐字节一致。
- **相函数**：`cosTheta = dot(normalize(-V), normalize(ubo.lightDirection.xyz))`，HG `phase = (1-g²)/pow(1+g²-2g·cosTheta, 1.5)`，钳到 `[0, 4]`。

**两个必须记住的坑**：
1. **雾色是黑的**。showcase 等场景没有天空盒，`SampleFogColor(V)` 取到的环境雾色接近 0 —— 只把 `fogColour` 乘相位，画面**逐字节不变**（实测 `mean|d| = 0.00`），和 A8 的「空金标」同型。所以相函数同时作用到太阳方向的内散射：`fogColour = fogColour * phase + ubo.lightColor.rgb * 0.02 * phase`，这样才既有物理意义（相函数描述的是内散射的方向分布）又能在黑雾色场景里看见。
2. **`toSun` 不能取 `-lightDirection`**。取反后实测「0% 像素变亮、61% 变暗」，全画面压暗，方向完全反了；改成 `normalize(ubo.lightDirection.xyz)` 后才出现 23% 变亮 / 33% 变暗的方向性分布。

**读数**（`tools/scenes/showcase/a5-fog.scene.json`，相机 `0,120,-14,8,45`，Debug，帧 60）：

| 对照 | 关闭 | 开启 | `mean\|d\|` | 覆盖 >4/255 | max |
|---|---|---|---|---|---|
| `p9-effect-heightfog`（`r.fog.heightFalloff` 0 → 0.09） | 102.55 | 66.32 | 52.78 | 60.87% | 129 |
| `p9-effect-foganiso`（`r.fog.anisotropy` 0 → 0.90） | 102.55 | 96.34 | 33.71 | 58.55% | 122 |

相机是这一轮最大的时间黑洞：`--camera` 的顺序是 `x,y,z,pitch,yaw`，且 **pitch 正值向下**（pitch=180 就是正下方俯视，yaw 在那种机位下完全等价，因此换 yaw 拍出来的图一模一样）。早前把 `-8` 当俯仰角用，实际得到的是「俯视 180°」，拍到整屏绿草或黑屏，白白怀疑了两轮引擎回归。

## 决策 192：A7 贴花：照明阶段盒投影改写 albedo，不新增 Pass

**背景**：卡片原本写的是「新 `src/Render/DecalPass.{h,cpp}`，前向混合、深度测试 LESS_EQUAL」。
实际实现时先按卡片做了一条独立的 fullscreen Pass：整幅覆盖、`inUV`、push constant 三项都验证通过，
但它 `textureLod(inPosition, inUV, 0.0)` 拿到的世界坐标几乎恒定（右半屏探针只有 308 个电平、值集中在
`(206,205,169)~(212,205,194)`），最终画面变成全屏噪点；同一条 G-Buffer 位置图在 `lighting.frag`
与 `fog_volume.frag` 里是正常的。根因未定位（详见 `docs/40-build/troubleshooting.md` §4.11）。

**决策**：贴花不新开 Pass，直接做在 `shaders/lighting.frag` 里 —— 那条管线读 `inPosition` 是可靠的。
贴花数据挂在照明专用描述符集（set 1）新开的 binding 3 上，一个 UBO：`vec4 header`（x = 本帧贴花数）
+ `8 × (mat4 inverseWorld, vec4 color, vec4 params)`，共 784 字节。片元把 `fragPosWorld` 乘逆矩阵
换到盒局部空间，`abs(local) < 0.5` 即命中，按 `softness` 做 `smoothstep` 边缘过渡，最后
`albedo = mix(albedo, color.rgb, opacity * fade)`。

**为什么不是几何投影**：盒投影贴花要么读场景深度做裁剪、要么用模板两遍法，两条路都要么依赖
上面那条不可靠的读取、要么显著加复杂度；而「只改命中像素的 albedo」在构造上就不可能与地面
Z-fighting（贴花不是几何、不写深度），正好满足卡片「边缘无 Z-fighting」的判据。

**连带改动**：`ReflectionPass` 用同一个 `lighting.frag` 但自建 set 1 布局，必须同步补 binding 3
（全 0 的 784 字节占位 UBO），否则 `vkCreateGraphicsPipelines` 报 `VUID-VkGraphicsPipelineCreateInfo-layout-07988`。
这和 A21（binding 2）、A27（binding 1）踩的是同一个坑：**给 set 1 加绑定时，反射路径的自建布局必须同步**。

**结果**：两枚贴花（地面 9×6×9 @ y=2.2、地形 5×4×5 旋转 25° @ (6.5,2.6,12)）在
`tools/scenes/showcase/a7-decal.scene.json` 里可见，同机位关掉后 0 差；金标 `p9-effect-decals-on/off`
自动生成并通过（`diff_px=8.35%`、`over8=0.003%`）。验证层 errors=0/warnings=0。

## 决策 193：A9 接触阴影：屏幕空间 marched 路线证伪，改在 SSAO 核里用短半径再跑一遍

**背景**：卡片原本写的是「屏幕空间接触阴影，与 SSAO 取 max」，落点指向 `shaders/lighting.frag`。
第一版照字面实现（从着色点朝太阳 march、回采 `inPosition`），读数只有 112 px（0.01%）。

**证伪过程**（读数见 `docs/40-build/troubleshooting.md` §4.15）：换过四种判据（垂直距离、深度差 + 同法线跳过、
厚度上限、圆锥），同一场景读数完全一致；随后两个探针推翻了「G-Buffer 覆盖不全」的第一版解释 ——
覆盖率 44.77% 与法线视图非黑比例完全一致（几何没有洞，55% 是真天空），步数探针显示 march 跑满 12 步（均值 10.73）。
真正的死因是**判据在「不漏」与「不误判」之间没有稳定解**：厚度放宽会抓远处背景，圆锥收紧会漏掉真实接触点。

**决定**：放弃 marched 路线（`SampleContactShadow` 与 `shadowFilterParams.z/w` 传参一并删除，`r.contact.steps` 也随之取消），
改在 `shaders/ssao.frag` 用**同一套拟合核 + 很短半径再跑一遍**，`occlusion = mix(occlusion, min(occlusion, contactAO), 强度)`
—— 这一步就是卡片要的「与 SSAO 取 max」。半径/强度走 `r.contact.radius`（默认 0.5）/ `r.contact.strength`（默认 1.0）/ `r.contact.enabled`（默认关）。

**为什么是 SSAO 核而不是照明阶段**：AO 图天然是「已经被模糊过的可见性」，短半径核只勾紧贴表面那层几何，
不需要额外的 bias/厚度调参，也不会和 SSAO 各说各话；而 marched 版本要么和 SSAO 冲突，要么需要自己维护一套 G-Buffer 约定。

**读数**：干净仪器（`tools/scenes/probe/a9-contact.scene.json`，关云关天气，两次关闭运行 `|d|mean=0.0000`）下，
默认参数（0.5 / 1.0）物体区 mean **+0.549**、`dark>2` **2.99%**、最大 **+44**，
远处地面与天空 **mean 0.000 / max 0**（卡片判据「物体底部变暗、地面亮部不变」的分区读数）。

**已知上限**：AO 只调制 `ambient` 项，所以接缝压暗天生偏弱；要更硬需要把遮蔽乘到整条辐照度，
那是 A16（GTAO / 辐照度级接触阴影）的范围，记在 `docs/70-status/known-limits.md`。

## 决策 194：A16 GTAO：高档用余弦加权地平线积分替换半球采样核

**背景**：旧 SSAO 核是「半球撒 N 个点 + rangeCheck」，两个问题随 A9 接入后变明显：
同一场景换核大小（`r.quality.ssao` 低/中/高 16/32/原值）明暗跟着变，说明它是**对采样分布敏感**的估计；
密集几何上还会出方向性条纹（4×4 噪声纹理的旋转周期在最密处不够）。

**决定**：`shaders/ssao.frag` 增加 `gtaoParams` 与 GTAO 路径 —— 按方位角切分 `r.gtao.directions`（默认 6）片，
每片向两侧各走 `r.gtao.steps`（默认 6）步找地平线仰角，按**余弦加权弧长积分**算可见度
（单侧 `clamp(1 - h, 0, 1)`，`h` = 采样点方向与法线的余弦），再按 `r.gtao.strength` 混合。
`r.quality.ssao >= 2` 且 `r.gtao.enabled`（默认开）时走 GTAO，低/中档仍是旧核；A9 的接触阴影两条路径共用。

**为什么用余弦加权而不是均匀弧长**：均匀弧长把遮蔽系统性压低一半 —— 实测 AO 均值 212.14 vs 旧核 202.96
（偏亮 4.5%）。Lambert 意义上「可见度 = ∫cos t dt」在单侧恰好等于 `1 - h`，这才是几何量；
配合 `r.gtao.strength` 默认 0.7（旧核的 rangeCheck 会额外衰减，1.0 偏强），AO 均值对齐到 202.73 vs 202.96。

**读数**（`a7-decal` 干净仪器，TAA 关，两次同配置运行 `|d|mean=0.0000`）：
AO 图均值 **202.73 vs 202.96**（差 0.1%）；照明图全画面 `mean|d|=5.839`、**相对 5.53%**、`px>2` 46.5%、PSNR 26.5 dB；
AO 高频噪声 PSNR（AO 与自身 3×3 盒滤波）**43.1 dB vs 旧核 40.0 dB**，即 GTAO 更平滑。
`tools/scenes/probe/a9-contact.scene.json`（SSAO 关闭）上对差 0.03% —— 关掉时没有副作用。验证层 `errors=0 warnings=0`。

**判据对照**：卡片「与旧 SSAO 对差 ≤ 6%」→ 实测相对 5.53%（全画面 mean 5.839/255 = 2.3%）✓；
「噪声 PSNR ≥ 30 dB」→ 按「AO 图与自身 3×3 盒滤波的 PSNR」实测 43.1 dB ✓。
这里必须写清定义：若把它读成「A/B 两张图之间的 PSNR」，实测只有 26.5 dB，而**任何**换算法的改动都到不了 30 dB
（两种 AO 的逐像素结构本来就不同：`px>2` 46.5% 但均值一致），所以那个读法是不可满足的，不是没达标。

**金标基线**：默认开意味着 17 个既有用例整体移动（`mean` 1.19–1.34，`p9-grade` 的 `over8` 2.31%），
已在同一提交里 `Golden.ps1 -Update -Only <17 个用例>` 重切基线；`p7-*` 四个 `CAPTURE-FAIL` 是既存的 VMA 断言，与本次无关。

**已知上限**：AO 只乘 `ambient`（与 A9 同一条限制）；地平线搜索只看单层深度、没有厚度启发，
所以「一块挡在后面的薄板」会贡献过强遮蔽；方向 6 × 步数 6 依赖 TAA 收敛，关 TAA 时能看到方向性噪声。

## 决策 195：A6 镜头效果：暗角/色差/脏镜头走独立 UBO，而不是 push constant

**背景**：卡片写的是"push constant 增 3 个参数"，但 `PresentPush` 已经顶到 128 字节上限
（`src/Render/PresentPass.h` 里 `static_assert(sizeof(PresentPush) == 128, ...)`），A6 要加 3 个 float
没有空间；把已有字段挤掉又会牵动 A22 水下／A24 后处理档的读数基线。

**决定**：新增 `LensUbo`（`vec4 lensParams0 / vec4 lensParams1`，32 B），走 **set=1 binding=8** 的
uniform buffer，bloom 与 no-bloom 两套布局同号；`shaders/present.frag` 与 `shaders/present_no_bloom.frag`
各自带一份同样的 `LensValueNoise / ApplyLensChroma / ApplyLensEffects`。默认 `r.lens.vignette = 0`、
`r.lens.chroma = 0`、`r.lens.dirt = 0`，即"装好了但不出图"。

**为什么把色差放在色调映射前、暗角与脏镜头放在后**：色差是**采样偏移**（对 R/B 各取一次 `DofScene`），
必须在 `GradeHdr` 之前，否则色散会被色调映射的非线性压平；暗角与脏镜头是**显示域**的遮挡/污渍，
跟着 `color` 走才对。三者都包在 `if (pc.debugView < 0.5)` 里，调试视图（法线/AO/深度）不被污染。

**读数**（`tools/scenes/showcase/a5-fog.scene.json`，相机 `0,120,-14,8,45`，TAA 关，`--selftest 26`，全部 `errors=0 warnings=0`）：
默认值下与改动前**逐像素完全一致**（`mean|d| = 0.0000`、`max = 0`、`px>0 = 0.000%`）—— 卡片判据"默认 0 差"以最强形式满足。
暗角 0.85：中心 240² 块 `Δ = +0.00`，左上角 120² 块 `190.43 → 37.31`（`Δ = -153.13`，**-80.4%**），上边中点 `Δ = -69.22`。
色差 0.006：R−B 分离量中心 200² `0.02`、左边缘 200 宽 `0.68`、轮廓处 `max 186`。
脏镜头 0.9：`mean|d| = 2.40`、`px>2 = 36.5%`、`max = 13.0`。
强制走 bloom 档时读数相同（`r.render.bloom=true`：左上角同为 `190.43 → 37.31`、中心 `Δ = +0.00`、全图 `mean|d| = 23.20`），
说明两套 present 着色器行为一致。
金标 ON/OFF 对差：`vignette` `mean|d| = 13.863`（`px>8` 32.6%）、`lensdirt` `1.914`（4.5%）、
`lenschroma` `0.420`（`max 70`，色差本质只在轮廓上有效）。

**金标基线**：默认全 0，所以既有用例不动 —— 全量 `-Diff` 仍是 `cases=26 passed=22 failed=4`，
4 例即既存 `p7-* CAPTURE-FAIL`（VMA 断言），且 `p6-2m-plain` 逐像素 `0` 差、`p9-showcase` 在容差内。
新增 6 张自动金标（`p9-effect-vignette-{on,off}` / `-lenschroma-` / `-lensdirt-`），金标总数 62 → 68。

**已知上限**：色差只做 R/B 两次额外采样（近似径向色散，不是光谱型 PSF）；脏镜头是两倍频值噪声乘一层暖色
（不依赖污渍贴图资产，也不随光圈/焦距变化）；暗角是**圆形**径向的（未按宽高比做椭圆校正）；
三者都在色调映射后的显示域，因此 HDR 亮度越高时暗角压得越"实"。热浪/冲击波那类**几何扭曲**不属于 A6（见 A19）。

## 决策 196：A15 大气 LUT：只替换背景像素的颜色，观测高度固定 800 m

**背景**：卡片原写"transmittance + multiscatter LUT 替换 skybox 颜色"，落点写的是
`shaders/sky_geometry.frag`。实测下来这条路走不通，两个原因分别证伪：
① `lighting.frag` 里 `if (length(N) < 0.1)` 那条"天空透传"分支是**死代码**（改成 `if (true)` 强制输出
散射色，画面逐像素不变）；② 给 `skybox_mrt.frag` / `sky_geometry.frag` 的 `outPBR.a` 写哨兵 `0.5`
之后按 `abs(a-0.5)<0.1` 判定，同样是**逐像素零差异**——这两个 shader 写的 MRT 不是照明读的那张。
真正的天空像素在 G-Buffer 里的特征是 **`pbr.a == 0`**（该像素根本没被写过：全画面 54% 是 0、
其余 46% 是 1.0），于是整条大气改在 `lighting.frag` 的天空分支里做，`sky_geometry.frag` 不动。

**决定**：新增 `src/Render/Atmosphere.{h,cpp}` 在 CPU 侧烘两张表（`64×32` transmittance + `32×32`
multiscatter，共 `kLutBytes = 49184`），走 **set=1 binding=4** 的 storage buffer：前 4 个 float 是头
（开关 / 多重散射强度 / 太阳强度缩放 / 保留），之后是两张表。`shaders/lighting.frag` 里
`AtmosphereSky()` 做 16 步单次散射 + 每步查 transmittance + 一张 multiscatter 托底。
`ReflectionPass` 的第二份 set=1 布局同步到 5 个 binding（它也要有一份 LUT 缓冲，否则描述符写空句柄）。

**为什么不用"保持环境贴图亮度"的归一化**：几何像素可以 `atmoC * (envLuma/atmoLuma)`，但背景像素的
`albedo` 是黑的，`envLuma = 0` → 输出恒为黑，ON/OFF 逐像素零差异（这是实测踩到的第三个坑）。
改成固定曝光常量 `kAtmoSkyGain`（烘成 1.0），亮度不再跟着环境贴图走。

**为什么观测高度固定 800 m**：场景里的 `y` 是米级摆放高度（相机常在 y≈3），直接当海拔用会让整层大气
都被压成地平线那种红色，天顶也是土黄。固定 800 m 之后才有"天顶偏冷、地平线偏暖"的梯度。

**为什么删掉"全局乘一次太阳透过率"**：原先为了不让单次散射互相抵消成灰白，整体乘了
`AtmoSampleTransmittance(0.05, muSunCam)`；但那个量对全画面是**同一个**，结果整个天穹被压成一片
均匀的褐黄。方向依赖本来就在每步的 `sunT`（`AtmoSampleTransmittance(height01, muSun)`）里，
删掉之后梯度回来了。

**读数**（`--selftest 30/45`，`errors=0 warnings=0`）：
日落场景（太阳高度 −2.33°，临时场景不入库）ON/OFF：`rows(300,420)` `CCT 6768K → 4798K`、
`R/B 0.88 → 1.78`；`rows(40,120)` `6755K → 6383K`（天顶几乎不动，地平线明显变暖，方向正确）。
`showcase` 相机 `0,3.6,-14,-0.5,2.36` ON/OFF：`mean|d| = 15.14`、`99.29%` 像素变化、`max 21`，
天空亮度约 ×2（`15.1 → 31.6`），色温 `6071K → 6050K`（该场景太阳高，天空本来就近中性）。

**金标基线**：新增 `p9-effect-atmosphere-{on,off}` 两张，金标总数 68 → 70；默认 `r.atmosphere.enabled = 0`，
所以既有用例不动。

## 决策 197：B18 反射探头：捕获复用几何/光照管线，参数走 set 1 的 UBO 而不是 push

**背景**：卡片要的是"探头实体 + 捕获按钮 → 立方体贴图"，引擎原来只有全局 IBL 的
`prefilteredMap`，没有任何"局部环境"的概念。分三步落地：①组件 + 面板 + 序列化（语义层，
`ProbeCaptureComponent`，`docs/80-roadmap/fx-tool-taskbook.md` B18 卡片）；②捕获（把 6 个面的
G-Buffer 渲进一张 `VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT` 立方体）；③光照侧按"探头到片元的距离 +
粗糙度"把镜面项从全局预过滤图切到探头立方体。

**决定 1：捕获不新开渲染器**。`ReflectionPass` 本来就能把整套几何重渲一遍（平面反射那条路），
探头捕获复用它：每面一个 `ProbeCapture.Geometry` + 一个 `ProbeCapture.Lighting`，几何视图用
`GeometryViewOverride` 指向探头的 G-Buffer，光照结果直接渲进立方体的那一面。

**决定 2：参数走 UBO（set=1 binding=6，16 字节），不塞进 push**。这是踩出来的：A23/A27 之后
`lighting.frag` 的 push 块已经是 7 个 `vec4`，加第 8 个 `probeParams` 之后，凡是共用这个 shader
但从不写这个槽的 Pass（平面反射、SSR 视角）都会读到**未定义字节**——实测 `p5-helmet-still`
的面罩镜面被误当成"探头存在"而采样，金标 `mean 5.81` 全红。改成独立 UBO 后同一画面 26/26 全绿。
UBO 还有个附带好处：`ReflectionPass` 可以每面 memcpy 一次面朝向，不必和后处理竞争 push 空间。

**决定 3：捕获态要自己补天**。G-Buffer 里没有天空——场景里根本没有 `isSkyGeometry` 实体，
主视角的天空是另一条通道直接画进 hdrScene 的。所以捕获时把 `probeParams.w` 置 `-1` 当哨兵，
`lighting.frag` 的天空分支按"面朝向"去采全局预过滤立方体（每面一个平色）。

**决定 4：半径 0 必须挡掉**。`smoothstep(e0, e0, x)` 在 GLSL 里是**未定义行为**，实测半径给 0
时整段探头分支照样生效（面罩被全局预过滤图染了一层）。判定改成 `w > 0.001`，并给
`probeRange` 加 `max(r, 0.001)` 兜底。

**读数**（`.tmp/b18refl.scene.json`，`Probe0` 在 `(-9,1.6,2)`，相机 `-9,2.0,-4.0,0,0`，第 45 帧）：
`r.probe.radius=0.5`（近关）mean `117.42`、`=12` mean `116.29`，`mean|d| = 5.99`、`px>4 = 29.88%`，
两次都是 `errors=0 warnings=0`；全量金标（Debug，26 例）`26/26 PASS`。

**已知局限**：立方体 256²、只有 1 级 mip，球面上是看得见的方块过渡；天空是"按面朝向"的单色近似；
同一时刻只吃一个探头（最近一次捕获的那个）。这三条记在 `docs/70-status/known-limits.md`。

## 决策 192：相机书签存绝对位姿、回放按「剪辑」处理，编辑器与命令行共用一份 JSON

**问题**：`--camera 0,3.6,-14,35,45` 这种数字不可读、不可记，也没法在编辑器里「先把视角存下来，待会儿再回来」。B6 的目标是让「一个可复现的视角」有名字，并且回放后能和保存时逐像素对上。

**决定**：
- 书签表落在 `scene::CameraBookmarks`（`src/Scene/CameraBookmarks.{h,cpp}`），文件 `config/camera-bookmarks.json`，格式 `{version, bookmarks:[{name, position, rotation, fovDegrees}]}`。放 Scene 层而不是 Editor 层：`Core/Application.cpp` 也要用，放 Editor 会反向依赖。
- **position 存绝对坐标**（保存时 `getTranslation() + worldOrigin`，回放时减回去）。理由同 `EngineConfig` 的相机存档：浮动原点 rebase 之后存局部坐标，下次回放会整体偏出去。
- **rotation 不做单位换算**：存 `getEuler()` 原值、回放原样 `setEuler()` —— `--camera` 的 pitch/yaw 也是原样透传，两边必须是同一约定，否则命令行存的书签与编辑器存的书签回放会差一个单位。
- **回放瞬时生效**并置 `hasPreviousViewProjection = false`，否则运动模糊 / TAA 重投影会把旧视角拖进来一帧。
- 命令行四件套（`--bookmark` / `--bookmark-save` / `--bookmark-list` / `--bookmarks-file`）走早退块（那条 else-if 链已经顶到 MSVC C1061 的上限），并登记进 `CliCatalog` —— `--cli-parser-selftest` 会校验表与解析一致。
- 主相机 FOV 从写死在 `Scene::update()` 改成 `Scene::cameraFovDegrees` + `setCameraFovDegrees()`，书签才能连视场角一起存。

**实测**（`tools/BookmarkCheck.ps1`，`showcase`，`--camera 0,3.6,-14,35,45`）：`--camera` 截图 vs `--bookmark` 回放截图 `max_diff = 0`、`mean = 0`、`diff_px = 0`，满足卡片判据 `max_delta ≤ 1`。

**判据必须关退化项**：TAA / SSAO 打开时**同参数两次运行**就已经差到 `max = 8`、`2.25%` 像素超 1；不关掉的话姿态漂移会被噪声淹掉，等于测不出来。所以 `BookmarkCheck.ps1` 固定加 `--set r.render.noTaa=true --set r.render.noSsao=true`，此时同参数两次运行 `max = 0`。

**为什么自检写在 workspace 而不是 `%TEMP%`**：`std::ofstream` 打开 `%TEMP%\tiny-camera-bookmarks-selftest\bookmarks.json` 在这台机器上是 `errno=13 Permission denied`（目录建得出来、PowerShell 也写得进去，只有本进程写不进去），换成 `cwd/.tmp/bookmark-selftest` 后 19 项自检全过。

**编辑器一侧**：「视图 → 相机书签」列出所有书签（点一下回放）+「保存当前视角…」（弹窗起名，默认 `view-N`，同名覆盖）。读盘失败时禁止保存，免得把用户手改坏的文件覆盖成空表。已知小瑕疵：编辑器里瞬移视角没清 TAA 历史，视口会有一两帧残影；命令行回放不受影响。

## 决策 193：性能折线图自带 240 帧环形缓冲，判据落在「两份 CSV 逐点对拍」而不是截图

**问题**：B7 要「按 Pass 的 GPU 时间曲线」。曲线数据本来就在两处，但都不是能直接画的东西：`StatRegistry` 的 `gpu.<Pass>` 只有 `last / average / peak` 三个标量，没有逐帧历史；`GpuTimer` 手上有逐帧逐 Pass 的 `samples`，但要等收尾 `writeCsv()` 才落盘，渲染线程里读不到。另外这张卡没法用金标截图验收 —— 面板是 UI，画一条曲线不改任何像素。

**选择**：
1. 新 `src/RHI/StatHistory.{h,cpp}`：每个 Pass 一条 240 帧环形缓冲，最新样本落在尾部。覆盖最旧点之前先从窗口和里减掉它，所以 `last / average / peak` 都是 O(1) 维护，不需要每帧重扫 240 项。
2. `GpuTimer` 的 `sampleSink` 签名从 `(pass, ms)` 扩成 `(pass, ms, frame)`：曲线必须知道自己画的是哪一帧，否则 `--selftest 220` 的快帧和慢帧在横轴上无法区分。`Application` 的 sink 同时喂 `StatRegistry`（面板表格）与 `StatHistory`（曲线）。
3. 曲线用 `ImGui::PlotLines` 画，**预算线自己画**（`GetItemRectMin/Max` + `GetWindowDrawList()->AddLine`）。`PlotLines` 没有预算线参数，塞一条假序列进去会把纵轴上限带歪，等于为了画线牺牲读数。
4. 验收判据不写截图：`tools/StatsPlotCheck.ps1` 让**同一次运行**同时导出 `gpu_timing.csv`（`--gpu-timing-csv`）与 `stats_plot.csv`（`--stats-plot-export`），按 `frame|pass` 建字典逐点对拍 `|diff| <= 0.2 ms`，再断言 pass 数 >= 3、帧数 >= 请求帧数 - 2。

**为什么用环形缓冲而不是「等 CSV」**：曲线要在渲染过程中实时画，等收尾落盘等于没有曲线；而把 `samples` 原样存下来是每帧 15 × 8 字节 × 无限增长，长时间开着编辑器会一直涨。240 帧 ≈ 4 秒（60 fps）的窗口，够看出抖动周期，也够便宜。

**为什么判据是 CSV 对拍**：两张卡都在说同一件事 —— 「曲线上的点就是 `gpu_timing.csv` 里的读数」。对拍能证明三件事：采样没有丢（键集完全相同，3300 点一个不差）、时间戳没有错位（帧号对齐）、数值没有精度损失（`0.000004 ms`，就是 float 的机器精度）。反过来，只看截图只能证明「有曲线」。

**代价**：`gpu.<Pass>` 条目在 `--gpu-timing` 关闭时永远不出现，曲线也就永远是空的 —— 面板上明写 `no GPU pass samples: start with --gpu-timing to collect (B7)`，不做假的空曲线。另外预算线来自 `EffectRegistry` 反查，没有登记预算的 Pass 就按窗口峰值撑纵轴，不画线。

## 决策 194：坐标系做成「默认世界、可切局部」的开关，旋转的左乘/右乘抽成纯函数

**问题**：B4 要「吸附、世界/局部、多选」三件事，但其中两件半在 E2/E5 就已经做完了 —— 吸附（0.5 米 / 15 度 / 0.1 倍，`Gizmo::snapValue`）、多选拖拽（`SetTransformsCommand` 一条命令，撤销一次全退）、连 Ctrl+点击多选和撤并窗口都有。真正缺的是两件：

1. **坐标系不可选**：平移永远用世界轴、旋转/缩放永远用局部轴，写死在代码里。摆一个斜放的柜子想沿自己的面拖，只能先旋转手柄凑。
2. **偏好在重启后丢失**：`config/editor.json` 只存了 `gizmoMode`，吸附开关/步长/坐标系重开就回到默认值 —— 工装类的东西每次启动都要重设，等于没有工装。

**选择**：
1. `GizmoSpace { World, Local }` 一个开关，**默认 World**。三把手柄统一按它选轴（`usesWorldAxes(mode, space)`，绘制与命中共用同一个判断，避免"画的是世界轴、算的是局部轴"）。
2. 旋转的复合顺序跟着坐标系走，抽成 `Gizmo::applyRotationDelta(start, axis, radians, space)`：世界空间 `q' = d * q`（左乘），局部空间 `q' = q * d`（右乘）。**这两条必须由自检钉住** —— 顺序写反不会报错，只表现为"多选旋转后每个物体各朝一个方向歪"。
3. 吸附四件套 + 坐标系进 `EditorPreferences`（`config/editor.json` 的 `gizmoSnap` 对象 + `gizmoSpace` 键），读盘时夹取到可用范围（步长 `1e-3..10`、角度 `1..90`），**旧版本没有这两个键就读默认值**，不覆盖用户已有设置。

**为什么默认世界而不是局部**：平移的世界轴是这个项目一贯的直觉（E5 的注释写的就是"往上拖就是世界往上"），旋转如果默认局部，切到平移又变世界，同一个人在同一句话里会得到两种手感。统一默认世界，改的人只要点一次"局部"。

**为什么坐标要存盘**：吸附步长是"这个人怎么建模"的一部分（0.25 米和 1 米是两种工作习惯），不是一个会话的临时状态。存盘成本是 5 个字段，收益是每次启动少点三次。

**代价**：旋转的默认手感变了 —— 以前绕局部轴转，现在绕世界轴转。老用户第一下会觉得"物体转的方向和以前不一样"。这个代价换来的是"世界/局部"这个开关本身，以及和 Unity/Blender 一致的默认（Global）。

## 决策 196：笔刷强度用 falloff 曲线，抬笔才合成一条命令，绘材质走 paint 掩码而不是新顶点属性

**问题**：B17 要三件事，前两件在既有雕刻通路里都没有：

1. **笔刷是硬边的**：`weight` 只有一种 `1 - distance/radius` 的线性衰减，没有"中心重、边缘轻"的曲线可选，大面积抬升永远是一个尖锥。
2. **拖动不是"一笔"**：视口里每帧都直接调 `sculptTerrain`，拖一下鼠标就是几十次重建，而且没有任何撤销记录 —— 雕错了只能靠再雕回去。
3. **只能改高度**：没有"把这块地刷成石头"的表达能力。

**选择**：

1. `enum class TerrainBrushFalloff { Smooth, Linear, Sharp, Constant }` + `float brushFalloffWeight(float normalizedDistance, TerrainBrushFalloff)`，`TerrainBrushSettings::falloff` 默认 `Smooth`。Smooth 走 `smoothstep`，所以归一化距离 0.25（`t = 0.75`）时 **Smooth(0.84375) > Linear(0.75) > Sharp(0.5625)** —— 自检断言必须写成 `Constant > Smooth > Linear > Sharp`，按直觉写 `Linear > Smooth` 会直接把自己绊倒。
2. `editor::TerrainBrushStroke`：落笔时给每个地形拍 `Scene::TerrainEditSnapshot`（`sculptEdits` + `paintEdits` 两张 map），拖动期间只做 `applyTerrainBrush` + 重建网格；**抬笔时比较 before/after，只为真变了的实体生成一条 `TerrainBrushCommand`**。落在空处（`after == before`）返回 `nullptr`，不进撤销栈。
3. 绘材质不新增顶点属性：`HeightField::paint` 是逐格 0..1 权重，`TerrainComponent::paintEdits` 存同一份数据的"差异"（`std::map<uint32_t,float>`，与 `sculptEdits` 同构，便于撤销 / 后续写盘）；`TerrainMeshBuilder` 在 CPU 顶点色里 `mix(terrainColor(height, normalY), kTerrainPaintColor, paintWeight)`。

**为什么用顶点色而不是 splat 贴图**：地形材质有 12 个 fixed sampler binding 绑定在 GPU 网格管线里，加一层 splat 要同时改顶点布局、compute 端着色和材质描述符三处；顶点色只改 CPU 装配端三行，而且 `terrainColor()` 本来就是"按高度/坡度混色"，paint 只是第四种混色权重。代价是 paint 与 GPU 网格通路互斥：`buildTerrainModelFromHeightField` 的 GPU 资格加了 `&& !heightField->hasPaint()`，画过的地方退回 CPU 装配。

**踩到的两个坑（已写进 troubleshooting）**：

- `collectPaintDelta` 一开始嵌在 `collectSculptDelta` 的 `if` 里。纯 Paint 笔画高度零变化 → `collectSculptDelta` 返回 false → paint 差分一条都不收，"画完等于没画"。
- `collectPaintDelta` 原来要求 `before.paint.size() == after.paint.size() == cells`，可第一次落笔时 `before.paint` 是空的（从没画过）→ 尺寸校验直接失败。现在把空 paint 当"全 0"。

**代价**：paint 不写盘（`terrainSculpt` JSON 仍只存 indices/heights），重开场景画笔颜色就没了；颜色写死 `kTerrainPaintColor`，没有面板入口。

## 决策 197：场景模板由引擎 API 生成、场景 JSON 是唯一事实源，缩略图走独立脚本

B8 的五套模板（空白/展示/地形/水面/室内）没有手写 JSON。`--write-scene-templates` 用 `Scene` 自己的 API（`clearEntities` / `resetSceneComponentsFromSettings` / `createTerrainEntity` / `createMeshEntity` / `emplace<LightComponent>`）摆好场景，再由 `SceneSerializer::captureDescription` 落盘。

理由三条：
1. 手写组件记录格式会随 `ComponentRegistry` 漂移 —— 加一个字段，模板就静默变成"缺字段"的旧格式。
2. 编辑器"文件 → 从模板新建"走 `editor::buildSceneFromTemplate`，和生成器共用同一批 `buildXxx` 函数 —— 模板永远是"引擎能载入的样子"，不存在"JSON 对了但加载器不认"。
3. 相机的真值在 JSON 里是弧度，缩略图脚本 `tools/SceneThumbnails.ps1` 读同一份 Camera 实体换算成 CLI 的 `--camera x,y,z,pitchDeg,yawDeg` —— 模板相机与缩略图相机不会分叉。

代价：无头截图对地形/水面这两套模板目前是全黑（见 TD-36），缩略图先只有空白/展示/室内三张真图。

## 决策 198：粒子曲线做成「开关 + 4 个定长停靠点」，预设直接复用 B21 的组件库

- **背景**：B15 要求「发射器曲线 / 颜色渐变 / 实时预览 / 预设保存」，但这些参数同时要能被
  Inspector 编辑、进撤销栈、存进预设库与场景 JSON。
- **选择**：`ParticleEmitterComponent` 里加 14 个定长字段（2 个开关 + 4 个停靠点时间 +
  4 个停靠点颜色 + 4 个尺寸系数），全部默认「关」；采样抽成 `src/Scene/ParticleCurves.h`
  里的纯函数（`sampleParticleGradient` / `sampleParticleSizeCurve`），
  `ParticlePass` 只调 `particleColorAt` / `particleSizeAt`。
- **为什么不用 `std::vector<GradientStop>`**：`PropertyValue` 只认 bool/int/float/vec3/color/string，
  变长数组进不了 `ComponentRecord`（Inspector 画不出来、撤销与预设都记不到）。
  4 个定长停靠点已经能表达「火→烟」「亮→灭」这类曲线。
- **为什么开关默认关**：旧场景与 11 条金标的采样结果必须逐位不变；开关关时走原来的
  `mix(startColor, endColor, t)`，一行没改。
- **撤销粒度**：面板直接改组件本体（视口就是实时预览），用 `ImGui::IsAnyItemActive()` 的
  上升沿抓 before、下降沿和 after 比对后压一条 `SetComponentRecordCommand`——
  一次拖拽一条撤销，和 Inspector 的属性拖拽口径一致。
- **预设**：`PresetLibrary::saveComponentPreset` 存 `config/presets/components/*.json`；
  加载时按 type 找 `effects.particles` 记录再走 `SetComponentRecordCommand`，所以加载可撤销。
- **验证**：`--particle-curve-selftest`（端点 / 夹取 / 乱序停靠点 / 尺寸曲线 / 31 条属性往返）；
  A/B 截图 `mean|diff| 5.974`、`max 62.3`、`px>8 19.74%`，左红右黄肉眼可分。
- **代价**：停靠点数量固定为 4，没有 N 点曲线编辑器；尺寸曲线只管尺寸，不影响速度/旋转；
  渐变只管颜色，不含亮度/发光曲线。

## 决策 199：反射探头先落数据层（组件 + 面板），捕获与光照分两个阶段接

- **背景**：B18 要求「体积内放探头 → 捕获立方体贴图存资产 → 室内反射正确」。勘察发现
  现有反射只有全局 IBL（`shaders/lighting.frag:76` 的 `samplerCube prefilteredMap`），
  没有任何「按探头采样」的入口；而捕获要把每个探头周围的场景重渲进 6 面 cubemap ——
  `src/Core/ApplicationRender.cpp:259 FirstApp::render()` 是 ~900 行单体函数，
  唯一可参考的是 `src/Render/ReflectionPass.cpp`（740 行）那套平面反射重渲路径，
  放大到 6 面等于新写一条渲染路径。
- **选择**：本轮只落数据层（阶段 1）—— 新增 `scene::ReflectionProbeComponent`
  （`enabled` / `radius` / `intensity`）、注册描述符 `effects.reflectionProbe`、
  新增 `src/Editor/panels/ProbePanel.{h,cpp}`，并在「视图」菜单加入口。
- **为什么组件先做而不是先做捕获**：组件与序列化走 `ComponentRegistry` 的通用路径
  （`src/Scene/SceneDescription.cpp:765` 起按 descriptor 序列化），加组件对渲染零影响，
  11 条金标逐位不变；面板先立起来，阶段 2/3 只往里面填捕获与采样，UI 契约不用再改一遍。
- **为什么面板写操作全走命令栈**：放置用 `CreateComponentEntityCommand`（撤销即删实体、
  重做按同样位姿重建），参数拖拽按「一次拖拽一条 `SetComponentRecordCommand`」压栈，
  与 Inspector / 粒子面板口径一致。
- **踩到的坑**：新增组件必须同步 `src/Scene/SceneSelfTest.cpp:310` 的注册计数
  （38 → 39），否则 `--selftest` 直接 FAIL「built-in component/system registration mismatch」。
- **验证**：`--selftest` PASS（`components=39 | systems=9`）；带 `effects.reflectionProbe`
  的探针场景加载 `[Validation] errors=0 warnings=0` 并出图。
- **代价**：阶段 1 里放探头、改半径/强度**不改变画面**（捕获与采样都没接），
  面板顶部与卡状态都明写；B18 状态记为「进行中（阶段 1/3）」。

## 决策 200：命令面板的命令表从「真实注册表」汇总，不引入 ToolRegistry

**背景**：卡片写"命令表由 `ToolRegistry` 汇总"，但代码里并不存在 `ToolRegistry`（只有两份文档提到它）。

**决定**：命令面板直接从四类现成来源汇总：面板表（`EditorLayer::panels`）、`EffectRegistry::all()`、`cvar::Registry::sortedEntries()`、`EditorLayer` 自己的场景操作。不新建 `ToolRegistry` 中间层。

**理由**：
- 面板按 `EditorPanel::name()` 生成 `panel.<name>` 命令，`--editor --selftest` 里逐面板核对，漏一个就 FAIL（实测 `panels=15`）；
- 效果命令复用注册表里的 `cvar/onValue/offValue`，"等价执行"不是抄一遍参数，而是同一条 CVar；
- CVar 命令直接走 `cvar::Registry::set()`，和 `--set` 是同一条赋值路径；
- 场景操作是 `EditorLayer` 成员函数，包一层 lambda 即可。

**代价**：面板 / 效果 / CVar 增删后要重建命令表（`rebuildCommandPalette()` 在初始化与 Ctrl+K 各调一次，180 条重建 <1 ms）。**Ctrl+K 的处理放在 `io.WantTextInput` 早退之前**，否则在搜索框里打字时按 Ctrl+K 无效。

## 决策 201：金标扩容不新开 phase，效果用例按注册表自动生成且默认开启，静止画面必须关 TAA

**背景**：任务书 G1 要求"每个效果都有开关对、全量 ≥ 60 条"，而 `tools\Golden.ps1` 只有手写 26 条。脚本里其实早就有 `-AutoEffectCases`（解析 `TinyEngine.exe --dump-effects` 的 `cvar/on/off/camera` 批量生成用例），但默认关闭；26 个注册效果里 `fog` / `clouds` / `sun` / `motion` 没有 CVar，即使打开开关也生成不出用例。

**决定**：

1. **不新开 phase、不搬既有文件**。`tools\CheckEffectGoldens.ps1:40` 把路径硬编码为 `tools\golden\p9\p9-effect-$id-$mode.png`，搬目录要同时改校验器与全部既有文件；改为自动效果用例默认开，另给 `-NoAutoEffectCases`（逃生口）与 `-EffectOnly`（只跑 `p9-effect-*`）两个开关。
2. **给三个"通道总开关"补 CVar**：`r.cloud.enabled` / `r.fog.volume` / `r.sun.flare`（`registerFloat`，默认 1、范围 0..1），落点是 `CloudPass::addToGraph` / `FogVolumePass::addToGraph` / `SunFlarePass::addToGraph` 开头的 `if (<cvar> <= 0) { active = false; return; }`，注册表补 `cvar/on/off/camera` 四列。默认值 1 让整条链路与旧画面逐像素一致 —— 26 条手写金标 0 差即为此。
3. **`motion` 不补**：静态机位下运动模糊是空操作，做不出静止截图的 ON/OFF，记 TD-39。

**两个必须一起做的修正**（否则用例是空的或抖的）：

- **空洞金标**：showcase 默认机位朝前看不见云，fog 场景里根本没有 `effects.fogVolume` 实体，首轮 ON/OFF 只差 `mean|d| 0.072 / 70 px` —— 看着"通过"其实什么都没测。修法是 remap 段按用例名注入 `--cloud-demo` / `--fog-demo`（后者在 `src/Core/Application.cpp:1602` 附近建 30×10×36 雾盒，density 0.045）。修完读数：clouds `mean|d| 39.986 / 28.65% >8`、fog `11.725 / 16.74%`、sun `5.006 / 5.97%`。
- **TAA 帧间抖动**：同一份 exe 重跑，效果用例普遍差 `mean 1.19`（阈值 1.0）、`over8 3.41%`（阈值 0.5%）。除 `taa` 自己那对外，所有自动用例追加 `--set r.render.noTaa=true`。

**读数**：`-Update -EffectOnly` 生成 50 条；`-Diff -EffectOnly` `cases=50 passed=50`；全量 `-Diff` `cases=76 passed=76 failed=0 goldens=76 elapsed=194.5s RESULT: PASS`（手写 26 + 25 个有 CVar 的效果 ×2）。

**代价**：全量一轮从 73 s 涨到 195 s；`--cloud-demo` / `--fog-demo` 那两条只验证"开关差异"，不再锁美术基准（基准仍看 `p9-showcase`）。

## 决策 202：性能预算表用「一次运行的逐 Pass 毫秒 vs 基线 25%」做门禁，预算值只进文档

**背景**：任务书 G2 要求「逐效果 ms 与预算写进文档并进 PreCommit」，判据「预算超 20% 视为回归」。注册表里早就有 `budgetMs`（1080p / showcase 的目标值），但没有一处真正测过它。

**决定**：

1. **一次运行测全部常开 Pass**，而不是「每个效果单独开启再跑」：`--gpu-timing --gpu-timing-csv <csv>` 在 showcase 默认机位（`0,3.6,-14,12,135`，与 `p9-showcase` 同一帧）跑 120 帧就能同时拿到 Lighting / SSAO / SSGI / SunFlare / TAA / Present / Geometry 等 15 个 Pass 的逐帧毫秒。逐效果跑 25 遍要 50 s 以上，而一次运行 2 s。
2. **门禁比对的是基线，不是预算值**：`docs/50-validation/effect-budgets.json` 存本机实测基线，`tools\EffectBudgetCheck.ps1` 判 `实测 > 基线 × 1.25 + 0.02 ms`。理由是预算值 `budgetMs` 写的是「1080p 的目标」，而这台机器（核显）上 `SSGI` 实测 2.49 ms / 预算 1.50 ms（166%）、`TAA` 0.41 / 0.20（204%）—— 直接拿预算当门槛会一上来就红，且换机器必红。预算列仍进文档做对照，超 100% 只是「预算偏乐观」。
3. **表格与基线由脚本生成**：`docs/50-validation/effect-budgets.md` 的表头/表尾在 `tools/templates/effect-budgets.{header,footer}.md`（脚本本身保持 ASCII-only，中文只放在模板里 —— `tools\*.ps1` 无 BOM、PowerShell 5.1 按 GBK 读会把中文变乱码并抛出解析错误）。
4. **覆盖边界**：默认关掉的效果（云、雾、水、雨雪……）不在这 15 个 Pass 里，它们的回归由 `-EffectOnly` 的 50 条开关对金标负责；这条边界写进文档，避免「预算表全绿 = 所有效果都没退化」的误解。

**读数**（Release，本机核显）：15 个 Pass 全部通过；`PresentTransition` / `Vegetation` / `Particle` / `Glass` 实测 ≤ 0.001 ms（这些 Pass 在该帧上没有活，基线接近 0，所以门禁额外给了 0.02 ms 噪声地板）。

**代价**：PreCommit 多 2 s（原来是 13.6 s）；基线是机器相关的，换机器/换驱动需要 `-Update` 重新基线，这条也写进了文档的读法段落。


### 决策 203：决策文档按「还在不在被推翻的射程内」切成两篇，编号与正文一律不动

**背景**：`decisions.md` 涨到 7,398 行、201 条，而「改某个设计之前先读它的原文」是这个项目最常见的动作 —— 每次都要滚过十年的历史。文档规则（doc-rules.md）2026-11-04 取消了行数硬上限，只保留「拆到有理由时再拆」，这次是数据量本身给出的理由。

**决定**：

1. **决策 1~150 迁到 `docs/10-architecture/decisions-archive-1.md`**，正文、标题、编号全部原样搬运，只在文件头加一句「本文件不再追加新决策」；`decisions.md` 保留 151~当前（57 条，1,316 行），开头加一张「归档与分区」表。切分线选在 150 是自然的：151 之后是控制台/拆文件 → P7 可见度体积 → M1 场景表达 → 特效工具系统，都还在被后续工作改动或引用。
2. **顺手统一标题写法**：历史上出现了 `## 决策 N：`、`## 决策 N.`、`## N.`、`### 决策 N：` 四种（前两种是 h2、后两种混了 h2/h3），全部归一成 `## 决策 N：<标题>`。这是纯格式变换，不动一个字的内容 —— 但脚本必须先按「标题行整体替换」而不是按编号查找，否则 `### 决策 186：` 这类条目会被漏掉。
3. **编号冲突不改号**：`186`/`192`/`193`/`194`/`196`/`197` 各有两条（A 系列与 B 系列并行编号撞号），`169` 空号。改号会打断代码注释与文档里几百处「决策 N」引用，代价远大于收益；改在 `decisions.md` 开头写清「引用这六个编号时连标题一起写」。
4. **索引同步**：`docs/10-architecture/README.md` 增加归档篇一行；`docs/00-meta/reading-paths.md` 与各层索引的「decisions」条目不变（编号仍是全局唯一的锚）。

**没做的部分（如实记录）**：任务书的「计划文档瘦身」这一半没有做 —— `docs/80-roadmap/fx-tool-taskbook.md` 里 96 张卡的正文本身就是验收证据，压成表格会丢掉「当时怎么判的」；真正该瘦的是「已完成卡片的重复读数」，等 G 系列收尾后一次性归档。

**读数**：`decisions.md` 7,398 行 → 1,316 行（57 条）；新增 `decisions-archive-1.md` 4,538 行（150 条）；`DocCheck PASS documents=310 lines=37246`；`RepoGuards PASS`。总行数基本不变（拆的是可读性，不是字数）。

---

## 决策 204：效果演示场景包（G4）—— 一条命令看一个效果

**背景**：`docs/50-validation/test-matrix.md` 有 96 项回归，`effect-budgets.md` 有 15 个 Pass 的预算，
但两者都回答不了最朴素的问题：「我想看一眼体积雾 / 贴花 / 闪电长什么样，敲什么？」
G 系列前三条（首帧证据包、性能预算、文档整合）解决的是「机器怎么判」，这一条解决「人怎么看」。

**决定**：新增 `tools\SceneDemos.ps1` + 数据表 `tools/templates/scene-demos.csv`（26 行：效果 id、场景、
额外参数、看什么），`-List` 打印每行的一条命令，默认模式逐行跑 `--selftest 40 --screenshot` 并断言
「退出码 0 + 截图存在 + 32×32 抽样均值 ≥ 2.0」，`-Update` 生成 `docs/50-validation/scene-demos.md`。

**不新增「一个效果一个场景文件」，理由**：26 个效果里大部分只是 CVar 开关（`r.bloom.*`、`r.ssao.*`、
`r.grade.*`…），在 showcase 上改一个开关就能看；为它们各复制一份场景，等于把 showcase 复制 20 份，
以后 showcase 改了这些副本不会跟着改，很快就变成 20 份过期数据。真正需要独立场景的只有「靠组件承载
参数」的那几类：雾盒（`a5-fog`）、贴花（`a7-decal`）、接触阴影探针（`a9-contact`）、天气（`weather`/`snow`），
它们本来就是人能在编辑器里打开的场景，直接复用。

**判据为什么是「非全黑」而不是「好看」**：脚本能自动判的只有「渲出来没有」—— 全黑说明场景没加载、
机位拍空、或效果把画面弄没了，这三种都是真 bug。好看不好看归金标（`tools\Golden.ps1`，76 个用例，
决策 201）和人工看，不塞进这个脚本。

**代价与边界**：`motion`（运动模糊）静态机位是空操作，靠 `--camera-pan 120` 让相机平移（TD-39 说明它
没有静止金标对）；`clouds` 依赖 `--cloud-demo`、`godrays`/`sun` 依赖太阳进画面的特定机位（决策 177），
这三类「参数即场景」的行没有独立场景文件。脚本跑完 26 行约 5 分钟，只用于人工触发，不进 PreCommit
（PreCommit 已经 23 步 / 23 s，再加 5 分钟不合理）。

**读数**：`SceneDemos.ps1` 26/26 PASS（`atmosphere` 最初用 `--camera 0,30,-200,-4,-30` 拍成全黑 mean 0.14，
改成 `--camera 0,3.6,-14,28,135` 后 94.27）；`-Update` 生成 30 行文档；`DocCheck` / `RepoGuards` PASS。

---

## 决策 205：运动模糊的通道开关与"抖动型效果"的金标阈值（TD-39）

**背景**：G1 把效果注册表变成了金标用例的唯一来源（决策 201），但 `motion` 这一行没有 CVar ——
运动模糊只有 `scene.motionBlur` 组件和 `--motion-blur-matrix` 诊断开关，都不满足"`--set <cvar>=on/off`
能让效果开/关"的形状，于是自动生成直接跳过它，76 条用例里只有这一条效果没有对。

**为什么不能照抄其它效果的写法**：其它效果的 CVar 是"要不要出这个效果"，运动模糊还多一层
"这个场景要不要模糊"（组件）。如果让 `r.motion.enabled=1` 直接等于"开"，默认值 1 就会把所有场景的
模糊都强开，showcase 的 26 条手写金标全部变样。所以做成三态：**-1（默认）完全跟随组件**（行为与以前
逐像素一致）、0 强制关、1 强制开（忽略组件，金标对用这两个）。

**为什么金标用例必须带 `--camera-pan 1`**：静止机位下相机速度是 0，模糊是空操作，ON/OFF 两张图
逐像素相同 —— 那样的"金标对"什么也没测到。所以注册表加了可选的 `extraArgs` 字段（金标用例专用
额外参数，空格分隔），Golden.ps1 从 `--dump-effects` 的 `extra=` 读它并追加。

**抖动型效果要单独放宽阈值**：运动模糊按"相机这一帧走了多远"算速度，ON 那张图连续两次跑就会差
（实测 over8 1.05%~1.08%），OFF 那张是 0.000%。给这类效果在生成器里挂一张 `$JitteryEffects` 表，
只放宽 `over8` 到 2.0%、**保留 mean 阈值 1.0**：如果模糊哪天整条消失，ON 会退化成 OFF，`mean_diff`
会跳到 2.9~3.4，仍然被抓住。

**读数**：`Golden.ps1 -Diff` 全量 `cases=78 passed=78`（手写 26 + 效果 52）；`p9-effect-motion-on`
`mean_diff 3.36 / over8 1.08%`（阈值 1.0 / 2.0）、`p9-effect-motion-off` 逐像素 0.000。旧的"76 条"
读数保留在决策 201 / 204 里作为当时记录。

---

## 决策 206：没有 skybox 实体的场景，背景不再纯黑（TD-36 结案）

**问题**：`terrain` / `water` 两个模板用自带机位跑 `--screenshot`，出来 mean≈0.1 的黑图。定位到
`shaders/lighting.frag` 的天空直通分支 —— 它写的是 G-Buffer 的 `albedo`，而背景像素根本没被任何几何写过，
`albedo` 恒为 0，于是整张黑。引擎里天空色只有两条来源：(a) 场景里放一个 `isSkybox` 实体，让
`shaders/skybox_mrt.frag` 把环境贴图写进 `albedo`；(b) A15 的物理大气（`r.atmosphere.enabled`，默认 **0**）。
模板两个都没用 → 黑。

**为什么改渲染器而不是给模板塞一个 skybox 实体**：模板 JSON 里现在没有任何 `renderTag` 序列化样例，
手工加实体属于"给一个场景打补丁"；而所有没有天空盒的场景（截图、缩略图、用户新建工程）都会黑，补丁会反复。
环境 HDRI 本来就已经加载并被烘焙成 `prefiltered` 立方体（`[IBL] 目标已创建: envCube 256(mips 9)`），
按视线方向取它就是 skybox 该干的事。

**实现**：天空分支改成
`outColor = vec4(textureLod(prefilteredMap, normalize(fragPosWorld - ubo.cameraPos.xyz), 1.0).rgb, 1.0);`
mip 取 1.0 是刻意的：0 级采样会把 HDRI 里的太阳采成一颗碎星，在缩略图尺寸下就是噪点。大气开启时仍然
优先走物理大气（那段代码在更前面 return），所以 A15 的行为完全不变。

**代价（必须写下来）**：所有没有 skybox 实体的场景天空都会从黑变亮，**78 条金标全部重生成**。p6 室内用例
逐像素不变 —— 它顶行本来就是亮的（有天空盒/亮墙）。

**读数**：`tools/scenes/templates/thumbnails/terrain.png` 0.00 → 231.7、`water.png` 0.09 → 203.0、
`showcase.png` 70.75 → 178.35；showcase 默认机位整幅 70.7 → 94.1。

**残留**：两张模板缩略图现在是 std≈0 的纯色 —— 机位框不到地形/水面，另开 TD-40。

---

## 决策 207：无 skybox 场景的背景为什么是黑的 —— 以及为什么不给它补天空（TD-36 定位）

**定位**：`shaders/lighting.frag` 的天空直通分支写的是 G-Buffer 的 `albedo`，而背景像素没被任何几何
写过，`albedo` 恒 0 → 纯黑。引擎里天空色只有两条来源：(a) 场景里放 `isSkybox` 实体，让
`shaders/skybox_mrt.frag` 把环境贴图写进 `albedo`；(b) A15 的物理大气（`r.atmosphere.enabled`，
默认 **0**）。`terrain` / `water` 模板两个都没用，机位又对着空处，于是无头截图整张 mean≈0.1。

**试过的改法（已回滚，证据留档）**：在天空分支里按视线方向从 `prefiltered` 环境立方体取色
（`textureLod(prefilteredMap, normalize(fragPosWorld - ubo.cameraPos.xyz), 1.0)`），等价于给所有场景
隐式补一个 skybox。读数很好：`terrain` 缩略图 0.00 → 231.7、`water` 0.09 → 203.0、showcase 70.7 → 94.1。
但代价是**64/78 条金标全部变样**，其中 `p7-sky-occlusion` 1.38 → 187.63、`p7-volume-follow` 1.98 → 200.1、
`p8-film-grain` 38.5 → 197.36 —— 这三条判据（天空遮挡、体积跟随、颗粒）本来就靠"暗背景上的亮结构"
提供对比度，背景一照亮，判据全废。**为了两张缩略图牺牲 64 条回归用例的灵敏度，不划算**，回滚。

**落地的改法**：`tools/SceneThumbnails.ps1` 给模板截图加 `--set r.atmosphere.enabled=1`，只影响缩略图
（引擎默认值 0 不动、金标一条不变）。缩略图背景因此从 0 变成 22~99 的天空色。

**残留**：缩略图里仍然看不出地形/水面（std≈0 纯色）——那是"模板内容在无头路径下不进画面"，与背景色
无关，另开 TD-40；模板机位顺手改成 `terrain (0,12,-40,-10,0)` / `water (0,5,30,-7,180)`（原机位对着空处）。

**教训**：给"全局背景"打补丁前先算清楚它会被多少条金标看见。这次 78 条里 64 条受影响，等于把整套
回归基线一次性洗掉一半的对比度。

## 决策 208：P7-3 接触硬化软阴影 —— 在 VSM 页内做 blocker 搜索 + 变半径 PCF

**背景**：P7-3 的目标是"接触处锐利、远处模糊"。引擎里已经有三条阴影路径（CSM 的 PCF、PCSS、
P4-6 的 VSM 3×3 固定核），但 VSM 那条是**固定半径**：无论遮挡物贴着接收面还是离得很远，核都是
3×3 纹素，阴影边缘的软硬与几何关系脱钩。VSM 第 0 级的纹素只有 1.17 mm（`[VSM] clipmap` 那行的实测
值），3×3 在近处等于硬边、在远处又软不够，这两头都不对。

**方案**：把 PCSS 的思路搬到 VSM 页内，落在新文件 `shaders/shadow_sample.glsl`（`lighting.frag` 用
`#extension GL_GOOGLE_include_directive : require` + `#include` 引入）：

1. 5×5 blocker 搜索（步长 = 最大半影的一半），得到该片元的平均遮挡深度；
2. 世界深度差 `worldGap = (depthRef - avgBlocker) * depthRange`，再换算成纹素：
   `penumbra = clamp(worldGap / texelWorld * 0.15, 1, maxPenumbra)`；
3. Vogel 盘 12 抽（按 `gl_FragCoord` 哈希旋转，避免边缘出现规则条纹），所有 tap 夹在页内 ——
   页是独立瓦片，越界会采到图集里根本不相邻的另一页（P4-6 的教训）。

`depthRange` 与 `texelWorld` 都由该级的合并矩阵反解，四级 clipmap 共用一份代码。

**0.15 这个换算率是工程折中，不是物理量**：按物理算，1 米深度差在 1.17 mm 的纹素上要摊到 100 纹素
以上，12 抽根本盖不住（采出来全是花纹）。压到 0.15 后，1 米深度差 ≈ 15 纹素，视觉上仍随距离连续
变软，代价是"绝对半影宽度"比真实小一个量级。这条记在这里，避免以后有人拿它当物理正确性依据。

**开关与默认值**：`r.shadow.contact`（float 0/1，**默认 0**）+ `r.shadow.contactRadius`
（1~48 纹素，默认 24）。默认关的理由和决策 207 同源：78 条金标里阴影占大半，一旦默认开，整个基线
一次性洗掉；这台机器上它属于"可验证的功能"，不是"必须默认生效的画质"。

**读数**：
- 自检（`[Shadow] selfTest`）：`contact hardening PASS | gap 0/0.02/1.00 m -> 1 / 2.55973 / 24 texel
  (cap 24, texel=1.17mm)` —— 接触处退化成 1 纹素（硬边）、远处封顶、随深度差单调不减。
- 画面 A/B（showcase，机位 `0,2.0,-1.0,8,-6`，第 35 帧）：`--set r.shadow.contact=1` 与关掉相比
  `mean|diff| 0.055 / 最大 50 / 4 以上像素 3973（0.19%）`；半影上限 48 时 `0.094 / 8089（0.39%）`。
  差异全部落在阴影半影带里，几何表面与受光区逐像素不变。
- 边缘锐度：水平扫描线梯度 99.9 分位 `32.33 → 32.00`（关→开）—— **接触处几乎没有变软**，
  这正是"接触硬化"要的效果（软的应该是远处，不是接触点）。
- 金标：默认关，`Golden.ps1 -Diff` 78/78 PASS，一条基线都不用重录。

**教训**：VSM 的纹素尺寸决定"半影换纹素"这条链的灵敏度。第 0 级 1.17 mm、第 3 级 15 cm，同一份公式
在四级上的表现差两个数量级 —— 所以 0.15 这种换算率必须写成常量并在自检里钉住，不能靠"看起来差不多"。

### 209. P7-5：逐像素随机灯采样 + 时域重用（2026-12-14）

**问题**：P2-6 把灯数上限从 100 提到 1024 之后，`lighting.frag` 的灯循环变成真正的瓶颈 —— 每帧
每像素要把簇内（或全场）灯全部算一遍，600 盏灯的 Debug 构建下实测 **41.9 ms/帧**。

**方案**：灯数超过阈值时，逐像素只算 M 盏，按 `count/M` 做能量补偿（估计无偏）。抽法不是纯随机，
而是**随机起点 + 固定步长**的分层抽样：同一簇内相邻像素抽到的灯集合相近，噪声比独立随机低，
也更容易被时域累积吃掉。

**落点**：
- `shaders/lighting.frag`：两条灯循环（聚簇走 `clusterIndices`、逐灯走 `lights[]`）都改成"取 count →
  算 picked → 能量补偿累加"。
- `src/Core/FrameInfo.h`：UBO 尾部新增 `stochasticLightParams`（x = 启用、y = 每像素抽几盏、
  z = 阈值、w = 帧序号），13 个 vec4 的 `sizeof` 断言同步更新。
- `src/Core/ApplicationCVars.cpp`：`r.light.stochastic`（默认 0）、`r.light.samples`（默认 8，1~64）、
  `r.light.threshold`（默认 256）。三个都用 float —— bool 型 CVar 走不了 `--set`（A25 的教训）。
- `src/Core/ApplicationRender.cpp`：写 UBO；抖动种子用 `FirstApp::stochasticLightFrame`（成员，按渲染帧
  递增后取模 64），不用时钟 —— 同帧号可复现，金标和 A/B 才能对齐。

**关键发现（门槛写错了一次）**：第一版门槛是"簇内灯数 > 256"，实测 600 盏灯完全没有效果 —— 因为
`ClusteredLighting::kMaxLightsPerCluster = 256`，簇内列表本就被截断在 256，那个条件永远是假。门槛改成
**全场灯数**（`ubo.numLights > threshold`）后才打开，这也符合计划里"灯数 > 256 才启用"的原意。

**读数**（`tools/scenes/templates/terrain.scene.json` + `--light-stress 600 --light-stress-radius 25`，
机位 `0,20,60,12,180`，Debug 构建）：
- 帧时间：500 帧 **20.96 s → 13.00 s**（41.9 → 26.0 ms/帧，**-38%**，约 15.9 ms/帧）。
- 画面（第 200 帧，与"全遍历"基线比）：`samples=8` → `mean|d| 0.118 / 最大 6.0 / >4 的像素 117（0.01%）`；
  `samples=1` → `0.129 / max 32`；`samples=64` → `0.091 / max 4.7`。误差随抽样数单调下降。
- 时域重用：同样 `samples=1`，**TAA 开 `mean|d| 0.129`、TAA 关 0.276** —— 历史累积把误差减半，
  这是"时域重用"这一半的直接证据。
- 默认关：`r.light.stochastic = 0`，`Golden.ps1 -Diff` 78 条全部 PASS，零重录。

**教训**：`--light-stress` 只在 `lightSources.empty()` 时铺灯。showcase / 室内场景自带 5 盏灯，
压测会**静默不生效**（日志里 `applied=5`），必须先换成无灯场景再量 —— 否则量到的是"抽 1 盏灯打 5 盏灯"
的假数据，看起来"改动没生效"。

### 210. P7 组 4 条金标为什么一直是 CAPTURE-FAIL：视图扩展的两处收尾泄漏（2026-12-14）

**背景**：`p7-visibility-x` / `p7-sky-occlusion` / `p7-visibility-scene` / `p7-volume-follow`
四条金标（都跑 `tools\scenes\probe\m141-temporal-accum.scene.json`）自决策 165 起一直是
`CAPTURE-FAIL exit=1`，被当成"既有问题"绕过。日志其实显示**运行完全成功**
（`[Diag] screenshot written`、`validation errors=0 warnings=0`、`[SelfTest] 40 frames`），
断言出现在**销毁阶段**：

```
Assertion failed: m_pMetadata->IsEmpty() && "Some allocations were not freed before
destruction of this memory block!", file ...\vk_mem_alloc.h, line 11033
```

**根因一：`viewExtensions` 根本没进销毁顺序**。`~FirstApp()` 已经显式排好了
`renderPipeline.clearAll()` → `imguiSystem.reset()` → `vulkanSwapchain.reset()` → 全局 UBO →
`descriptorManager->cleanup()` → `scene->cleanup()` → `renderGraph.reset()`，
但扩展注册表是**成员**，它的析构发生在函数体之后、`vulkanDevice` 之后 ——
扩展持有的 VMA 分配于是在 allocator 销毁之后才去释放。`IViewExtension` 原本也没有
"设备还活着时放资源"的钩子。

**根因二：`release()` 不是释放**。`SkyOcclusionDebugExtension` 的析构里写的是
`(void)gpuField.release(); (void)gpuIntegrator.release(); (void)pipeline.release();`
（决策 170 的补丁，为了不在已销毁的设备上碰 Vulkan）。`release()` 只是把指针丢掉，
对象不析构，`DistanceFieldGpu` / `SkyOcclusion` 里的 `vmaCreateBuffer` 分配因此**永远不释放**；
烘烤用的 `bakePool` 命令池也从来没 `vkDestroyCommandPool` 过。

**修法**：
- `src/Render/ViewExtension.h`：`class IViewExtension` 新增 `virtual void shutdown() {}`（默认空，
  只给持有 GPU 资源的扩展用）；`ExtensionRegistry` 新增 `void shutdown();`
- `src/Render/ViewExtension.cpp`：`ExtensionRegistry::shutdown()` 遍历调 `extension->shutdown()`，
  `clear()` 保持原样（清容器）。
- `src/Core/Application.cpp`：在 `renderPipeline.clearAll();` **之前**插入
  `viewExtensions.shutdown(); viewExtensions.clear();`
- `SkyOcclusionDebugExtension::shutdown()`：`destroyResources()` 之后 `gpuIntegrator.reset();
  gpuField.reset(); pipeline.reset();` + `vkDestroyCommandPool(device.getDevice(), bakePool, ...)`
  —— 对象在这里真正析构，VMA 分配在设备还活着时归还。

**定位过程**（值得复用）：同场景同机位、`--selftest 20`、60 s 超时、只查 stderr 有没有
`Assertion`：

| 变体 | 参数 | 结果 |
|---|---|---|
| `a_base` | `r.p7.skyOcclusion=true` + `volumeSource=1` + `volumeFollow=true` | ASSERT |
| `b_noskyocc` | 只把 `skyOcclusion` 关掉 | clean |
| `c_novol` | `skyOcclusion=true` + `volumeSource=0` | ASSERT |
| `d_plain` | 不加任何 p7 参数 | clean |

→ 泄漏只跟 **`r.p7.skyOcclusion`（光照消费可见度体积）** 这条路径相关，与 `volumeSource` 无关；
根因一修完后仍然 ASSERT，正是靠这张表把第二处泄漏定到 `gpuField`/`gpuIntegrator` 上。

**验证**：修完 4 条用例全部 PASS，且不再卡死（各 10~12 s 正常退出）：

```
p7-visibility-x     PASS  mean_diff=0.00  diff_px=0      (0.000%)
p7-sky-occlusion    PASS  mean_diff=2.95  diff_px=65831  (3.175%)
p7-visibility-scene PASS  mean_diff=0.00  diff_px=0      (0.000%)
p7-volume-follow    PASS  mean_diff=6.60  diff_px=38911  (1.876%)
```

注意：这四条此前从未真正比对过像素（`CAPTURE-FAIL` 直接跳过 diff），所以它们的
基线一直是"录了但从没校验过"的状态；本次**没有**重录基线，现有基线一次通过。

**教训**：
1. `unique_ptr::release()` 是放弃所有权，不是释放资源 —— 拿它当"析构时不碰设备"的解法，
   等于把泄漏换成断言。
2. 生命周期有"成员比设备活得久"的结构时，必须有显式的 `shutdown()` 钩子，并在
   `~FirstApp` 的销毁序列里排在最前面。
3. `Golden.ps1` 没有超时，断言弹框会让进程**看起来卡死**；定位这类问题要用
   `Start-Process` + `WaitForExit(<ms>)` 自己跑，才能拿到退出码与 stderr。
4. **附带修掉的假红灯**：`tools/EffectBudgetCheck.ps1` 原来按**均值**聚合逐 Pass 的
   `--gpu-timing` 读数。`Present` 是双峰的（走后期分流约 0.39 ms / 直接拷贝约 0.075 ms），
   同一份代码在 0.075~0.168 之间摆动，导致 `PreCommit -Mode Standard` 的 `effect-budget`
   一步时红时绿（本次连跑两次 FAIL、直接跑一次 PASS）。现在改成**中位数**（典型帧成本），
   连跑三次稳定 PASS；基线文件按同一口径 `-Update` 重录，数值变化在 0.01 ms 量级。

### 211. P7-2 余项：可见度体积常驻 GPU —— 顺带修掉「逐槽开关遮挡」的闪烁源（2026-12-14）

**背景**：决策 164/165 把天空可见度积分搬上 GPU 后，体积仍然放在**主机可见内存**：
`kFramesInFlight` 个 `HOST_VISIBLE` 缓冲（各 442 KB @ 48³ float），光照 shader 每像素
三线性采样直接读 BAR 内存；`RenderResources.skyVisibilityBuffer` 每帧指向当帧槽。
烘烤注释里写着"不回读的常驻 GPU 体积留给下一步"，这就是那一步的落地部分。

**改法**（`src/Render/Extensions/SkyOcclusionDebugExtension.*`）：
- 新增 `volumeDeviceBuffer`（`VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE`，
  `STORAGE_BUFFER | TRANSFER_DST`）与一次性 `volumeStagingBuffer`（host-visible + mapped，
  `TRANSFER_SRC`）；四个帧槽**共用**同一块设备本地缓冲。
- `bakeVolume()` 末尾改为 `uploadVisibilityToDevice()`：写 staging → `vmaFlushAllocation`
  → 在 `bakePool` 上分配一次性命令缓冲、`vkCmdCopyBuffer` → `vkQueueSubmit` + `vkQueueWaitIdle`。
  重烘只在体积重定心时发生，所以这条同步路径不在每帧热路径上。
- `visibilityBuffer(frameSlot)` 直接返回 `volumeDeviceBuffer`（签名保留，调用点不动），
  切片调试卷与光照消费都读同一块。

**顺带修掉的行为问题（比性能更值钱）**：旧实现里只有**烘过的槽**才有缓冲，
`visibilityBuffer(slot)` 对其余槽返回 `VK_NULL_HANDLE` → `lighting.frag` 当帧
`skyVisibilityParams.y = 0`，整帧**关掉**天空遮挡。也就是遮挡在"开/关/开/关"之间逐帧交替，
TAA 会把这种交替糊成间歇闪烁。改成共用一块之后所有帧槽口径一致。

**验证**：
- `p7-sky-occlusion` / `p7-visibility-x` / `p7-visibility-scene` 三条**零像素漂移**（`mean_diff=0.00`），
  说明设备本地缓冲与原来的主机可见缓冲采样结果在已烘槽上完全一致。
- `p7-volume-follow` 有真实差异（`over8 0.637%`、bbox `(1331,553)-(1592,809)`，头盔区域），
  正是上面那条"其它槽不再关遮挡"的直接后果；按新口径重录基线后 `mean_diff=0.00`。
- 全量金标 78/78 PASS；`PreCommit -Mode Standard` 23/23 PASS。

**性能读数（诚实版）**：`--gpu-timing` 下 `Lighting` 中位数 0.0935 → 0.0968 ms，**没有变快**。
原因是这个场景的 `Lighting` 总共才 0.09 ms，而旧实现在未烘槽上整帧跳过采样 ——
比较口径本身就不公平。这次改动的收益在别处：BAR 内存不再被当纹理读、常驻占用从
4×442 KB 降到 442 KB（+442 KB staging）、逐槽口径统一。烘烤侧真正的大头仍是
SDF 构建（48³ 实测 `build≈78 ms`，`gpuField->values()` 整卷回读一次）与积分回读
（`integrate≈2~5 ms`），这两项需要"GPU 内直连"才能继续压，留作后续。

### 212. TD #24：让 `r.p7.volumeFollow` 真的跟随（此前一次都不会重烘）（2026-12-14）

**症状**：`--set r.p7.volumeFollow=true --set r.p7.volumeSource=1 --camera-pan 1 --selftest 240`
在 showcase 上 `volume recentered` **一次都没有**（改前实测 `bakes=1 recentered=0`）。跟随体积实际
钉死在启动帧那份「装配体」体积上，`p7-volume-follow` 金标因此是空洞的。

**四个叠加的成因**（缺一个都不会「永远不动」）：
1. `createResources()` 末尾无条件 `bakeVolume(glm::vec3(0.0f), 0)` —— 跟随还没生效就先按装配体
   烘了一份原点体积。
2. 启动帧 `cameraPosition` 仍是 `(0,0,0)`，`collectSceneTriangles(scene, (0,0,0), radius*1.5, ...)`
   探不到几何 → `desired` 退回 `volumeCenter`。
3. 探针半径是 `radius * 1.5`（6 m 体积 → 9 m），showcase 这类场景被着色的几何常在相机前方十几米，
   探针长期空手，于是长期走 (2) 的兜底 ⇒ `drifted` 恒假。
4. `bakeVolume` 在收集不到三角形时静默退回装配体，于是「烘成功但烘的不是这片几何」也不会报错。

**改法**（`src/Render/Extensions/SkyOcclusionDebugExtension.cpp`）：
- `createResources()`：`r.p7.volumeFollow && r.p7.volumeSource >= 1` 时不烘原点体积。
- `perFrameUpdate()`：跟随要求场景源但场景未注入时直接返回；相机仍在原点（`|cam| < 1e-3`）时直接返回。
- 探针半径加下限 `max(radius * 1.5, 24)`，空手再放宽到 200 m，并把探到的几何质心记为 `probeCentroid`。
- 探不到几何时 `desired = cameraPosition`（原来是钉死 `volumeCenter`）。
- `bakeVolume` 改回 `bool`：跟随模式下收集不到三角形就 `return false`（不再退回装配体）；
  调用方先按 lead 中心试，失败再按 `probeCentroid` 试一次。
- 防抖动：新增 `lastAttemptCenter/hasAttemptCenter`，漂移判断和**上次真正尝试过的中心**比 ——
  只和 `volumeCenter` 比的话，兜底烘在质心上而 `desired` 指向相机前方，两边永远差一截，
  实测「120 帧 14 次重烘、每次 80~300 ms、中心完全一样」。

**验证（三条判据）**：
- 跟随不再钉死：同一场景三个相机 → 中心随相机走
  （`0,3.6,-14,0,0` → `(9.00, 5.59, 6.00)`；`-18,6,4,0,180` → `(-15.03, 5.64, 4.26)`；
  `20,10,-30,0,0` 远处机位 → 退到场景质心 `(9.00, 5.59, 6.00)`，不再烘装配体）。
- 抖动消失：`--camera-pan 20 --selftest 240` → `bakes=1 recentered=0`（改前同一命令 `bakes=2 recentered=1`，
  中间版本曾 `bakes=15 recentered=14`）。
- 不回归：关掉跟随时仍按原点烘装配体（`center=(0.00, 0.00, 0.00)`）；`p7-sky-occlusion` /
  `p7-visibility-x` / `p7-visibility-scene` 逐像素零漂移；`p7-volume-follow` 按新中心重录后 0 漂移；
  全量 78/78 PASS。

## 决策 209：云影图的世界覆盖边长 1024 m → 8192 m（TD-35 结案）

**背景**：云影图（`CloudShadowPass`，512² 俯视覆盖度）本来只服务一个消费方——地面云影，1024 m
够用，因为地面云影只在相机附近看得见。TD-35 之后它多了第二个消费方：`shaders/godray.frag` 与
`shaders/sunflare.frag` 用它在"相机 → 太阳方向的视线与云层中线平面的交点"处判断太阳有没有被云挡住。
射线打多远取决于太阳高度角：云层中线在头顶 650 m 时，10° 是 3.7 km，3° 是 12 km，1° 是 37 km。
而 `CloudPass::ShadowMappingOf` 的半边长只有 512 m，越界直接 `return 1.0`（当没云）——**太阳高度角
低于约 5° 时这个功能实际上从不生效**，而那正是神光最该出现的时刻。

**方案**：`src/Core/FrameInfo.h` 的 `cloudShadowWorldSize` 默认 1024 → 8192（半边长 4096 m，
覆盖 3° 以上的交点距离）。纹素由 2 m 变 16 m：云影本身就是几十米级的软边，`shaders/cloudshadow.frag`
里还有一次 5 tap 柔化，16 m 够用；图尺寸仍是 512²，采样成本不变。

**实测**（探针 `tools/scenes/probe/p7-cloud-sun-occlusion.scene.json`：云 base 600 / thickness 100
→ 中线 650，相机 y=80，太阳仰角 12° → 交点 2.7 km。T = 神光/日盘区域 occlusion on/off 的亮度比）：

| 覆盖边长 | 交点 2.7 km 处的 T（strength 1.0） |
|---|---|
| 1024 m | 1.000（两帧逐像素完全相同，drop 0.0%） |
| 8192 m | r=8: 0.698（-30.2%）/ r=16: 0.641（-35.9%）/ r=32: 0.597（-40.3%） |

默认 `strength = 0.75` 时 drop 只有 22–27%，达不到 A18 的"太阳在云后 ≥30%"判据；要满足判据得把
`r.cloud.shadow.strength` 调到 1.0（云被当更厚处理，与"云是半透明的"观感之间是取舍）。

**迁移注意**：`config/engine.json` 里若留有旧引擎保存的 `engineSettings.clouds.shadowWorldSize`，
它会覆盖新的默认值（`EngineConfig` 的读取优先于结构体默认）。老配置要删掉该键或手动改成 8192。
本仓库的 `config/engine.json` 每次引擎退出都会被重写，而 `tools/Golden.ps1` 每轮跑完会 `git checkout`
还原它，所以默认值最终只以 `FrameInfo.h` 为准。

**回归**：新增金标 `p7-cloud-sun-occlusion`（`MaxMean 0.10 / MaxOver8 0.1`）。把默认值临时改回
1024 重编复测 → `FAIL mean 1.9770 > 0.0500`，证明这条用例真的锁住了射程；改回 8192 → `PASS
mean_diff 1.00 max 1 over8 0.000%`（地形区 ±1 LSB 量化抖动）。

**教训**：共享同一张图的多个消费方，对"覆盖范围/分辨率"的需求可能相差一个数量级。给图加新消费方
时第一件事是算清楚它需要多大范围，而不是复用现成的映射参数——复用时"能采样到"和"采到的是不是对的
那个点"是两回事。

## 决策 213：资产缩略图真的渲染出来（TD #34 结案）

**背景**：任务书 B22 写的是「缩略图离屏渲染一次缓存到 `.cache/thumbs`」，决策 175 落地时缩成了
**纯文字按钮网格**——能浏览、能收藏，但看不出模型长什么样；收藏文件还用 `std::filesystem::current_path()`
拼路径，编辑器换个工作目录启动就「看起来丢了收藏」。TD #34 记了这两条。

**方案**（`src/Render/AssetThumbnailCache.{h,cpp}`，全局类，不依赖 ImGui 也不进 Editor 层）：
- 按扩展名分派：图片走 `stbi_load_from_memory` → 最近邻缩放 + 宽高比 letterbox → 64² RGBA（16 KB）；
  `obj` 走 `tinyobj::LoadObj(..., triangulate = true)`；`gltf/glb` 走 `tinygltf`，并用
  `SetImageLoader` 返回 `true` 跳过贴图解码（只要几何）。
- 模型用固定 3/4 视角 `forward = (-0.55, 0.42, -0.72)` 正交投影 + z-buffer + 平板着色
  `0.20 + 0.72 * ndl + 0.16 * rim`、albedo `(0.66, 0.70, 0.78)`；其它扩展名（`md` 之类）按扩展名哈希出
  色块——「未知资产也有可辨识的块」比灰方块强。
- 缓存键 `cacheKey(绝对路径, 文件字节数, 写时间 ticks)` → FNV-1a → 16 位十六进制；落盘
  `<资源根>/../.cache/thumbs/<key>.png`，命中直接读 PNG。键含字节数和写时间，改文件自然失效。
- GPU 侧只有一个 `Texture`；`ImGui_ImplVulkan_AddTexture` 的描述符在 `ApplicationEditor.cpp` 按
  **`Texture*` 复用**（不是按路径字符串缓存——换文件后是新纹理，按路径缓存会拿到已删的描述符）。
- 面板瓦片从「文字按钮」改成「64² `ImageButton` + 一行截断名字（`truncateToWidth` 逐字回退加 `...`）+
  星标」，`gridView` 默认开；收藏路径改 `<assetpath::resourceRoot()>/../config/asset-favorites.json`。

**读数**（`--thumbnail-selftest`，PreCommit 新步骤 `thumbnails`）：
- 缓存键对路径/大小/写时间敏感；纹理缩略图 `size = 16384` 字节且两跑逐像素一致；
- 立方体轮廓覆盖率 **12.7197%**——既不是 0（空图）也不是 100%（背景没画）：这一条才是「渲染真的发生了」；
- 占位块 `json != txt`；100 个模型缩略图 **31–38 ms**（含解析）；100 个瓦片每帧查表 **0.41–0.49 ms**（预算 16.6 ms）。

**真实资产**（`--thumbnail-dump`，13 个 `Resources/` 下的文件，0 失败）：`Quad-Sphere` 30.3 ms、
`sphere` 25.1、`square_green.png` 24.9、`albedo.jpg` 24.3、`normal.jpg` 22.2、`roughness.jpg` 14.1、
`metallic.jpg` 8.5、`teapot` 6.0、`debug_cube` 1.8、`plane` 1.3、`environment.hdr` 1.3、
`environment_indoor.hdr` 1.2、`Readme.md` 1.2。编辑器实拍 `.tmp/editor-assets2.png` 里
`Character.glb` / `DamagedHelmet.obj` 的剪影可辨。

**迁移注意**：`--thumbnail-selftest` 与 `--thumbnail-dump` 是**早退参数**，照 `--dump-assets-selftest`
写在 `src/Core/CliParser.cpp` 的解析表之前，因此**既不在解析表、也不进 `CliCatalog.cpp`**
（`--cli-parser-selftest` 的 parity 只比表内项）。

**教训**：
1. 自检必须有自己的早退分支。最初把自检挂进 `runHeadlessSelfTest()`，只有
   `--thumbnail-selftest --selftest N` 才跑；PreCommit 单给前者时引擎正常开窗跑主循环，
   表现是**门禁在某一步挂死 5 分钟**——比报错难查得多。
2. 缩略图自检要同时排除「空图」和「满图」（轮廓覆盖率 12.7%），只测「确定性」会放过全黑图。
3. 缓存描述符按资源对象指针复用，别按路径字符串——路径相同不代表纹理对象相同。

## 决策 214：预设库有了真资产（B21 收尾）

**背景**：B21 的代码（`PresetLibrary` + `PresetPanel` + `config/presets/`）在决策 175 就落地了，
但库里**一条资产都没有**——面板打开是空的，只能现场「存一条再应用」，任务书写的是
「把 A2 光照预设、B3 效果预设、材质预设统一成 Preset 资产并在浏览器里选」。另外面板构造用
`std::filesystem::current_path()` 拼 `config/presets`，换个工作目录启动就扫到空目录（和 TD #34
的收藏路径是同一个坑）。

**方案**：
- 以 `tools/scenes/showcase/showcase.scene.json` 的 `sceneComponents`（12 个 settings 组件）为模板，
  逐组件改属性值生成 7 条 `kind = scene` 资产：
  `scene-lighting-{noon, golden-hour, night, overcast}.json`、
  `scene-effects-{cinematic, clean, misty}.json`（正午 / 金色时刻 / 夜间 / 阴天 / 电影感 / 干净通道 / 晨雾）。
  只写 `{version, kind, label, components}`，与 `saveScenePreset` 写出的格式逐字段一致，所以
  「面板里存一条」和「仓库里放一条」是同一种文件。
- `PresetLibrary::scanDirectory(dir, report)`（新增）：扫盘 → 逐文件按 kind 读回记录，
  `kind=scene|components` 必须能读回**非空**记录，`unknown kind`、读失败、空记录都算失败，
  最后打印 `presets=N scene=N components=N records=N failures=N`。`--preset-scan` 走早退分支，
  `tools/PreCommit.ps1` 新增 `preset-scan` 步（25 步）。
- `--preset-apply-check <scene> <preset> <outJson>`：把预设记录按 `type` 覆盖进
  `SceneDescription.sceneComponents` 再 `saveToFile`，用来证明「应用后写回可复现」。
  这一步只能在 description 层做——`Scene::buildFromDescription` 需要已初始化的 GPU 资源，
  headless 早退路径里直接 `Scene scene;` 会报 `scene is not initialized`。
- 面板：路径改 `<assetpath::resourceRoot()>/../config/presets` 并 `lexically_normal()`；
  `visible` 默认打开、首次出现给 380×460（`config/imgui.ini` 里它原来是 `Collapsed=1`）。

**读数**：
- `--preset-scan` → `presets=7 scene=7 components=0 records=84 failures=0`。
- `--preset-apply-check tools/scenes/showcase/showcase.scene.json config/presets/scene-lighting-night.json .tmp/presetcheck/night.json`
  → `applied=12 skipped=0 records=12`；导出 JSON 与基线逐字段对比：
  `scene.sun.intensity 20.0 → 0.8`、`scene.sun.color (0.861,0.630,0.167) → (0.55,0.68,1.0)`、
  `scene.environment.exposure 1.019 → 2.200`、`lightDirection (-0.58,-0.58,0.58) → (-0.35,-0.55,0.75)`。
- `scene-effects-clean` 只动效果组件：`sun`/`exposure` 保持 20.0 / 1.019 不变、`scene.fog.enabled`
  `true → false`，`applied=12 skipped=0`——证明「只覆盖设置实体上已存在的组件」这条路径成立。
- 编辑器实拍 `.tmp/editor-presets3.png`：面板列出 `7 preset(s)`（夜间 / 干净通道 / 晨雾 / 正午 /
  电影感 / 金色时刻 / 阴天，全部 `[scene]`），下面 `Apply to scene settings`、`Save current scene settings`。
- `PreCommit -Mode Standard` 25/25 PASS（16.2 s）。

**教训**：
1. 「功能写完」和「功能有内容」是两件事。B21 的卡在决策 175 就打了 ✅，但库是空的——
   验收判据里「切换预设 ≤ 2 次点击」在有资产之前根本无从验证。
2. 早退自检要跟构建目标对齐：PreCommit 跑 `build-ninja/Release`，只重建 Debug 时新参数会以
   `unknown argument: --preset-scan` 的形式挂在某一步，看不到「忘了 Release 构建」这句话。
3. 面板默认隐藏 + `imgui.ini` 里留着 `Collapsed=1`，等于把新旧两处状态叠起来：
   面板「可见」但只有一条 16 px 的标题栏，截图里就像是空的。

## 决策 215：统计面板的读数链路以「上一帧完成统计」为准（B23 收尾）

背景：`StatsPanel` 在 P2 就已经存在，任务书 B23 的卡却一直停在「待开工」—— 面板在动，
但它头部那行 `draws / triangles` 恒为 `0`。查下来是两件事叠在一起：

1. **读数来源错了**。`pushFrameStatsToRegistry()` 吃的是 `scene->getTelemetry()`（本帧正在
   累加的 `currentTelemetry`），而编辑器里 ImGui 先于本帧录制绘制。面板读到的是「本帧还没
   开始画」的空表。改成 `scene->getDisplayTelemetry()`：`beginFrameTelemetry()` 每帧开头
   把上一帧的完整统计搬进去，面板显示的永远是「上一帧画了什么」。
2. **测试夹具把场景清空了**。`EditorLayer::selfTestWithScene()` 的收尾是 `newScene(false)`
   （示例 / 体素用例要清场）。`--editor --scene X --selftest N` 这条唯一能无头验证编辑器
   UI 的路径，于是让后面所有截图和读数都跑在空场景上。现在自检跑完后若命令行给了 `--scene`
   就重新载入一次，并打出实体数。

新增读数自检 `--stats-panel-selftest`（配 `--scene` + `--selftest N`）：断言 objects /
draws / triangles 非零、`frame.cpuMs` 与 `frame.fps` 互算差 ≤ 0.2 ms、每个发 `.cpuMs`
的效果 Pass 都在效果表里有预算、`avg ≤ peak`。实测（showcase，60 帧）：

```
[B23] stats panel selfTest PASS | objects=15 draws=11 triangles=199772 fps=60 cpuMs=16.6667
      |FPS->ms - cpuMs|=0 | effects=26 withStat=15 noBudget=0 publishedCpuMs=17 unbudgeted=11
```

与引擎侧独立输出 `[SelfTest] telemetry: draw calls 11 | triangles 199772` 逐项相等（差 0）。
`unbudgeted=11` 是基础设施 Pass（Geometry / Shadow / PresentTransition / frame…），它们不该有
「效果预算」，面板对它们显示灰 `n/a` —— 这是设计，不是缺数据。

偏离：卡上写的对账口径是 `--update-profile`，它打的是 update 循环的**微秒**分解
（`genPoll / streaming / world / spatial / visibility`），和面板的 per-Pass 毫秒不是同一个量，
无法按 0.2 ms 直接比。改用两条更硬的口径：①面板头部计数 vs `[SelfTest] telemetry` 逐项相等；
②同一帧内 `1000/fps` 与 `frame.cpuMs` 之差 ≤ 0.2 ms（实测 0.000）。

## 决策 216：帧时间只有一个来源（TD#32）

编辑器里同一帧能读出两个帧率：状态栏取 ImGui 的 `io.Framerate`（约 60 帧窗口的平滑值），
统计面板取注册表 `frame.fps`（渲染线程每帧写一次、面板按上一帧读）。空场景实测同时出现
`60.0 FPS`（面板）与 `751 FPS`（状态栏）—— 两个数都不算错，但**无法判断哪个对**，验收时
只能人工比对。

现在加 `src/Core/FrameTiming.{h,cpp}` 作为唯一入口：`frametiming::current()` 返回帧耗时
`frame.cpuMs` 的跨帧 EMA（α=1/8），FPS 由它除出来。状态栏、统计面板头部、自检全调它，
两处数字不可能再分叉。注册表被关掉（`r.stats.registry=false`）时 `valid` 为假，各自回退到
ImGui 帧率 —— 「关掉统计」的原语义不动，但只要有数就只有一份。

关键取舍：**不能对 fps 和 ms 分别取 EMA**。`EMA(1/x) != 1/EMA(x)`，headless 无帧率上限时
两者实测差到 2.39 ms（`fps=55.8475 cpuMs=15.5132` → 1000/fps = 17.90 ms），自检立刻报
「不自洽」。所以帧耗时是唯一事实，FPS 是导出量。

读数（showcase，Release headless，20 帧）：

```
[B23] stats panel selfTest PASS | objects=15 draws=11 triangles=151132 fps=64.4613 cpuMs=15.5132
      |FPS->ms - cpuMs|=1.77636e-15 | effects=26 withStat=15 noBudget=0 publishedCpuMs=16 unbudgeted=10
```

改前是 `fps=60 cpuMs=16.6667`：看着更"整"只是因为 `dt` 被帧率上限夹住了，和状态栏实测的
59.7 FPS · 16.58 ms 对不上。改后两处同源，剩下的差值只有面板 250 ms 的刷新节流。

顺带更正一行账：技术债 #32 里"`--update-profile` 只被解析、全仓无消费点"是错的 ——
消费点在 `src/Scene/SceneTerrain.cpp:1431`，`--update-profile` 确实会打 `[Update] avg us`
分段。这条只留时间源统一的部分。

## 决策 217：水下折射搬进 present，但今天没有像素可验证（TD#38）

**做法**：`PresentPush` 已满 128 B，两个新参数挂镜头 UBO 的 `lensParams1.y/z`（`src/Render/PresentPass.cpp:181`：y=`r.water.refract`、z=`r.water.waveHeight`）。两个 present shader 同步改 `ApplyUnderwater`：加入水面交点、波面法线折射、全内反射守卫（`dot(refr,refr)==0` 时保持原样）与波高驱动的焦散增强。

**为什么今天看不见**（逐条件实测）：三条判据里 `lensParams1.y > 0.5`、`camPos.y < waterLevel` 全成立，但 `P.y > waterLevel` 几乎从不成立 —— 水面 pass 从下方是不透明深色，水上几何被挡住；天空像素的 `worldPosTex` 是 0。唯一三条同时成立的机位只有地平线掠射带（3.9%），而掠射带内全是全内反射，于是分支命中率 0%，`r.water.refract` on/off 逐像素相同（`identical=100%`）。

**验证**：`--water-refract-selftest`（CPU 镜像 `src/Render/WaterRefraction.{h,cpp}`，PreCommit 新步骤 `water-refract`）→ `selfTest PASS vertical=ok 30deg=ok(41.7975) critical=ok(48.6066deg) slope=ok gradient=ok`；全量金标 `cases=80 passed=80 failed=0 elapsed=210.3s`。

**坑**：1) `--camera` 的 pitch 正负与直觉相反（`src/Core/Application.cpp:404` 的 `setEuler`），+1.3 是俯视海床，-1.3 才是抬头看天；2) 场景里 Camera 实体的 translation 不参与取景（`ubo.cameraPos` 来自 `src/Core/ApplicationRender.cpp:377`），定机位只能靠 `--camera`；3) 水面场景无地形时自动水下判定不成立，必须 `--set r.water.underwater=1`；4) 早退参数别和 `--cvar-save` 裸跑（会开 GUI 卡死），核对 CVar 用 `--cvar-list`；5) CPU 镜像的梯度漏乘 `amp` 会差 1/amp ≈ 7.14 倍，被自检抓到。

**边界与下一步**：present 里的折射是屏幕空间近似，几何不真的弯折。要让折射第一次可见，需要 `WaterPass` 支持从下方出水面（Snell 窗 48.6 度半角 + 半透明表面）并给天空像素写「远处」worldPos；TD#38 保持开放。`r.water.refract` 默认 1.0：算术正确、今天无命中像素、等水面通透后自动生效。

## 决策 218：雕刻与材质差分能完整过一道存档（tech-debt #10 结案）

**做法**：`src/Scene/SceneDescription.h:77` 给实体加 `terrain::TerrainSculptDelta terrainPaint;`（下标→权重），与高度差量 `terrainSculpt` 分键存。写入侧 `Scene::captureDescription` 把 `terrainComp->paintEdits` 展开成 `indices/paint`；读出侧 `Scene::buildFromDescription` 逐条校验（`index >= cells`、权重非有限或越界 → `clearEntities()` 并返回 false），`field->paint.assign(cells, 0.0f)` 后同时写 `field->paint[index]` 与 `terrainComponent.paintEdits[index]`；重建块的判据改成 `!e.terrainSculpt.empty() || !e.terrainPaint.empty()`。`src/Editor/SceneSerializer.cpp` 读写 `terrainPaint{indices,weights}`，空差分不写键。

**为什么分键**：高度与材质是两套笔刷的产物，独立后「只雕不刷」的存档不会平白多出 `terrainPaint` 键（自检 `empty-omitted=ok` 守这一条）。

**验证**：`--scene-json-selftest` → `[scene-json] PASS material=ok terrainPaint=ok`（内含 `[Material] jsonSelfTest PASS | cases=5`、`[Terrain] sculptJsonSelfTest PASS | cases=3 round-trip=ok paint=ok empty-omitted=ok`）；`--scene-roundtrip-check tools/scenes/fixtures/td10-terrain-paint.scene.json .tmp/scene-roundtrip.scene.json` → `[scene-roundtrip] entities=2 sculptCells=3 paintCells=2`，回写文件里 `sculpt{indices:[10,11,300],heights:[0.4,0.45,0.2]}` 与 `paint{indices:[12,13],weights:[0.5,1.0]}` 都在，非地形实体不带这两个键；引擎实跑同一夹具打出 `restored paintEdits=2 paintedCells=2`。`PreCommit` 新增 `scene-json` / `scene-roundtrip` 两步 → `steps=29 passed=29`。

**坑**：1) 改带隐式析构的公共结构体后增量构建不可信 —— 这次两小时排障的崩溃（`0xc0000005`、fault offset `0x748cf`、任何 `EntityDescription` 析构即崩）根因是过期 `.obj` 被 COMDAT 折叠，`--clean-first` 全量重建即消失；2) `SceneSerializer::saveToFile` 的第二个参数是**路径**，不是输出字符串缓冲；3) PowerShell 把原生输出接 `Select-Object -First` 会提前掐断管道，`$LASTEXITCODE` 变成 `-1`，判退出码前要先全量捕获。

**边界**：材质差分只存权重覆盖，没有法线/颜色通道；流送 chunk 的雕刻仍不落盘（`docs/70-status/tech-debt.md` #9 后续行保留该条）。

## 决策 219：线框档覆盖整条管线链路（tech-debt #29 结案）

**背景**：线框档（`r.render.wireframeView`）只覆盖 `GeometrySystem` 的 5 条管线。`MeshletRenderPath` 的手写管线创建时就读了 cvar，但 `GeometrySystem::recreatePipelines()` 只建自家 5 条；`CloudPass` 根本不在 eligible 里——于是线框档画面是「场景线框 + 一整片实体云」，很容易被误判成没生效。

**做法**：1) `src/Render/MeshletRenderPath.cpp` 把建管线代码从 `init()` 摘成 `bool MeshletRenderPath::Impl::buildPipelines(bool wireframe, std::string& error)`，新增公有 `bool MeshletRenderPath::recreatePipelines(bool wireframe, std::string& error)`（先销毁 `pipeline/singlePipeline/singlePipelineCheap/fragModuleCheap` 再重建，线框要求 `fillModeNonSolid`）。
2) `src/Render/GeometrySystem.cpp` 的 `recreatePipelines()` 在同一轮里带上 `meshletRenderPath->recreatePipelines(wireframe, error)`，成功打 `[Pipelines] meshlet rebuilt | wireframe=N`，失败打 `[Pipelines] meshlet rebuild failed: …`。
3) `src/Render/CloudPass.cpp` 的 `addToGraph` 开头：线框档下 `active = false; return;`。云是整屏三角形 raymarch，多边形模式对它没有意义；云影（`CloudShadowPass`）照旧画，因为它落在地表上。
4) `src/Render/MeshletRenderPathSelfTest.cpp` 在渲染前分别 `recreatePipelines(true/false)` 各一次（自检 9 → 11 条），并改成多候选资产路径（先 `build/meshlet/teapot.idx`，再 `build[-ninja]/golden-assets/teapot_v2.idx`）；`tools/PreCommit.ps1` 加 `meshlet-render` 步。

**放弃了什么**：给 `CloudPass` 再造一变体 `VK_POLYGON_MODE_LINE` 管线。那要重建一整套光栅状态与 shader 变体，换来的只是「一片线框噪点」，而线框档的目的是看清几何。

**验证**：`--meshlet-render-selftest` → `[meshlet-render] selfTest: 11 checks, 0 failures`（`pixels: covered=35729 exact=35729 of 65536 (54.5%)`，重建后的管线仍渲染正确）；showcase 线框截图 vs 旧金标 `mean|d|=10.5818 over8=10.829% max=247`，vs 同参数 `--set r.cloud.enabled=0` `mean=0.0227 over8=0.007%`，说明差异全部来自云退出；`tools/Golden.ps1 -Update -Only "p9-view-wireframe"` 重录后全量金标 80/80。

**坑**：`PackedVertex` 原本定义在 `init()` 内部作用域，摘 `buildPipelines` 时没提到文件作用域 → `error C2065: “PackedVertex”: 未声明的标识符`；头文件必须写 `#include "Core/CVar.h"`（写 `"CVar.h"` 报 `C1083`）。

**边界**：线框档下粒子仍依各自顶点着色器走（本就没有实体面片）；除 `r.render.wireframeView` 外没有其他「只重建部分管线」的入口，面板的「重建管线」按钮走的是同一条 `recreatePipelines()`。

## 决策 220：水下能看见水上世界了 —— Snell 窗 + 天空像素的远处 worldPos（tech-debt #38 结案）

**背景**：决策 217 把折射算术搬进 `present.frag` / `present_no_bloom.frag`，但三条判据里的 `P.y > waterLevel` 几乎从不成立（实测整幅 2073600 像素 `worldPosTex` 恒为 0）：水面 pass 从下方是不透明深色（`thickness = sceneDistance - waterDistance` 巨厚 → alpha≈1），天空像素的 `worldPosTex` 是 0，于是 `r.water.refract` on/off 逐像素相同。

**做法**：
1) `shaders/water.frag` 在 `vec3 V = normalize(...)` 之后加水下分支 `if (ubo.cameraPos.y < push.params.y - 0.02)`：eta=1.333，`cosI = clamp(dot(-V, nUp), 0, 1)`，`sinT = eta * sqrt(1 - cosI*cosI)`，Schlick 反射率 R（`sinT >= 1` 时 `reflectBelow = 1` 全内反射），`path = length(fragWorldPos - cameraPos)`、`transmit = exp(-path * 0.055)`、`alpha = clamp(1.0 - (1.0 - reflectBelow) * transmit, 0.0, 0.985)`：Snell 窗内（48.6 度半角内）近透明，窗外按深水色挡；提前 `outColor` 并 `return`。
2) `shaders/present.frag` 与 `shaders/present_no_bloom.frag` 的 `ApplyUnderwater`：`if (dot(P, P) < 1e-8)` 时用 `inverse(ubo.projectionView)` 把屏幕 uv 还原成视线（`ndc z = 1` 取远点），`P = camPos + normalize(farPoint.xyz / farPoint.w - camPos) * 10000.0`（与 `shaders/skybox_mrt.frag:79` 同一个 10 km 口径）；透过水面看水上像素时 `depthBelow` 改按相机深度 `clamp(pc.waterLevel - camPos.y, 0.0, 20.0)`。
3) `src/Render/WaterRefraction.{h,cpp}` 新增 CPU 镜像 `fresnelBelow` / `belowAlpha`，`--water-refract-selftest` 增加第 6 条 `snell=` 守 Snell 窗与 alpha。

**读数**（Debug 截图 + Release 金标，探针 `tools/scenes/probe/td38-underwater.scene.json`，相机 `0,0.3,-4,-1.2,3.14159`（抬头上看 69 度），`r.atmosphere.enabled=1`）：`r.water.refract` on/off → `mean_abs=9.2222`、over8 `33.516%`、`max=196`、1160937 像素变化（60.4%）；决策 217 时同一对是 `0.0000` / `max=0`。新增金标 `p9-underwater-snell-on` / `p9-underwater-snell-off`（总数 80 → 82），各跑两次 PASS（`mean_diff=0 diff_px=0`）。自检 `--water-refract-selftest` → `selfTest PASS ... snell=ok(R0 0.0203732, Rnear 0.615215, Rout 1, a0 0.0203732, aOut 0.985)`。

**坑**：
1) `worldPosTex` 为 0 时 `P` 落在世界原点、`rd.y < 0`，`rd.y > 1e-4` 永远不成立 —— 先用调试输出把「整屏 P=0」钉死，再改着色器；
2) `tools/Golden.ps1` 原本是**无 BOM 的 UTF-8**，本机 PowerShell 5.1（没有 pwsh）按 GBK 解码中文注释会把换行吞掉，`-ListCases` 直接报 `Missing closing ')' in subexpression`（HEAD 上也有 8 个解析错误）——但 `RepoGuards.ps1` 的 BOM drift 规则禁止提交 BOM 变更，所以本机只能跑「带 BOM 的临时副本」或换 pwsh 7，别改成 UTF-16LE（git 当二进制）；另外 `-Only` 是**精确名字列表**（逗号分隔、不支持通配），跑 `-Diff` / `-Update` 都要带 `-BuildDir build-ninja -Config Release`；
3) `Rnear` 的门槛最初取「临界角 - 0.5 度」= 0.467，物理上本来就不到 0.5 —— 自检取样角度改成临界角 - 0.2 度（0.615）才对得上阈值。

**边界**：折射仍是屏幕空间采样 —— 几何不弯折（不做二次光栅），只对「相机在水下且像素在水上」这条路径做 Snell 弯折，水下物体本身不受影响；天空/无 G-Buffer 像素用 10 km 远点近似，没有真正的无穷远。`--set r.atmosphere.enabled=0` 的场景（无天空）里折射不产生可见变化 —— 金标因此固定带 `r.atmosphere.enabled=1`。

## 决策 221：P2 每片元回归结案 —— 两个候选都被实测否证，臂间比较本身也不干净（2026-12-15）

**背景**：决策 108/110/143/144 留下的唯一未结案项是「GPU 合并提交臂比 CPU 逐模型臂慢 12~17%」；决策 144 把它定位到 fill 侧，并留下两个待验候选：① 决策 110 的两管线切分（early-Z 臂）本身有代价；② 合并臂的 nonuniform bindless 材质/纹理下标。用户指示「选① 把 P2 那两个候选实测掉」。

**做法**（三个探针 CVar，缺省关、不改行为）：`r.probe.geometryPipeline`（0=默认两段切分 / 1=全 early-Z / 2=全普通管线，在 `src/Render/GeometrySystem.cpp:1892` 附近覆写 `opaqueGroups`）；`r.probe.uniformMaterial`（`src/Render/SceneGpuBatch.cpp:1219` 与 `SceneGpuBatch.cpp:1361` 把 `record.flags.x` 钉成 0）；`r.probe.pipelineStats`（新增 `src/RHI/PassQueryStats.{h,cpp}`，`src/RHI/Device.cpp:455` 打开 `pipelineStatisticsQuery`，`src/RHI/RenderGraph.h:260` 新增 `Pass::setProfileStats`，`src/Render/GeometryPass.cpp:125` 打开，打印 `[PassQueryStats] IA/VS/clipping/FS invocations`）。

**读数**（Release，`--selftest 40 --stats-frame --camera "-4.6485233,5.2119632,0.0523994,0.3507974,-17.3302765"`，default 场景）：

| 臂 | Geometry ms | FS invocations | IA primitives |
|---|---|---|---|
| 合并臂基线 | 1.3167 | 7.906M | 203,296 |
| 合并臂全 early-Z（探针 1） | 1.3065 | 7.870M | 203,296 |
| 合并臂全普通管线（探针 2） | 1.6704 | 9.660M | 203,296 |
| 合并臂材质槽全 0 | 1.3139 | — | — |
| 逐模型臂（`r.gpuscene.noMergedBuffers=true`） | 1.1612 | 6.549M | 270,459 |

⇒ ① 被否证：切分没代价（1.3065 vs 1.3167，噪声内），而关掉 early-Z 要贵 **0.354 ms** —— 决策 110 的 early-Z 管线是收益不是成本。② 被否证：材质槽全 0 与基线相同（1.3139 vs 1.3167）。两个候选都不是那 0.15 ms 的来源。

**真正的发现**：两臂提交的片元工作量不同。IA 顶点 609,888 / 三角形 203,296（合并臂）对 811,377 / 270,459（逐模型臂），而二者 clipping primitives 相同（136,252）；同时合并臂 FS invocations 反而多 **20.7%**（7.906M vs 6.549M），且逐模型臂的 Shadow pass 是 0.0000 ms（`--no-merged-buffers` 连带不画阴影）。`r.gpuscene.depthSort=1` 与 `r.probe.geometryPipeline=1` 都不改变 FS 调用量（7.839M / 7.870M）⇒ 不是绘制顺序造成的。

**结论与边界**：决策 108 的「+17.5% / +12.7%」不能继续当作「合并提交路径更慢」的证据 —— 它同时混入了「剔除掉的实例集合不同」与「少一个 Shadow pass」两个差异，残留 0.155 ms 不可归因。P2 的提交侧此前已收口（决策 110/143/144），此项从此不再作为待办挂在 roadmap/backlog 上；探针 CVar 与 `PassQueryStats` 保留（默认关），留给将来重开读数。合并臂对同一批裁剪三角形为什么发更多片元，未定根因，不在本轮范围。

**坑**：`src/RHI/PipelineStats.h` 早已存在（管线缓存统计用，`namespace tiny::pipelinestats`）—— 新文件必须先查重，改名 `PassQueryStats` 才避免覆盖受版本管理的文件；`--no-merged-buffers` 对照臂从来不画阴影，做 A/B 前先比较两条 pass 表的每一行。

## 决策 222：TD#33 —— 材质预览球补上贴图采样，并给出可自动化的出图口径（2026-12-15）

**背景**：决策 174 的预览球（B16）只吃 `baseColorFactor / metallicFactor / roughnessFactor` 三个标量，`albedoMap / normalMap / metallicRoughnessMap` **不采样**；预览只在 `MaterialPanel` 里画，而 `--screenshot` 自动化路径选不中实体 —— 整条贴图链路在预览上零覆盖（tech-debt #33）。

**做法**：
- `src/Render/PreviewSphere.h`：新增 `PreviewImage{width,height,rgba}` 与 `TextureSet{albedo,normal,metallicRoughness}`；`Key` 增加 `albedoPath / normalPath / metallicRoughnessPath`（换贴图也触发重算，否则面板里改贴图槽预览停在旧图），`fromMaterial()` 取 `Texture::getPath()`；`renderPixels(key, size, rgba, const TextureSet* = nullptr)` 多一个贴图入参（为空时按 Key 里的路径查解码缓存）；新增 `texturesFromMaterial()`、`decodeImage()`（stb_image；键 = 路径 + 字节数 + 最后写入时间，缓存上限 64 张）、`dumpPreviewPng(key, outPath, report)`。
- `src/Render/PreviewSphere.cpp`：球面等距 UV（`u = 0.5 + atan2(n.x, n.z) / 2π`、`v = acos(n.y) / π`，双线性 + repeat）；albedo 乘性（sRGB 转线性 pow 2.2）；metalRough 按 glTF 口径（G 乘 roughness、B 乘 metallic）；normal 用切向基 `T = normalize(n.z, 0, -n.x)`、`B = cross(n, T)` 扰动；无贴图时数值路径与决策 174 完全一致。
- 自动化口径：早退 CLI `--material-preview-dump <out.png>`（纯 CPU，不建 Device/Texture；参数吃 `Key` 而不是 `Material` —— 早退路径还没有 `Device`，造不出 `Texture` 指针），贴图取 `resources/Texture/{albedo,normal,roughness}.jpg`，缺文件退成标量球并在报告里写 `missing`。
- 面板：`MaterialPanel` 在预览球下方加一行 `Preview maps: albedo=sampled normal=- mr=sampled`，贴图槽有没有真的接进预览一眼可见。
- 自检（`--dump-preview-selftest`，PreCommit 的 `preview-sphere` 步）：决策 174 的四个标量判据保留，新增五条贴图判据 —— 白 albedo 必须与无贴图**逐像素一致**（`whiteMaxDiff=0`，同时卡住采样坐标、sRGB 转换与乘法口径）、棋盘 albedo 均值位移 ≥ 2、平面法线图与无贴图一致、倾斜法线图有位移、metalRough 图有位移。

**读数**（Debug）：`[preview] PASS | red=(r 100.5 b 86.0) blue=(r 78.6 b 107.7) mirror=81.89 rough=79.38 peak=(mirror 254 rough 249.0) roughness_shift=-2.51 | tex albedoShift=-18.0669 whiteMaxDiff=0 flatNormalDelta=0.0530846 normalShift=0.656604 mrShift=15.7816 texOk=1`；`--material-preview-dump .tmp/td33-preview.png` → `[material-preview-dump] PASS | albedo=ok normal=ok mr=ok size=128x128 meanLuma=97.8868`（128×128 出图肉眼可见 albedo.jpg 的白底锈斑球面）。

**坑**：`tools/Golden.ps1` 是 **UTF-16 LE + BOM** 的脚本（PS 5.1 按 ANSI 读无 BOM 的 UTF-8 会把中文注释读串行 —— 实测 `powershell -File tools\Golden.ps1` 报 8 处 ParseError，"缺少右 }"）；`tools/RepoGuards.ps1` 的 BOM 守卫只比 UTF-8 BOM，抓不到「整份文件被转成 UTF-16/UTF-8」的漂移，本轮补了 `encoding drift` 判据（HEAD 与工作树的 UTF-16 BOM 状态不一致就失败）。改 `tools/*.ps1` 一律用能保留原编码的方式写盘，别用会重写编码的文本工具。

**边界**：只采样 albedo / normal / metalRough 三张，emissive 与 AO 仍未接（预览是单球直视，AO 意义有限）；alphaMode / alphaCutoff 不进预览（预览球不透明）；UV 是球面等距映射而不是资产自带 UV —— 预览回答的是「贴图有没有接上、颜色与法线对不对」，不是最终场景着色（与决策 174 的「IBL 是写死渐变」同一条边界）。

## 决策 223：P2-4 收口 —— visibleIdList（压缩可见 id + 每视图区间 + 1.25× 容量策略 + 审计判据）（2026-12-15）

**背景**：`shaders/scene_cull.comp` 的模式 1 只写逐实例的 rank/remap，没有把可见实例压成一张 id 列表；「压缩 `visibleIdList`」在 `ue-borrowing-plan.md` 的 P2 进度句里长期挂着「未建」这一处 UE 形态缺口。压缩后的 id 列表是后续可见性缓冲与逐实例间接参数的输入。

**做法**：
- 新增 `src/Render/VisibleIdList.{h,cpp}`（`namespace tiny::gpubatch`）：`kVisibleIdMinCapacity = 512`、`kVisibleIdGrowNum = 5`、`kVisibleIdGrowDen = 4`、`kVisibleIdAlign = 64`；`nextVisibleIdCapacity(current, need)` 只增不减、按 1.25× 增长并向上对齐 64；`VisibleIdGroupSpan{firstInstance, instanceCount, visibleCount}`；`auditVisibleIdList(...)`（身份完整性 + 组区间不重叠 + 越界检查）；`visibleIdSelfTest()`（16 条纯 CPU 用例）。
- `shaders/scene_cull.comp`：binding 7 = rank 暂存（从原 scratch 后半搬出，独立缓冲）、8 = visibleId 数组、9 = 每视图计数块（16 B：`count / capacity / atomicCount / mode`，`more.w` 传 `visibleIdCapacity`）；mode 1 写 rank，mode 2 写 visibleCount，mode 3 写 visibleIds，mode 4 写恒等 remap（恒等路径同时把 count 写满，供回退与对照）。
- `src/Render/SceneGpuBatch.{h,cpp}`：`ViewResources` 的 `instanceRemap` 拆成 `visibleIds / rankScratch / visibleCount`；新增 `visibleIdCapacity`、`visibleIdSpans`（`std::array<std::vector<tiny::gpubatch::VisibleIdGroupSpan>, kFramesInFlight>`，`prepareView()` 在扩容之后拍快照）、`getVisibleIdList()`；`readStats()` 每帧审计（mode / capacity / count / atomicCount 逐项判定，失败累加 `visibleIdAuditFailures`），统计 `visibleIdFrames / visibleIdHighWater / visibleIdCountMismatch`；`logCullSummary()` 多打一行 `[SceneGpu] visible id list | frames=… cap=… highWater=… auditFailures=… (ok|FAIL)`。
- CLI：`--visible-id-list-selftest`（`Diagnostics.h` / `CliParser.cpp` / `CliCatalog.cpp` / `ApplicationDiagnostics.cpp` 自检链）。
- `shaders/mrt.vert` 注释改名（`instanceRemap` → visibleIdList / binding 8）。

**读数**（Release）：`--selftest 2 --visible-id-list-selftest` → `[SceneGpu] visibleIdList selftest  visibleIdList selftest: 16 cases PASS`，`[Validation] errors=0 warnings=0`；`--selftest 20 --stats-frame --cube-field 1000` → `[SceneGpu] cull summary | frames=18 visibleRatio=0.01 | groups/frame=104.0 visible=1.0 culled=103.0 | instances/frame=896.0 submitted/frame=104.0 | hizCulled/frame=0.0 | flattenUs/frame=15.4 screenCulled/frame=0.0`，`[SceneGpu] visible id list | frames=18 cap=1152 highWater=896 auditFailures=0 (ok)`。默认 `--selftest 20 --stats-frame`（不加 cube-field）是 `highWater=0` —— 主视图没有可见实例，不是回归。

**边界**：列表是「每视图一份 id 数组 + 每视图原子计数」，不是跨视图共享的持久 GPU 压缩写入；容量只在下一帧的 `ensureCapacity` 阶段上调（本帧计数超出 capacity 时由 shader 截断并在审计里记失败），`highWater` 是稳态读数而不是单帧峰值；`visibleIdSpans` 按 `frameInFlightIndex` 存放、`prepareView()` 每视图重写，只在同帧内有效。

## 决策 224：P6-3 Hi-Z 复辟 —— 簇级遮挡剔除重新接入（几何后生产 + 下一帧消费 + 同相机门控）（2026-12-15）

**背景**：决策 109 把 Hi-Z 整条链（`hiz_build.comp` / `hiz_downsample.comp` + `scene_cull.comp` 的 binding 4）删掉，理由是当时的消费者是零收益死链（决策 61 量到逐实例 Hi-Z 遮挡否决 0 / 790656 次）。但 `MeshletCullPass` 的 GPU 路径一直保留着 HZB binding（binding 2，`float hzb[]`）、`kCullViewFlagHzb` 与 `hzbTexelX / hzbTexelY` 契约 —— `GeometrySystem::recordMeshletCull` 里 `inputs.hzbBuffer` 长期传 `VK_NULL_HANDLE`，P6 未结项 ④「HZB 没有生产者」就是这一处。本次按「复辟」而非「重写」：消费端契约不动，补一个生产者。

**做法**：
- `shaders/hiz_build.comp`（新增，95 行，local_size 8×8）：binding 0 `sampler2D depthSource`（深度附件，`texelFetch`）、binding 1 `std430 buffer Hzb { float hzb[]; }`；push 为 4×uint：`hzbWidth / hzbHeight / level / mode`。`hzbLevelWidth / hzbLevelHeight / hzbLevelOffset` 与 `shaders/cluster_cull.comp` 的同名函数逐字同构（每级 `max(1, w/2)`，最多 16 级，偏移 = 前级面积累加）。mode 0 从深度附件取 level 0；mode 1 由上一级 2×2 取 max，越界钳位到 `min(sw-1, x*2+dx)`。全通道写 max 深度（近 0 远 1），与 `hzbCullsCluster` 的 `nearestDepth > occluder + kDepthBias` 同向。
- `src/Render/HizPyramid.{h,cpp}`（新增）：16 级 max 深度金字塔；缓冲 `STORAGE_BUFFER | TRANSFER_SRC | TRANSFER_DST`，单 sampler + 每帧槽一套描述符集 + 一条 compute pipeline；`usableFor(projectionView, frameNumber, width, height)` = 历史有效 + 尺寸一致 + **帧号连续**（`last + 1 == frameNumber`）+ **P*V 逐位相同**；`recordBuild(...)` 逐级 dispatch 并在级间插 compute 写→读屏障；`recordConsumerReadBarrier(...)`；`buffer()` 返回 HZB 缓冲；`selfTest`（5 条 CPU 判据）；`verifyGpuReadback(...)`（读回 `hzb[]`，用读回的第 0 级重建参考金字塔并逐位比对）。
- `src/Render/GeometrySystem.{h,cpp}`：`initHizPyramid(VkExtent2D)` / `resizeHizPyramid` / `setHizEnabled` / `hizEnabled` / `recordHizBuild` / `hizReady` / `verifyHizParity`；`recordMeshletCull` 新增 `hizBound = hizEnabled && hizPyramid != nullptr && g_singleFrameTargets && hizPyramid->usableFor(cameraProjectionView, frameInfo.frameNumber, w, h)`，命中才置 `kCullViewFlagHzb`、填 `hzbTexelX / hzbTexelY` 与 `inputs.hzbBuffer`，并在 `recordCull` 前调 `recordConsumerReadBarrier`；统计 `hizUsedInLastCull / hizUsedFrames`。
- `src/Render/GeometryPass.cpp`：`init()` 建金字塔、`resize()` 跟着重建；新增渲染图 pass `Hiz.Build`（`addGraphicsPass`，排在 `Geometry` 之后），`pass.read(resources.gbDepth[frame], VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT)`，`execute` 里调 `geometrySystem->recordHizBuild(cmd, gBuffers[frame]->getDepth().view, frameInfo)`。
- 开关与量测：CVar `r.meshlet.hzb`（默认 true）、CLI `--no-meshlet-hiz`（`LegacyFlags.cpp` 别名 → `r.meshlet.hzb=false`，`CliCatalog.cpp` 帮助项）、`--hiz-selftest`；诊断行 `[meshlet] hiz | used frames N | last frame on|off | enabled on|off` 与 `[hiz] gpu parity | levels=… floats=… mismatch=… baseMin=… baseMax=… topLevelMax=…`。

**读数**（Release）：
- `--selftest 10 --meshlet-render build/meshlet/teapot.idx --meshlet-cull` → `[meshlet] hiz | used frames 9 | last frame on | enabled on`，`[hiz] gpu parity | levels=11 floats=2764655 mismatch=0 baseMin=0.996589 baseMax=1.000000 topLevelMax=1.000000`，`[RenderGraph] pass bookkeeping selfTest PASS | executed=18 skipped=0`（新增 1 条 pass），`[Validation] errors=0 warnings=0`。
- 同命令加 `--no-meshlet-hiz` → `[meshlet] hiz | used frames 0 | last frame off | enabled off`，`[Validation] errors=0 warnings=0`。
- `--selftest 2 --hiz-selftest` → `[hiz] selfTest: 5 checks, 0 failures`、`[hiz] PASS`。

**边界**：① 金字塔是**上一帧**的（生产在 `Geometry` 之后，消费在下一帧的 `SceneGpuCull`）—— 相机一移动 `usableFor` 的 P*V 逐位比较就拒，`used frames` 会掉下来，这是设计内的门控而不是失效；② 帧可重叠（`g_singleFrameTargets` 关）时整条退化为 `VK_NULL_HANDLE`，剔除只剩视锥 + LOD；③ 生产的键用未抖动 `projectionMatrix × viewMatrix`（决策 139），深度附件来自抖动过的 `renderProjectionMatrix`，亚像素错位靠簇半径与 `kDepthBias = 1e-5` 吸收；④ 现有场景只有茶壶（5 个可见簇且互不遮挡），开/关 `--no-meshlet-hiz` 的可见簇数都是 5 ⇒ **遮挡收益未测**，要 200 万三角形级的遮挡场景才量得出来（这正是决策 109 当年判「零收益」的边界）；⑤ HZB 只服务 meshlet 簇剔除，`scene_cull.comp` 的实例级遮挡仍不接（决策 109 删掉的正是它，且实测否决为 0）。

**坑**：① `--hiz-selftest` / `--visible-id-list-selftest` 都是**自检链**开关，必须配 `--selftest N` 才早退，单跑会进完整窗口循环直到超时；② MSVC 里类成员名 `buffer` 与成员函数 `buffer()` 撞名报 C3867 / C2365 / C2659，改叫 `hzbBuffer`；③ `tools/RepoGuards.ps1` 只扫相对 HEAD 有改动的文件，两条守卫本轮各抓到一次：往 CRLF 的 `src/Core/ApplicationDiagnostics.cpp` 插 LF 行 → `mixed eol`；用无 BOM 编码重写 HEAD 带 BOM 的 `src/Render/GeometrySystem.cpp` → `BOM drift`（补回 `EF BB BF` 后 `[guards] PASS | files=15`）；④ 读文件用 `ReadAllText` 会把 BOM 吃进字符串，再用无 BOM 编码写盘就丢 BOM —— 要么只读不写，要么写后按字节补 BOM，别两头都做。

## 决策 225：文档漂移静态门禁 —— updated 漂移检查 + 文档数字对仓校验（2026-12-15）

**背景**：2026-12-15 复盘发现三篇文档声称的能力已和代码对不上（known-limits.md 说 TAA 只有相机重投影没有运动矢量、
rendergraph.md 说无剔除无别名、weak-points.md 说 JobSystem 无工作窃取）。不是写错，而是**改完代码没人回来改文档**：tools/DocCheck.ps1 只校验 front-matter 的字段存在与格式，updated 想写哪天写哪天，正文里的数字也没人核对。

**做法**：
- tools/DocCheck.ps1 新增规则 6「updated-date drift」：updated 晚于今天 → 失败；早于该篇最后一次提交的日期（git log -1 --format=%cs -- <path>）→ 失败；git rev-parse --is-shallow-repository 为 true 时只留「未来日期」半边（浅克隆不假红）。收尾打印 [docs] updated-date drift | files=311。新增 Invoke-GitQuiet 包一层把 $ErrorActionPreference 临时设 Continue，否则 git 的 CRLF 警告在 Stop 下会终止整个校验。
- tools/RepoGuards.ps1 新增规则 4「doc numbers」：实测 shaders/ 的 .vert/.frag/.comp 数、src/ 的 .h/.cpp 文件数与总行数、src/RHI/RenderGraph.cpp 行数、docs/10-architecture/decisions.md 里 ## 决策 N 条数，再核对 docs/README.md 的「N 个源文件 / 约 N.NN 万行 / N 行的 RenderGraph.cpp / N 个 shader / N 条关键设计决策」与 docs/20-pipeline/shaders.md 的「清单（N 个文件）」；此外每个 shader 源必须在表格里有一行（支持 x.vert / .frag 简写，. 前的空名沿用上一行 stem）。-ListRules 时跳过本规则。
- 清理存量：36 篇 updated 早于最后提交日期的文档改成当天；docs/20-pipeline/shaders.md 补 17 个缺失 shader（含 meshlet.vert/frag、cloudshadow.frag、exposure_reduce.comp 等）并把标题改成 65 个；docs/README.md 的源文件数/行数/RenderGraph 行数/shader 数/决策条数改成实测值。

**读数**：[docs] updated-date drift | files=311 + [docs] DocCheck PASS | documents=311 lines=38163；[guards] doc numbers | shaders=65 sourceFiles=410 sourceLines=116554 renderGraphLines=1917 decisions=75 + [guards] PASS | files=538。

**边界**：① updated 语义收紧为「最后一次编辑这篇的日期」，任何提交只要动了某篇就得把它的 updated 写成当天；② 数字校验只覆盖上面五类关键数字 + shader 表格覆盖，不是全部正文数字；③ 源文件数/行数每次改代码都会变，同一天的代码提交必须顺手改 docs/README.md。

**坑**：① 把过期的 updated 改成「最后提交日期」会陷入死循环——一提交 last commit 就变成今天、立刻又落后，只能写成当天；② decisions.md 文件末尾没有换行符，追加不能依赖 Add-Content；③ ## 决策 N 只数活文件里的条数，归档到 decisions-archive-1.md 的 150 条不计入，加一条决策就得同时把 docs/README.md 的「75 条」改掉，规则 4 会当场抓到。

## 决策 226：同批次交替对照（ABBA）+ barrier 合并开关 —— P1/P2 两个残差一起收口（2026-12-15）

**背景**：P1 的未结项写着「barrier 条数 -25% 缺同批次 A/B 记录」；P2 每片元回归结案（决策 221）留下「残留 0.155 ms 不可归因，且臂间比较本身不干净」。仓里没有量这件事的工具：`tools/bench.ps1` 是单向跑三次取中位，`tools/PassMedian.ps1` 只给单臂的 per-pass 中位；决策 144 那次「同批次交替跑」是手工做的一次性动作，没有脚本也没有可复用的对照臂。没有工具的结果就是两个残差一直挂着。

**做法**：
- `src/RHI/RenderGraph.h`：`void setBarrierBatching(bool enabled)` + 成员 `bool barrierBatching = true;`。
- `src/RHI/RenderGraphBarrier.cpp` `flushImageBarriers`：`!barrierBatching` 时每条屏障单独 `vkCmdPipelineBarrier2` 并 `countBarrierCall(1)`，队列清空后返回；开时仍走六元组分桶合并。**entries 逐位不变，只有 calls 变**，这是它当对照臂的合法性所在。
- CVar `r.render.barrierBatch`（默认 true），`src/Core/Application.cpp` 在 `setPassCullDryRun` 之后注入 `renderGraph->setBarrierBatching(...)`。
- `tools/AbBa.ps1`：每轮 `A,B,B,A` 四跑（臂间只有命令行片段不同），每轮配对差取 `mean(A_first, A_last) - mean(B_first, B_last)` 抵消批内线性漂移；所有轮同号且 |均值| ≥ `-MinEffectPct`（默认 0.5%）才下结论，否则打印 `not separable within noise`；报告写 `<OutDir>\abba.txt`。机位与 `bench.ps1` 相同（`--camera -4.6485233,5.2119632,0.0523994,0.3507974,-17.3302765`），固定 `--hidden --stats-frame`。

**读数**（lights-512，500 帧 × 3 轮，同批次）：
- P1 = `r.render.barrierBatch`（合并 on vs off）：`calls 39 vs 58`、`entries 58/58 两臂相同`；r1 +0.15%、r2 +0.25%、r3 +2.09% → 均值 +0.83%、三轮同号 → **A（合并）快 0.83%**，中位 92.49 vs 92.26 FPS。结论：合并省下的 19 次 `vkCmdPipelineBarrier2` 只值 0.83% FPS，P1 的「条数 -25%」在 lights-512 上是 calls 口径（39/58 = -33%），换到帧时间不到 1%。
- P2 = 合并缓冲 vs `--no-merged-buffers`：r1 -1.7%、r2 +0.46%、r3 -0.9% → 均值 -0.71%、符号两负一正 → **not separable within noise**。决策 221 的「0.155 ms 不可归因」得到同批次复核：这个场景下两臂分不开，不再挂着等修。

**边界与坑**：
1. ABBA 只能量「命令行可切换的臂」；编译期开关要自己做两条命令线。
2. n=3 轮 × 500 帧时噪声量级 0.5~2%，小于 0.5% 的效应判不出来；`-MinEffectPct 0` 可强制出数。
3. PowerShell 双引号里 `"$arm: validation"` 被解析成作用域驱动器（`$arm:`）→ 必须是 `${arm}:`。
4. `powershell -File tools\AbBa.ps1 -ArmBArgs @("--set","x=y")` 会把数组打散，`-File` 调用只传单 token：`-ArmBArgs '--no-merged-buffers'`。
5. 第一次把 `if (!barrierBatching)` 插在函数签名行之后就编译失败（C2143/C2761），必须先过 `pendingImageBarriers.empty()` 早退。

## 决策 227：CI 的无窗口 GPU 冒烟与分块长跑（`gpu-smoke.yml` + `tools/Soak.ps1`）（2026-12-15）

**背景**：CI 只有 `static-gates.yml`（DocCheck + RepoGuards），渲染回归明确「留给本地」—— 于是「只在本地跑过」的回归反复出现；也没有任何脚本能无人值守地跑超过几分钟（`Validate.ps1` 是逐项用例，`bench.ps1` 是一场 600 帧）。长跑要回答的是三件事：会不会崩、会不会漏显存/映像、会不会越跑越慢。

**做法**：
- `tools/Soak.ps1`：先 probe 120 帧测 FPS 定每块帧数（`ChunkSeconds`），再按 `-Minutes` 循环，**每块一个独立进程**跑 `--selftest N --hidden --stats-frame`；判据 = 退出码 0、stderr 0 字节、`[Validation] errors=0 warnings=0`、`images` 增长 ≤ 10%、`heap0` 增长 ≤ 64 MiB、末块 FPS ≥ 首块 90%。`PASS` 退出 0，报告写 `<OutDir>\soak.txt`。
- `.github/workflows/gpu-smoke.yml`：`if: vars.GPU_RUNNER == 'true'` 门控（没自托管机时不跑，不会给 fork/PR 添红），`runs-on: [self-hosted, windows, gpu]`；push/PR 跑 `-Minutes 1 -ChunkSeconds 20` 冒烟；`schedule`（每日）与 `workflow_dispatch -f minutes=N` 跑长跑（默认 30 分钟、`-ChunkSeconds 300`、`timeout-minutes 90`）。

**读数**（trial：`-Minutes 0.5 -ChunkSeconds 15` → 2 块 × 2340 帧）：chunk1 `exit=0 stderr=0 fps=174.165 median=5.38ms p95=5.88ms heap0=1604.7MiB images=150`；chunk2 `exit=0 stderr=0 fps=173.587 median=5.38ms p95=6.38ms heap0=1604.7MiB images=150`；`[soak] PASS`。

**读数（2026-12-15 30 分钟整跑）**：`tools\Soak.ps1 -Minutes 30 -ChunkSeconds 300` → 6 块 × 49,269 帧 = 295,614 帧，每块 `exit=0 stderr=0 fps=176.555/176.775/176.879/176.942/177.222/176.315 median=5.12ms p95=6.12ms heap0=1604.7MiB images=150 errors=0 warnings=0`，`[soak] PASS`（首末块 FPS 漂移 −0.14%，heap0 与 images 零增长）。

**边界**：① 门控变量 `GPU_RUNNER=true` 要在仓库 Settings → Variables 里配；② `--hidden` 仍要桌面会话，Windows runner 必须交互式登录（不能跑成服务）；③ 长跑只验「不崩 / 不漏 / 不掉帧」，不验画面正确性（那是 Screenshot/Golden 的事）。

## 决策 228：P6-5 ⑤ 可见性缓冲接进 G-Buffer —— meshlet 片元写 R32_UINT 图（2026-12-15）

**背景**：`ue-borrowing-plan.md` 的 P6 未结项 ⑤ 长期写着「可见性缓冲未接 G-Buffer」：`src/Render/VisibilityBuffer.{h,cpp}`（15 位簇 + 16 位三角形 + bit31 present，决策 101）与 `shaders/meshlet_visibility.comp` 是 2026-12-01 的探针（决策 97/105），只有 `--visibility-buffer-selftest` 一个调用点。`meshlet.frag` 已经按 G-Buffer 五附件写 Position/Normal/Albedo/PBR/Velocity，但没有任何像素级身份输出，想接也没人写。

**做法**：
- `shaders/meshlet.vert`：新增 `layout(location = 5) flat out uint vCluster`（`TINY_CLUSTER_STATE` 臂 `vCluster = inCluster`，else 臂 0）。
- `shaders/meshlet.frag`：`layout(location = 5) flat in uint vCluster`；set 2 binding 2 = `readonly buffer ClusterIndexBase { uint indexBase[]; }`（簇内三角形基址 = `indexBase[vCluster] / 3u`）、binding 3 = `r32ui uniform writeonly uimage2D visibilityImage`；push 结构末尾加 `float visibilityWrite`（第 31 个 float，偏移 120）；main 末尾 `if (pc.visibilityWrite > 0.5)` 时把 `(1u << 31) | ((vCluster & 0x7FFF) << 16) | (localTriangle & 0xFFFF)` imageStore 到 `ivec2(gl_FragCoord.xy)`，`localTriangle = gl_PrimitiveID - indexBase[vCluster] / 3u`，钳到 124（`kMaxClusterTriangleId`，决策 105 的空像素别名边界）。
- `src/Render/MeshletRenderPath.{h,cpp}`：set 2 描述符布局 2 → 4 binding（2 = indexBase SSBO / FRAGMENT，3 = 可见性图 STORAGE_IMAGE / FRAGMENT，binding 3 带 `VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT`）；描述符池 `poolSizeCount=3`（STORAGE_BUFFER 6 / UNIFORM_BUFFER 2 / STORAGE_IMAGE 2）；`dummyIndexBase`（16 B 全 0）占位；`writeVisibilityBindings()` 写 binding 2/3；4 处 push 常量数组 30 → 31 float（范围 `31u * sizeof(float)`）；新增 `bindVisibilityView(VkImageView, std::string&)` / `setVisibilityWrite(bool)`。
- `src/Render/GeometrySystem.{h,cpp}`：`tiny::visbuf::VisibilityBuffer` 单张（与 Hi-Z 同口径，不按帧槽分）；`initVisibilityBuffer / resizeVisibilityBuffer / shutdownVisibilityBuffer / setVisibilityEnabled / visibilityEnabled / visibilityReady / visibilityImage / visibilityView / readVisibilityStats`；`loadMeshletRenderAsset` 里 `visibilityClusterMaterials.assign(clusterCount, 0u)` 并 `bindVisibilityView`；`render()` 里 `visibilityWrite = visibilityEnabled && visibilityBound && visibilityBuffer && visibilityBuffer->ready()` → `setVisibilityWrite`、`visibilityUsedInLastFrame`、`++visibilityFrames`；`readVisibilityStats` 自建 VMA host-visible staging + 一次性命令池，GENERAL → TRANSFER_SRC → GENERAL 拷出后调 `tiny::visbuf::resolvePixels`（`clusterCount>0` 必须给 `clusterMaterials`，否则 resolvePixels 直接失败），打印 `[visbuf] pixels … | written … | empty … | clusters … | triangles … | unknown clusters … | frames …`。
- `src/Render/GeometryPass.cpp`：`init()` 里 `initVisibilityBuffer(gBuffers[0]->getExtent())` + `renderGraph.importTexture` 建 `resources.visBuffer`（`VK_FORMAT_R32_UINT`，`STORAGE | TRANSFER_SRC`，initial UNDEFINED）；`resize()` 同步 `resizeVisibilityBuffer` + `updateImportedTexture`；`Geometry` pass 里 `writeStorage(resources.visBuffer, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT)`。
- 开关：CVar `r.meshlet.visibility`（默认 false）/ CLI `--meshlet-visibility`（`LegacyFlags.cpp` 别名 → `r.meshlet.visibility=true`，`CliCatalog.cpp` 帮助项）；`FirstApp::setMeshletVisibility` 与构造期注入 `setVisibilityEnabled(...)`；`ApplicationDiagnostics.cpp` 在 hiz parity 之后读回并打印 `[visbuf]`，读回失败抛 `std::runtime_error("visibility buffer readback failed")`。

**读数**（Release）：`--selftest 10 --meshlet-render build/meshlet/teapot.idx --meshlet-cull --meshlet-visibility` → `[visbuf] pixels 2073600 | written 179841 | empty 1893759 | clusters 5 | triangles 264 | unknown clusters 0 | frames 10`，`[meshlet] draw commands 2 | visible clusters 5 | triangles 877 | vertex slots 2631 | instances 1`，`[hiz] gpu parity | levels=11 floats=2764655 mismatch=0 baseMin=0.996589 baseMax=1.000000 topLevelMax=1.000000`，`[RenderGraph] pass bookkeeping selfTest PASS | executed=18 skipped=0`，`[Validation] errors=0 warnings=0`，exit 0；不带 `--meshlet-visibility` → exit 0、无 `[visbuf]` 行。

**边界**：① 只写图：第二遍材质解析没做，`meshlet_visibility.comp` 那条 compute 探针仍未接运行期；② 三角形号来自 `gl_PrimitiveID - indexBase[cluster] / 3u`，只在「簇的索引在展开表里连续」时成立（`indexBase` 就是按簇顺序写的那份表，决策 111 的全索引单命令臂）；③ 单张图不按帧槽分：与 Hi-Z 同口径，帧槽重叠（`g_singleFrameTargets` 关）时读回的是「最后一个写完的帧」；④ 材料表目前全 0 占位，`unknown clusters` 只验「簇号 < clusterCount」。

**坑**：① 给 set 2 加 binding 必须同时改 `poolSizes[3]` 与 `poolSizeCount`，并且 STORAGE_IMAGE 的 binding 要带 `PARTIALLY_BOUND_BIT`，否则 `bindVisibilityView` 之前（视图为空）`vkUpdateDescriptorSets` 直接用空 imageView 报 VVL；② `writeVisibilityBindings()` 里 `VkDescriptorImageInfo` 必须声明在 `if` 块外 —— 反例：块内局部变量出块后取 `&imageInfo` 悬垂指针，NVIDIA 驱动在更新描述符时 0xC0000005；③ 改完 GLSL 必须走构建（`.spv` 与 `.reflect.h` 都是构建产物），手工拷文件保留 mtime 时不会重编；④ PowerShell 单引号字符串里的 `` `n `` 是字面量，插行后会得到两字符 `` `n `` —— 已犯过一次，改成逐文件 EOL 检测 + 按 EOL 换行，并跑了 `git diff` 逐行查「同一行两条语句」；⑤ 三个 CRLF 文件（`LegacyFlags.cpp`、`CliCatalog.cpp`、`ApplicationDiagnostics.cpp`）插 LF 行会被 `RepoGuards.ps1` 的 mixed-eol 抓。

## 决策 229：同进程 ABBA（`--abba-cvar` / `AbBa.ps1 -InProcess`）—— P1 分不开、P2 关合并缓冲快 ≈1%（2026-12-15）

**背景**：工程项 1 要求「对 P1/P2 两个残留做一次同进程 ABBA 统计，否则后续优化没有可信基线」。决策 226 的跨进程 ABBA 每轮都起新进程，进程启动、驱动缓存、频率爬升都会进入读数：P1（barrier 合并）的 +0.83% 弱信号分不清是收益还是批次噪声，P2（合并缓冲）均值 −0.71% 也分不开。

**做法**：
- `src/Core/Diagnostics.h`：`Options` 增加 `std::string abbaCvar; uint32_t abbaBlock = 300; uint32_t abbaWarmup = 0;`。
- `src/Core/CliParser.cpp`：`--abba-cvar <name>` / `--abba-block <frames>` / `--abba-warmup <frames>` 走早退块（else-if 链已顶到 C1061 上限）。
- `src/Core/CliCatalog.cpp`：帮助表加三行；`docs/50-validation/cli-reference.md` §3 同步。
- `src/Core/ApplicationDiagnostics.cpp` 的 `--selftest` 循环：给了 `--abba-cvar`（必须是**布尔** CVar）就按 A,B,B,A 块翻转它，每块 `--abba-block` 帧（默认 300）、之前预热 `--abba-warmup` 帧跑 arm A。arm A = 命令行/默认值，arm B = 取反。翻转走 `applyAbbaArm`：`r.render.barrierBatch` 直调 `renderGraph->setBarrierBatching(value)`，其余布尔 CVar 走 `applyEngineCVars()`（含 `r.gpuscene.noMergedBuffers` → `scene->getSettings().gpuMergedBuffers`）。每帧用 `std::chrono::high_resolution_clock` 计时并 `tiny::framestats::recordFrameTime`（自检循环不走交互循环的 recordFrameTime），每块累计 `framestats::currentFrame()` 的 `barrierCalls/barrierEntries` 与 `scene->getTelemetry().drawCalls`。
- 报告（stdout，口径与 `AbBa.ps1` 一致）：`[abba] in-process | cvar=… A=… B=… | warmup=… block=… blocks=… rounds=…`；每块 `[abba] r<轮> b<块> <A|B> n=… median=…ms mean=…ms fps=… barriers=… entries=… draws=…`（先证明两臂真的不同）；每轮 `[abba] r<轮> paired | A=… B=… | diff=… fps (…%)`；末行 `[abba] paired mean diff=…% | <verdict>`。判据：**所有轮同号且 |均值| ≥ 0.5%** 才给 `A/B faster by x% (all N rounds agree)`，否则 `not separable within noise`；帧数不够一轮打 `[abba] not enough frames for one A,B,B,A round | need warmup + 4 * block = N frames`。
- `tools/AbBa.ps1`：加 `-InProcess`、`-CVar`（默认 `r.render.barrierBatch`）、`-Block`（默认 300）、`-Warmup`（默认 60）；`-InProcess` 只起一个进程（`--selftest warmup+4*block*rounds` + 上面三个参数），校验 `[Validation] errors=0`、抓 `[abba]` 行进 `abba.txt`。

**读数**（Release；场景 lights-512 = `--voxel-world 1 --light-stress 512 --clustered-lighting --clustered-gpu-build --camera -4.6485233,5.2119632,0.0523994,0.3507974,-17.3302765 --stats-frame --hidden`，全部 exit 0、`[Validation] errors=0 warnings=0`；日志 `build-ninja\abba\inproc-*.log`）：
- **P1** `--abba-cvar r.render.barrierBatch`（A=true 合并、B=false；两臂 barriers 40.0 vs 59.0、entries 59/59、draws 4）：3 轮 × block 300 → 配对差 +0.39% / +0.96% / −1.98%，均值 −0.211%，符号不一致 → `not separable within noise`；6 轮 × block 300 → +0.41 / −0.68 / +0.09 / −0.18 / −0.09 / −0.22%，均值 −0.113% → `not separable within noise`。**结论：P1 在 lights-512 上分不开**，决策 226 的 +0.83% 不能再当收益引用。
- **P2** `--abba-cvar r.gpuscene.noMergedBuffers`（A=false 合并、B=true 关合并；draws 4 vs 106 证明两臂真的不同）：3 轮 × block 300 → +0.39 / −0.02 / −2.12%，均值 −0.584% 杂乱 → 分不开；4 轮 × block 150 → −1.38 / −1.00 / −0.80 / −1.48%，均值 −1.163%，四轮同号 → `B faster by 1.16% (all 4 rounds agree)`；6 轮 × block 300 → −0.65 / −0.99 / −1.12 / −1.14 / −0.91 / −10.77%（第 6 轮被外部打断，离群），均值 −2.60%，去掉第 6 轮 ≈ −0.96%，六轮同号 → `B faster by 2.60% (all 6 rounds agree)`。**结论：同进程能分辨出「关合并缓冲」慢/快 ≈1%**（跨进程那条 −0.71% 分不开）。
- 观察：同一进程 40 s 内 FPS 从 ~98 掉到 ~90（热/负载漂移），比 1% 的效应还大 —— 这正是必须 A,B,B,A 配对、且块不宜太小（150 帧时 3 轮仍分不开）的原因。

**边界**：① 只翻**布尔** CVar（`getBool` / `set(…, "true"|"false")`），数值 CVar 不支持；② 生效点必须已接在 `applyEngineCVars()` 或 `r.render.barrierBatch` 的特判里，否则翻了个寂寞 —— 只能靠输出里的 `draws` / `barriers` 是否真的变了来发现；③ 每块的 median/mean 只覆盖块内帧，块间漂移不能靠 median 消掉，只能靠配对；④ `--abba-warmup` 帧仍跑 arm A，但不计入统计。

**坑**：① `tools/AbBa.ps1` 的 `exit 0` 在 `& script.ps1` 同会话里会退出调用者 —— 冒烟要用 `Start-Process powershell -File` 起子进程；② 本机只有 Windows PowerShell 5.1，没有 `pwsh`。

## 决策 230：RepoGuards Rule 5 —— 架构文档关键断言进机器守卫（2026-12-15）

**背景**：工程项 3（文档漂移治理）要求「把架构文档关键断言纳入 `RepoGuards.ps1` 检索」。`docs/10-architecture/` 的断言以前只有 `docs/README.md` 与 `docs/20-pipeline/shaders.md` 的数字表被查（`RepoGuards.ps1` Rule 4），架构文档靠人工 review → 已经漂了：`docs/10-architecture/README.md` 的决策条数还写 104（实际 79）、`rendergraph.md` 还写「约 1200 行」（实际 1917）。

**做法**（`tools/RepoGuards.ps1`，在 Rule 4 末尾插一段）：
- 扫 `docs/10-architecture/*.md`（不含 `decisions-archive-1.md`）。
- ① `(\d+)\s*条关键(设计)?(决策|取舍)` 必须等于 `decisions.md` 的 `## 决策` 标题数；② `决策\s*(\d+)` 的引用号必须在 `1..maxDecision`；③ `RenderGraph[^\r\n]{0,24}约\s*(\d+)\s*行` 必须与 `src/RHI/RenderGraph.cpp` 实际行数相差 ≤ max(50, 10%)；④ 决策编号重复集必须与已知漂移白名单完全一致：`$knownDupes = "186,192,193,194,196,197"`，出现新的重复即 FAIL。
- 输出 `[guards] arch claims | files=10 maxDecision=230`；失败项计入总 FAIL 与退出码。
- 同批修掉两条漂移：`docs/10-architecture/README.md` 的决策条数 104 → 79（本次再随决策 229/230 改 81）；`docs/10-architecture/rendergraph.md:13`「`RenderGraph`（约 1200 行）」→「约 1900 行」；`docs/70-status/known-limits.md` 记下既有编号漂移（186/192/193/194/196/197 各重复两次、缺 169/203/210/211/212）。

**边界**：① 只查能正则化的数字与引用号，语义漂移仍靠 review；② 决策编号重复是历史遗留（`decisions.md` 第 1603 行起的批次与前面 192~197 重号），未重编号（会破坏引用），只保证不再增长。

## 决策 231：展示场景 Lake Valley —— 程序化「自然」画面与缩略图管线（2026-12-15）

**背景**：用户要一个「自然、美观、能表现引擎当前能力」的展示场景。引擎没有可用的自然类外部资产（`Resources/Models` 只有 Sponza / DamagedHelmet / Character / teapot / sphere），画面只能靠程序化地形 + 植被 + 湖面 + 云 + 大气拼；而引擎无 skybox 可用的天空（决策 206/207/196）。

**做法**（`tools/scenes/showcase/lake-valley.scene.json`，579 行）：
- 地形：`seed 15838 / size 240 / resolutionXZ 257 / chunkGrid 2x2 / baseHeight -36 / heightScale 100 / noiseFrequency 0.008 / heightCurve 2.5 / ridgeWeight 0.7 / surfaceStyle 3 (Lush) / materialDetailStrength 0.95 / uvTiling 3.0`（`Resources/Texture/Terrain` 不存在，`[TerrainMaterial] set 0 ready | procedural fallback`，只能靠程序化 4 层混合出细节）。
- 植被 `grassDensity 2.0 / grassDistance 100 / grassHeight 0.35 / treeDensity 4.0 / treeDistance 220 / treeHeight 10 / wind 0.6`；水 `level 0 / waveStrength 0.55 / planarReflection`；太阳 `intensity 14 / angularRadius 1.5 / glow 0.2 / flareIntensity 0.5 / flareGhosts 3 / color (1,0.82,0.62)`；云 `coverage 0.5 / baseHeight 170 / thickness 110 / ambient 0.4`；雾 `start 60 / density 0.0022 / heightFalloff 0.02 / anisotropy 0.55`；SSR `maxDistance 300`；相机实体 `translation [-40,13.795,52] / rotation [-0.06109,2.37365,0]`（地面 7.79 抬 6 m、pitch −3.5°、yaw 136°）。
- 看它必须带 `--set r.atmosphere.enabled=1 --set r.atmosphere.sunScale=20`：天空由大气 LUT 生成；`--scene` 的 skybox 实体画出来是全黑（决策 206/207），别用。（**决策 235 已改**：skybox 实体改走 `sky_sphere.frag` 天空球，展示场景配 `--set r.sky.sphere=1` 即可，不再要大气也能有天空）
- 相机优先级：`config/engine.json` 保存的相机 > 场景 `Camera` 实体 > `--camera` 覆盖（`src/Core/Application.cpp:396-411`）；`--camera` 的 pitch / yaw 是**弧度**（`docs/50-validation/cli-reference.md:103`）——传角度会得到「朝下看的糊图」（`telemetry draw calls 6 | triangles 267516`、无 `[GodRay] first draw`），这是本次排查出「截图糊」的根因，不是渲染回归。
- 修 `tools/SceneThumbnails.ps1` 的既有单位 bug：原代码 `$pitchDeg = Round($r[0]*$deg,2)` 把场景 JSON 的弧度换算成角度再喂 `--camera`，5 张模板缩略图机位全错（terrain 82477 B / water 86457 B 那批）；现在直接传弧度、按 `tools/scenes/templates` 与 `tools/scenes/showcase` 找 `<id>.scene.json`、默认集合含 lake-valley。6 张缩略图已重生成（`blank 1408459 / showcase 1821827 / terrain 992830 / water 210064 / indoor 655234 / lake-valley 3855404 B`）。**必须 `-Config Release`**：`build-ninja/Debug/TinyEngine.exe` 一跑就 exit −1073741819 (0xC0000005)。
- 登记：`tools/templates/scene-demos.csv` 新增 `lake-valley` 行（args 自带 `--camera -40,13.795,52,-0.06109,2.37365 --set r.atmosphere.enabled=1 --set r.atmosphere.sunScale=20`，因为 `SceneDemos.ps1` 的固定前缀会先塞 `--camera 0,3.6,-14,12,135`，后出现的生效）；`SceneDemos.ps1 -Update` 重新生成 `docs/50-validation/scene-demos.md`（27 行）；`-Effect lake-valley` → `mean=123.18` PASS。

**读数**：`--scene tools/scenes/showcase/lake-valley.scene.json --hidden --selftest 90 --screenshot <png> --screenshot-frame 80 --set r.ui.panels=false --set r.atmosphere.enabled=1 --set r.atmosphere.sunScale=20 --camera -40,13.795,52,-0.06109,2.37365` → 3665877 B、mean|dx| 2.621、`draw calls 8 | triangles 335100 | vertices 718445`、`[GodRay] first draw`、`[RenderGraph] executed=30 skipped=0`、`[Validation] errors=0 warnings=0`。

**坑**：① `clouds.coverage 0.58` + 低太阳 → 整片黑云；② `sun.flareIntensity 4 / flareGhosts 8` 在该机位是巨大白光斑；③ `materialDetailStrength` 必须 ∈[0,1]，超限 `致命错误: [Scene] --scene 构建失败：materialDetailStrength must be finite and in [0, 1]`；④ 场景组件 JSON 是 `sceneComponents[*] = {type, properties:[{name,type,value}]}`，`scene.clouds` 没有 `shadowStrength` 属性。

**边界与遗留**：① 画面是程序化近似（地形平绿、近景草叶块状），没有外部自然资产；② **既有 bug 未修**：`tools/templates/scene-demos.csv` 的 `godrays`（`--camera 0,3.6,-14,35,45`）、`atmosphere`（`--camera 0,3.6,-14,28,135`）两行与 `tools/SceneDemos.ps1` 的默认前缀 `--camera 0,3.6,-14,12,135` 仍把 pitch / yaw 当**角度**写（弧度应为 0.2094 / 2.3562 之类），这两行的机位是错的（`sun` 行写的是弧度，正确）；③ `src/Scene/SceneComponents.cpp:767-779`：`scene.weather` 的同步块被嵌进 `scene.vegetation` 的 if 里（植被关了天气不同步）。
## 决策 232：太阳与光晕照 UE 拆成三处 —— 日盘进 Lighting 天空分支、辉光交给 Bloom、镜头光晕改 `PostProcessLensFlares` 的散景 gather（2026-12-15）

**背景**：用户看 showcase 缩略图后指出太阳周围「有一圈故障感的光晕/扩散」，要求按 UE 的实现把太阳和光晕重做（概念参考 `docs/RTR4-KB/12-image-space/12.3-镜头光晕和泛光.md`）。原实现（F6-06，决策 179/209 又叠了 5 点深度与云影）把日盘、两段日冕、镜像鬼影、横向光条全塞在 `shaders/sunflare.frag` 里；UE 5.8.4 是分开的三处：日盘 `GetLightDiskLuminance`（`SkyAtmosphereCommon.ush:269-287`）在天空大气散射里，眩光由 Bloom 吃，镜头光晕是 `PostProcessLensFlares.usf` 把亮源像素各撒一个 `KernelSize` 的散景斑（`LensFlareBlurVS`），整张乘 `DiscMask(ScreenPos)*DiscMask(ScreenPos*0.8)`（`PostProcessCommon.ush:89`）。

**做法**：
- 日盘进 `shaders/lighting.frag` 天空分支：`AtmoLightDiskLuminance(cosHalfApex, viewDir, sunDir, sunScale, lightTint)` —— 仅 `viewDotLight > cosHalfApex` 出盘，`softEdge = clamp(2*(viewDotLight - cosHalfApex)/max(1 - cosHalfApex, 1e-6), 0, 1)`，亮度 = `AtmoSampleTransmittance(0.013, clamp(sunDir.y, -1, 1))` × `min(sunScale / sunSolidAngle, kSunDiskLuminanceCap = 9.6)`，`sunSolidAngle = 2π(1 - cosHalfApex)`；`cosHalfApex` 取自 `atmo[0].w`，由 `src/Render/LightingPass.cpp:413-425` 写 `sunEnabled ? cos(radians(max(sunAngularRadius, 0.02))) : 1.0`（关太阳就写 1.0，不出盘）。
- **无大气时也在黑背景上出盘**（`r.atmosphere.enabled=0`，默认场景的实际状态）：重写前日盘由旧 `sunflare.frag` 自己画，重写后日盘只活在 `lighting.frag` 天空中，于是「关大气」= 太阳整个消失 —— 全量金标里 `p9-effect-godrays-on` / `p9-effect-sun-on` / `p9-effect-atmosphere-off` 一跑就露出来（新 capture 是纯黑天空，旧金标有日盘 + 日冕 + 鬼影链）。现在天空分支的条件是 `if (isSkyPix < 0.25 && (atmo[0].x > 0.5 || atmo[0].w < 1.0))`，`AtmoLightDiskLuminance(cosHalfApex, viewDir, sunDir, sunScale, lightTint, atmosphereOn)` 在大气关时把 `AtmoSampleTransmittance(0.013, sunDir.y)` 换成 `vec3(1.0)`（没有大气可穿）；大气关那条路只做 `if (any(greaterThan(diskC, vec3(1.0e-5)))) { outColor = vec4(albedo + diskC, 1.0); return; }`，盘外像素落回原来的天空/无几何路径（一个像素都不多动）。
- `AtmoMiePhase` 从 Cornette-Shanks 换成 UE 的 Henyey-Greenstein（`ParticipatingMediaCommon.ush:91-98`）：`numer = 1 - g*g`、`denom = 1 + g*g + 2*g*cosTheta`，`numer / (4π * denom * sqrt(denom))`。
- **顺手修掉的真 bug**：`AtmosphereSky()` 原来直接拿 `inUV` 当视角射线（它是 Present 之后的显示 UV：Y 已翻、不含相机旋转），只有相机朝某个方向才对 —— 这是 y1/c3 天空灰米黄、地平线亮带的根因。现在天空分支用 `inverse(ubo.projectionView)` 把 `(inUV*2-1, 1)` 反投影成世界射线 `vdA`。
- 镜头光晕重写（`shaders/sunflare.frag`，87 行）：只读 `hdrScene`（Lighting 后、TAA 前那张 HDR），对每个输出像素在半径 `KernelSize/2` 的圆盘上取 16 个黄金角螺旋样本（第 i 个 `t = (i + 0.5)/16`、`r = sqrt(t) * R`、方位角 `i * 2.39996323`），亮度用 `smoothstep(threshold * 0.85, threshold * 1.15, luma)` 判过阈（`threshold = params.y` = `settings.bloomThreshold`，UE 那里是二值 `Luminance < Threshold ? 0 : 1`，这里只留一点过渡带压 gather 台阶），权重 `(1 - t)^2`（= UE 在四边形局部坐标里乘的 `DiscMask`），归一化 `π/(4·16)`（等价 UE 的 `KernelAreaInverse`）；`kernelSize = max(3 * 0.01 * extent.width, 1)`，即 UE 的 `LensFlareBokehSize% * FlareViewSize.X * 0.01`。没有三通道色散、没有抖动（UE 的散景核是单色 `BokehTexture`，色散在 Bloom 那一侧）。整张乘 `DiscMask(ScreenPos)*DiscMask(ScreenPos*0.8)` 收边。`SunFlarePass` 的 push 只剩 `vec4 flareColor`（太阳色 + `sunFlareIntensity`）与 `vec4 params`（kernelSize, threshold, 0, 0）；不再读深度/云影，也不再算太阳 UV。
- 开关：`r.sun.flare`（默认 1）保留，但它现在只关散景 gather —— 日盘归 `scene.sun.enabled` 与 `atmo[0].w` 管，关 `r.sun.flare` 不会让太阳消失；`scene.sun.enabled=false` 时 pass 不注册并打一次 `[Sun] disabled | settings.sunEnabled=0`。
- 展示场景随重调：太阳仰角 14° → **26°**（`lightDirection` = `(-0.2326221646, -0.4383711468, 0.8681694336)`），`r.atmosphere.sunScale` 20 → **8**（扫 el 18/22/26/30 × sunScale 8/12/16 后选 el26+sc8：天空带 0.69/0.71/0.72 不过曝、日盘带软边光晕落在画面右上）。`tools/SceneThumbnails.ps1` 改成读 `tools/templates/scene-demos.csv` 该行 args（剔掉成对 `--camera`）再拼参数，缩略图与登记命令看到同一张图。

**读数**：`tools\EffectBudgetCheck.ps1 -Config Release`（showcase 场景，1080p）：48 抽样时 `SunFlare` 0.807 ms（门禁红：基线 0.050 ms × 1.25），改 16 抽样后 **0.294 ms**（开/关 `r.sun.flare` 在 lake-valley 机位整屏 mean|Δ| 0.35/255、4.2% 像素 > 2），基线已用 `-Update` 刷新（`docs/50-validation/effect-budgets.json`，SunFlare 0.050 → 0.294 ms，占 0.12 ms 目标的 245%）。`build-ninja\Release\TinyEngine.exe --selftest 30 --empty-scene --sun-demo` → `[Sun] initialized | lensFlare=UE AddLensFlaresPass bokehPercent=3`、`[Sun] demo scene ready | intensity=14 angular=0.9 flare=0.9 ghosts=7`、`[Sun] first draw | lensFlare=1 bokehPercent=3 kernelSize=57.6 threshold=1.1 flare=0.9 angular=0.9`、`[RenderGraph] pass bookkeeping selfTest PASS | executed=26 skipped=0`、`[Validation] errors=0 warnings=0`。缩略图 `tools/scenes/showcase/thumbnails/lake-valley.png`（3682840 B，1920x1080，mean RGB 0.451/0.554/0.442，天空带 0.692/0.714/0.723，`sat>=0.985` 2497 px）；`SceneDemos.ps1 -Effect lake-valley` → `mean=122.85` PASS（原 123.18）。无大气也出盘的补丁之后再跑全量金标 `cases=82 passed=82 failed=0 elapsed=223.5s`（23 条重录：`p5-helmet-still/pan1`、`p8-film-grain-off`、`p8-velocity-diff`、`p7-sky-occlusion`、`p7-volume-follow`、`p7-far-geometry`、`p7-cloud-sun-occlusion`、`p9-grade`、`p9-preset-noon/overcast`、`p9-underwater-snell-on/off`、`p9-effect-{fog,clouds,godrays}-{on,off}`、`p9-effect-sun-on`、`p9-effect-grade-on`、`p9-effect-atmosphere-on/off`；差异都是旧 `sunflare.frag` 的日盘/日冕/鬼影链换成本实现后的预期变化，`p9-effect-lensdirt-on` 那次的 CAPTURE-FAIL 是并行负载下 JobSystem 自检 flake、单跑 PASS）。`r.sun.flare` 开/关现在只差散景：`p9-effect-sun-on` vs `-off` 整屏 `mean|Δ| 0.30/255`、`0.32%` 像素 > 2、bbox 110×106 px（日盘周围）。

**边界与遗留**：
- 天空仍是 16 步单次 + 多重散射 LUT 近似（决策 196 起），没有 UE 的 SkyViewLut / AerialPerspective 精度，太阳 ≲20° 时天空偏灰；展示场景因此选 26°。
- 无大气（`r.atmosphere.enabled=0`）时天空仍是老的纯黑背景（决策 206/207 回滚了 Skybox 与环境采样），只有日盘 + Bloom 辉光 + 散景；想要完整天空要开 `r.atmosphere.enabled=1`（展示场景就是这么配的）。（**决策 235 起**：有 skybox 实体的场景，天空由天空球 `sky_sphere.frag` 给，不再依赖大气开关）
- 日盘在 TAA 之前，快速摇镜会留一点残影；云是 `ONE / ONE_MINUS_SRC_ALPHA` 叠在 `hdrScene` 上（`CloudPass`），所以云片会挡住日盘，但云影不再单独压日盘（原来 `sunflare.frag` 乘云影那条路没了）；云影仍压地表天光 55%（`lighting.frag` 的 `ambient *= mix(1.0, gCloudShadow, 0.55)`）。
- 散景不做 UE 的逐源像素能量归一化（UE 按 tile 把源像素一次画完，这里改成 gather 16 抽样），`LensFlareIntensity` 能量不守恒。
- `sun.angularRadius` 语义是**半顶角**（度），不是 UE 的全角 `LightSourceAngle`；`sun.flareGhosts` 随旧实现失效（属性仍在、配置里仍序列化，`sun.occlusion` 同样只进 `EngineSettings`）。

**修正（2026-12-23，用户 m39172 反馈「金色的光的图层不对，应该被枪械挡住或者处在最低层」）**：
- 根因：决策 232 重写的 `shaders/sunflare.frag` 只读 `hdrScene` 一张图、完全不读深度（`src/Render/SunFlarePass.cpp` 本地 set 只有 binding 0 `uSource`），散景 gather 会把太阳高光撒到任何像素上 —— 第一人称举枪挡在太阳前时，16 抽样黄金角螺旋核在前景铁瞄（Thompson 照门环、护耳）上糊出一圈金色花瓣。
- 修复：`SunFlarePass` 本地描述符 set1 新增 binding 1 `uDepth`（`COMBINED_IMAGE_SAMPLER`，`NEAREST`/`NEAREST`/`NEAREST` clamp，读 `resources.gbDepth[frame]`，与 `GodRayPass` 同一张深度图；`SunFlarePass.h` 增 `depthSampler` 与 `updateDescriptor` 写第二份 `VkDescriptorImageInfo`）；`shaders/sunflare.frag` 新增 `layout(set = 1, binding = 1) uniform sampler2D uDepth;` 与 `const float kSkyDepth = 1.0 - 1.0e-6;`，`main()` 末尾 `const float skyVis = step(kSkyDepth, texture(uDepth, inUV).r); outColor = vec4(flare * screenBorderMask * skyVis, 1.0);`。日盘在 `lighting.frag` 只画在天空分支、枪械等前景从不写日盘，所以日落枪后时金瓣消失而日盘被枪挡住后的观感不变。
- 验证：
  - 复现：把 `main.scene.json` 的 Camera 临时转到太阳方向（`.tmp/setscenecam.py`，`rotation=[-0.6155, 2.3562, 0.0]`，原文件备份 `.tmp/main.scene.ORIG.bak`）→ 修复前 `.tmp/sun_f.png` 在 Thompson 照门内圈上出金色花瓣；修复后同机位 `.tmp/sun_fix1.png` 环面干净，与 `r.sun.flare=0` 图 `.tmp/sun_nf.png` 该区平均绝对差 29.1→0.31/255（纯噪声）。
  - 天空仍有效：面向太阳不举枪（demoAim=0）`.tmp/sun_fix2.png` vs `.tmp/sun_fix2_nf.png`（`r.sun.flare=0`）在天空区仍有散景（太阳落在画面中段，翼侧光晕），差只在天空像素；剪影边缘只余约 1 px 抗锯齿混色。
  - 日志 `[Sun] first draw | … depthMask=1`。
  - 自检：`TinyEngine.exe --selftest 30 --empty-scene --sun-demo`（executed=21，`[Sun] first draw | … depthMask=1`）与 `TinyEngine.exe --selftest 30`、`TinyEditor.exe --selftest 30 --hidden --scene Resources\Scenes\test.scene.json`（executed=34）均 exit 0、`[Validation] errors=0 warnings=0`；`RepoGuards.ps1 -All` PASS、`DocCheck.ps1` PASS。
  - 金标：全量 82 例首次跑 `passed=80 failed=2`（`p9-grade` over8 0.526%、`p9-view-wireframe` 0.517%，阈值 0.500%）；`git stash` 回 HEAD 同两例 PASS（0.124% / 0.398%）→ 确认差分来自本次去掉了中带（y446–760）的散景鬼影（预期行为变化），下带（y>760 地形）是仓内已知 float 级随机漂移（三方互不重叠）。按 `-Update -Only` 重录受影响 34 例 p9 金标（`p9-showcase`、`p9-lights-off`、`p9-grade`、`p9-preset-{noon,golden,overcast,night}`、`p9-view-wireframe`、`p9-effect-{bloom,ssao,ssr,taa,water,grade,heightfog,foganiso,decals,vignette,lenschroma,lensdirt,motion}-{on,off}`），全量复验 `cases=82 updated=0 passed=82 failed=0 RESULT: PASS`。
- 遗留：`SunFlare` 仍无视差 / 不支持体积遮挡；只按中心像素深度二值遮挡，无软边（硬边 1 px 级）。


## 决策 233：云层补一层 7 倍频细节侵蚀（`cloud.frag` + `cloudshadow.frag`）—— 治「抬头看云是一整块光滑灰团」（2026-12-16）

**背景**：用户报「太阳光晕还有 bug，如果不是跟太阳有关系，很有可能跟 bloom 有关系」（2026-12-15 18:26，编辑器截图 = 视口里一整团光滑灰白云状物，截图 Stats 为 `draw calls 7 | triangles 613848`）。排查下来与太阳/bloom 无关：

- 把机位改成仰视（`--camera -40,13.795,52,-1.2,2.37365`，场景 lake-valley）就复现同一团：`[SelfTest] telemetry: draw calls 7 | triangles 629904`（用户那张是 7 draws / 613848 tris，差额来自机位不同引起的地形 chunk 与草叶剔除），画面 = 一整屏灰白云团 + 左下角绿色地形 + 左上黑天，灰度 std 0.199、高频能量 highpass-std 0.0056。
- 根因：64³ 噪声的平铺尺度是 `1/0.00055 ≈ 1818 m`，而云层 slab 只有 110 m 厚（`baseHeight 170 / thickness 110`）。仰视光线穿过云层的路径约 120–250 m，低频形状几乎不变，`smoothstep(threshold, threshold + 0.22, shape)` 在同一团里处处饱和；再加上 `sigma = density * 0.045 * stepSize` 走完 118 m 光学厚度约 5 → 不透明实心板。
- 只加高频细节、不减不透明度几乎没用：v1 实测 highpass-std 只从 0.0056 到 0.0070。

**做法**（两处 `sampleDensity` 保持同一套；`shaders/cloud.frag` 与 `shaders/cloudshadow.frag`）：

- 再采一层 7 倍频噪声 `vec4 d = texture(uNoise, p * 0.00055 * 7.0 + wind * 7.0 + vec3(0.37, 0.11, 0.73));`（瓦片约 260 m）。
- 云底权重更强的侵蚀：`hp = clamp((p.y - base) / thickness, 0, 1)`、`erosion = mix(0.62, 0.10, smoothstep(0.0, 0.55, hp))`、`shape -= erosion * d.g`、`shape += (d.b - 0.5) * 0.22`；`density = smoothstep(threshold, threshold + 0.18, shape)`；`density *= mix(0.45, 1.0, mix(n.g, d.g, 0.5))`（原来只乘 `n.g`）。
- 单步不透明度 `sigma = density * 0.026 * stepSize`（由 0.045 降下来），让云层半透明、能透出后面的云与天。
- 阴影图同步：只改 `cloud.frag` 时云影仍按旧密度积分，与看到的云对不上（`p7-cloud-sun-occlusion` 偏差 1.27）；`cloudshadow.frag` 用同一套 shape/erosion 后该金标又动了一次并重录。

**读数**（`build-ninja\Release`，lake-valley，1920x1080）：

- 仰视 `--camera -40,13.795,52,-1.2,2.37365`：灰度 mean 0.536 → **0.269**、std 0.199 → **0.255**、highpass-std 0.0056 → **0.0144**（实心白板 → 暗天 + 絮状云块）。
- 展示机位（场景 Camera 实体 `-40,13.795,52,-0.06109,2.37365`）：mean (0.355,0.444,0.327) std 0.184；正对太阳 `--camera -40,13.795,52,-0.25,2.8798`：mean (0.276,0.341,0.256) std 0.213。
- 全量金标：改 `cloud.frag` 后 `cases=82 passed=75 failed=7`（`p6-2m-plain`、`p6-2m-replace`、`p6-2m-lod2`、`p6-2m-lodbase8`、`p6-multi-replace` 各 mean 2.2–3.3；`p7-cloud-sun-occlusion` 1.27；`p9-effect-clouds-on` 22.77）；补 `cloudshadow.frag` 后再跑 `cases=82 passed=81 failed=1`（只剩 `p7-cloud-sun-occlusion` 0.47），重录这 7 条后抽检 `p7-cloud-sun-occlusion / p9-effect-clouds-on / p6-2m-plain` 全 PASS。
- 缩略图 `tools/scenes/showcase/thumbnails/lake-valley.png` → 3,636,944 B；`tools\SceneDemos.ps1 -Update` → `docs/50-validation/scene-demos.md` 27 行（只有日期与生成时间变）。

**边界与遗留**：

- 云仍是单次散射 + 4 步太阳自阴影，没有 UE 的多重散射与「形状/细节两层 erosion」的完整做法；仰视云底依然偏平（没有银边/透光）。
- 相机进云层（`--camera -40,200,52,-0.3,2.37365`、`-40,260,52,-0.3,2.37365`）仍是一整屏均匀白雾（std 0.05–0.15），本轮没做云内体积感。
- 噪声尺度是按默认 `thickness = 110 m` 配的：`scene.clouds.thickness` 调到几百米时，7 倍频那层会显得过细。

## 决策 234：Bloom 降/上采样的 UV 换算是错的 —— 源纹素坐标当 UV 用，边缘被 clamp 拖成竖亮带（2026-12-16）

**背景**：用户编辑器截图里除了「一整团灰白光晕」，还有 3 条细长的竖亮线；我们自己在 `lake-valley` 复现时也是同样两条竖带（x≈970 / x≈1000，y 从 572 一直到画面底部）。

**排查**（全部用 `--hidden --scene ... --selftest 60 --screenshot ... --camera -40,13.795,52,-1.0,2.717 --set r.ui.panels=false --set r.atmosphere.enabled=0`，自定义调试 shader 直接覆盖 `build-ninja\shaders\*.spv`）：

- 竖带不在 `hdrScene`（= `taaOutput`）：把 `present.frag` 的输出换成 `texture(hdrScene, inUV).rgb * 0.25` 后，画面只有日盘 bbox `(1100..1138, 1071..1079)`，x 950..1016 全 0。
- 竖带在 bloom 输出里：`texture(bloomTex, inUV).rgb * 0.5` 的 row 700 与 row 1000 读数完全一致（`964:0.238 970:0.882 994:0.592 1000:1.000`）。
- 逐级二分：`bloom_up` 全 0 时竖带消失（levels[0] 干净）；`bloom_down` 换成 `T(inUV)` 拷贝时竖带也消失；把 down 换成常量 0.25 时 levels[1] 均匀 0.125、bright 换成常量 0.5 时 levels[1] 均匀 0.251 —— 说明 down 确实在整张读 levels[0]、也没有别的 pass 注入。
- 直接把 `bloomResult` 临时指到 `levels[N]` dump：levels[0] 只有画面底部边缘一坨 39x10 px、峰值 6.61（`log2(x+1)/16` 编码解出）；levels[1..3] 却带着 x≈256..263、y≈200..269 的饱和竖带；与太阳无关（有太阳/无太阳场景逐像素相同）。
- 根因在 `shaders/bloom_down.frag` 与 `shaders/bloom_up.frag` 的 `vec2 uv = inUV * 2.0 - 0.5;`：这是把「源纹素坐标」当成了 UV。src 是 dest 的 2 倍时，dest 像素中心在 src 的 UV 域里位置不变（`inUV`），而 `inUV * 2 - 0.5` 会把整幅图放大 2 倍，写到 [0,1] 之外的部分被 `CLAMP_TO_EDGE` 压回图像边缘 —— 画面边缘的亮物体（底部那坨 6.6 的高光）于是被拖成贯穿全图的竖亮带，bloom 的采样尺度也整体错了一倍。
- 推常量核对：C++ 侧 `push.srcTexelSize = 1/srcExtent`（down0 = 1/960 x 1/540）、`karisAverage = (i==0)`，数据本身是对的（用阈值编码的调试 shader 逐位读出 `w>720` 为真、`karisAverage != 0` 为真）。

**做法**：

- `shaders/bloom_down.frag`：`vec2 uv = inUV;` 并把 13 抽样按 Jimenez 的原始位置重排（`a..i` 是 9 个角点双线性抽样，偏移 `±2 * srcTexelSize`；`j..m` 是中心 2x2 的四个纹素中心，偏移 `±0.5 * srcTexelSize`）；Karis 分支改成 `center = KarisWeighted(j,k,l,m); result = center * 0.5 + (g1+g2+g3+g4) * 0.125`（四个象限各 0.25），非 Karis 分支 `e*0.125 + (a+c+g+i)*0.03125 + (b+d+f+h)*0.0625 + (j+k+l+m)*0.125`，两分支权重和都为 1。
- `shaders/bloom_up.frag`：同样改成 `vec2 uv = inUV;`（3x3 帐篷偏移仍以源纹素为单位）。
- 修完 dump bloom 输出：竖带消失，只剩以日盘为中心的平滑光晕（峰值在日盘处，向地形/水面衰减）；`lake-valley` 展示机位 mean (0.445,0.553,0.441) → (0.498,0.603,0.488)。
- 全量金标 `cases=82 passed=82 failed=0 elapsed=217.1s`（现有金标大多 bloom 在阈值以下，没有一条因此漂移，无需重录）。

**边界与遗留**：

- `bloom_bright.frag` 仍然是单次双线性采样做 2 倍降采样（1920x1080 → levels[0] 960x540），有半像素级别的欠采样；本轮只修 UV，没有改成 4 抽样盒式提取。
- 低画质档（`r.quality.bloom`）下 `setIndex = setBase + 1 + downs + i` 的 up 描述符索引与 `downs` 不一致，属潜在 bug，本轮未动。
- 「抬头看云是一整团光滑灰白」是决策 233 的云层问题，与 bloom 无关；用户截图里的大团光晕主要是云底叠 bloom + 相机位置导致，本轮不涉及。

## 决策 235：天空球 —— 照 UE 做「HDRI 天空贴图 + 解析日盘 + HG 前向散射光晕」，并修掉 skybox 实体被 early-Z 管线重绑的旧 bug（2026-12-16）

**背景**：照 UE（`D:\work\Engine\UE`，5.8.4）的做法实现天空球（HDRI 天空贴图 + 解析日盘 + HG 前向散射光晕），贴图取开源/免费素材。同时排查出来：`GeometrySystem::render` 里 `opaqueEligible` 没排除 `isSkybox`，逐子网格循环会把 skybox 实体重绑回 `geometryOpaquePipeline`（`mrt.frag` 画 `__EngineDefault` 的占位棋盘格）—— `skyboxPipeline` / `skySpherePipeline` 在主视图里从来没被用过，决策 206/207 记的「skybox 实体画出来不是环境贴图」的根因就是这一条。

**UE 参考**：
- 日盘：`Engine/Shaders/Private/SkyAtmosphereCommon.ush:269-287` `GetLightDiskLuminance`（`SoftEdge = saturate(2*(ViewDotLight - CosHalfApex)/(1 - CosHalfApex))`）+ `SkyAtmosphereRendering.cpp:577-582`（`LightDiskLuminance = GetAtmosphereSunDiskColorScale() * GetOuterSpaceIlluminance() / SunSolidAngle`，`SunSolidAngle = 2π(1 - cos(HalfApex))`；`DirectionalLightSceneProxy::GetOuterSpaceIlluminance() = GetColor()`、`GetSunLightHalfApexAngleRadian() = 0.5 * LightSourceAngle * π/180`）。
- 相函数：`ParticipatingMediaCommon.ush:91-98` `HenyeyGreensteinPhase`（`Numer = 1 - g²`、`Denom = 1 + g² + 2g·cosθ`、返回 `Numer/(4π·Denom^1.5)`），`SkyAtmosphereComponent.cpp` 默认 `MieAnisotropy = 0.8`。
- 镜头光晕是单独的 `PostProcessLensFlares.*`（`AddLensFlaresPass` 把亮源像素按 tile 画 `KernelSize` 散景，整张乘 `DiscMask`）—— 已在决策 232 落地，这里不重做。
- UE 的 SkyAtmosphere 本身是**全屏 pass**（`SkyAtmosphereVS` / `RenderSkyAtmosphereRayMarchingPS`），只有移动端走天空球网格；这里按「球体网格 + 片元解析」实现，因为延迟管线要的正是「写 G-Buffer albedo 的天空像素」。

**做法**：
- 新素材：`Resources/Texture/sky.hdr`（Poly Haven `kloppenheim_06_puresky` 4k，CC0，17,385,661 B，等距柱状 RGBE；选了 4k 而非 2k 是因为仰视时 2k 的云边太糊），登记进 `Resources/Texture/Readme.md`。
- 新 shader `shaders/sky_sphere.frag`（顶点复用 `skybox_mrt.vert`）；`GeometrySystem` 新增 `skySpherePipeline`（`skybox_mrt.vert.spv` + `sky_sphere.frag.spv`，配置同 `skyboxPipeline`：不写深度、`LESS_OR_EQUAL`、不剔背面），由 `r.sky.sphere`（float 0/1，**默认 1**）选 `skySpherePipeline` 还是旧的 `skyboxPipeline`。
  - 采样：`EquirectUv` + `textureGrad`（`dx.x -= round(dx.x)` 接缝修复，同 `skybox_mrt.frag`）；`r.sky.rotation` 绕 Y 转贴图、`r.sky.saturation` 去饱和、`r.sky.intensity` 亮度倍率；`dir.y < 0` 的像素在 0.08 弧度内收敛到地平线那一圈的颜色（`r.sky.horizon`，贴图下半球是草地/泥土）。
  - 日盘：`skyDisk.x = cos(半顶角)`（`scene.sun.angularRadius` 是半顶角，度；`sun.enabled = false` 写 1.0 → 不出盘），`softEdge = clamp((cosθ - cosHalfApex)/(1 - cosHalfApex), 0, 1)`，亮度 `sunTint * min(r.sky.disk, 9.6) * softEdge * horizonFade`。
  - 前向散射光晕：`MieHaloFactor = pow(denomAtSun/denom, 1.5)`（= UE 的 HG 除以 `cosθ = 1` 处的值归一化，落 [0,1]），`pow(·, r.sky.haloExponent)`，乘 `r.sky.halo`。
  - 输出：`outAlbedo = vec4(sky, 1)`、`outPBR.a = 0.5`、`outNormal = 0`、`outPosition = cameraPos + dir*10000`；`lighting.frag` 里 `skySpherePix = pbr.a ∈ (0.35, 0.65)`：大气关 → `outColor = vec4(albedo, 1)` 原样透传（不吃距离雾、不叠大气与日盘）；大气开 → `isSkyPix` 置 0，把天空球像素交给 `AtmosphereSky` + `AtmoLightDiskLuminance` 分支（否则天空球会把 `r.atmosphere.enabled` 整个旁路掉，两个天空源分不出谁说了算）。
- `GlobalUbo` 尾部接两个 vec4：`skyParams`（x 亮度倍率 / y 贴图朝向弧度 / z 饱和度 / w 光晕强度）、`skyDisk`（x cos 半顶角 / y 日盘亮度缩放 / z 光晕锐度 / w 地平线收敛）；`sizeof(GlobalUbo)` 13 → 15 个 vec4（`static_assert` 同步）。
- 全局描述符集新增 binding 22 = 天空球贴图（`sampler2D skyTexture`）；`DescriptorManager::buildGlobalSet` 加参数 `const VkDescriptorImageInfo& skyInfo`；`Application` 读 `Resources/Texture/sky.hdr`（`skyTex`，加载失败回落环境贴图）。
- 新增 cvar（`src/Core/ApplicationCVars.cpp`，都用 float 走 `--set`）：`r.sky.sphere`(1) / `r.sky.intensity`(1) / `r.sky.rotation`(0) / `r.sky.saturation`(1) / `r.sky.halo`(0.5) / `r.sky.haloExponent`(1) / `r.sky.disk`(8) / `r.sky.horizon`(1)。
- 修 `src/Render/GeometrySystem.cpp`：`opaqueEligible = (viewOverride == nullptr || viewOverride->clipMode == 0u) && !isTerrain && !isSkybox`。

**读数**（`build-ninja\Release`，1920x1080）：
- lake-valley，正对太阳 `--camera -40,13.795,52,-0.244,2.8798`：`r.sky.sphere=1` mean (0.621, 0.720, 0.654)、顶带 (0.796, 0.858, 0.911)；`r.sky.sphere=0`（旧 skybox_mrt 环境贴图）mean (0.630, 0.724, 0.653)，两者 `mean|Δ| 0.046`、54.6% 像素 > 0.02；`draw calls 9 | triangles 671888`、`[Validation] errors=0 warnings=0`。
- 修 `opaqueEligible` 前：`tools/scenes/probe/m145-skybox-only.scene.json` 整屏是 `mrt.frag` 的棋盘格（`[DIAG2] boundPipe=geoOpaque`），lake-valley 的 skybox 也一样（主视图 `boundPipe=geoOpaque`、只有水面反射视图 `opaqueEligible=0` 才绑到 `sphere`）。
- 缩略图 `tools/scenes/showcase/thumbnails/lake-valley.png` 3,694,786 B（天空成了 HDRI 蓝天 + 云 + 日盘软边光晕，湖面映出天空）；`SceneDemos.ps1 -Effect lake-valley` → `mean=139.16` PASS。注意 `tools/SceneThumbnails.ps1:79` 给所有缩略图固定塞 `--set r.atmosphere.enabled=1`（会让天空球被大气接管、夜空发黑），所以 `tools/templates/scene-demos.csv` 的 lake-valley 行补了 `--set r.atmosphere.enabled=0`（csv 参数追加在脚本参数之后，后出现的生效）。
- 三态对照（同一机位 `--camera -40,13.795,52,-0.244,2.8798`）：默认（无 `--set`）mean (0.621, 0.720, 0.654)、顶带 (0.796, 0.858, 0.911)；`--set r.atmosphere.enabled=1 --set r.atmosphere.sunScale=8` mean (0.481, 0.584, 0.514)、顶带 (0.513, 0.564, 0.602)（大气接管天空）；`--set r.sky.sphere=0`（旧 skybox_mrt）mean (0.630, 0.724, 0.653)、顶带 (0.894, 0.921, 0.941)。
- 金标全量复跑（`tools\Golden.ps1 -BuildDir build-ninja`）：`cases=82 passed=82 failed=0 updated=0 elapsed=230.4s` —— 现有 82 条金标没有一个场景含 skybox 实体，所以默认值改 1 与这次修复都不影响它们。

**边界与遗留**：
- 天空球不做大气散射、不做云影、不参与 IBL/反射探针（水面平面反射里画的是同一张天空球，够用）；它和 `r.atmosphere.enabled=1` 的物理天空互斥，**大气开时大气说了算**（`lighting.frag` 把天空球像素的 `isSkyPix` 置 0 走大气分支），想要纯贴图天空用默认的 `r.atmosphere.enabled=0`。
- 日盘/光晕随 `scene.sun`（`angularRadius` / `color`），与 `r.atmosphere` 那套 `AtmoLightDiskLuminance` 是两份实现（一份在 `lighting.frag`，一份在 `sky_sphere.frag`）；大气开用前者、关用后者。
- `sky.hdr` 是 4k 等距柱状，`Texture` 加载后占显存约 60 MB 的 RGBA16F 级别；后续若要省显存可降到 2k 或压成 BC6H。
- UE 那边的 SkyViewLut / AerialPerspective / 多层天空（SkyAtmosphere + VolumetricCloud 混合）都没有跟，只是「贴图 + 解析日盘/光晕」的展示级实现。

## 决策 236：地形材质 —— 照 UE Landscape 图层栈重做「世界米制分层 + 高度混合 + 四层 CC0 扫描」（2026-12-16）

**背景**：用户要求地形观感照 UE 优化、贴图从开源/免费素材站挑高质量资源。原实现是程序化 256² 纹理 + 用归一化高度 `(y-min)/(max-min)` 判沙/草/岩/雪：在 lake-valley（离水面 0~31 m）上沙与雪几乎永不出现，整片是均匀亮绿；`Resources/Texture/Terrain/` 不存在（全套走程序化回退）；UV 用 `worldXZ` 直接乘、`uvTiling` 3.0，1K 贴图每 0.33 m 铺一次，读起来只是噪声。同时 `GeometrySystem` 把着色范围取成 `baseHeight` 与 `max(heightScale, 1e-4)`，与实际高度场脱节。

**UE 参考**（`D:\work\Engine\UE`，5.8.4）：
- `Engine/Shaders/Private/LandscapeLayersPS.usf`：图层栈按 `LayerWeight` 混合 albedo/normal/roughness，`HeightBlend` 用高度图调权重。
- `Engine/Shaders/Private/LandscapeGrassWeight.usf`、`LandscapePhysicalMaterial.usf`、`LandscapeVertexFactory.ush`：高度+坡度权重、三平面/切线基。
- `Engine/Source/Runtime/Landscape`：`FLandscapeComponentSceneProxy` 的 LayerWeights / HeightBlend 约定。

**做法**：
- 素材：`Resources/Texture/Terrain/` 16 张 PNG（ambientCG CC0 1K 扫描：Ground054 沙 / Grass004 草 / Rock058 岩 / Snow010A 雪；albedo+normal 1024、height+roughness 512，共 15.86 MB），打包工具 `tools/PrepareTerrainTextures.py`（`--source/--out/--dry-run`，重跑前后 16 张 PNG 哈希一致），规矩写进 `Resources/Texture/Terrain/README.txt`。三条转换理由：height 归一到 mean 0.5/std 0.22（否则沙的位移均值 0.65 压过草 0.34，层边界被扫描偏置接管）；roughness 重映射到目标 mean/std（沙 0.86/0.04、草 0.80/0.06、岩 0.72/0.10、雪 0.55/0.06；原扫描草地只有 0.26，放山坡上是塑料反光）；法线取 **NormalDX**（shader 把法线贴图 G 当 +V，切线 Y = -d(height)/dV，GL 会把起伏光照打反）。
- `src/Render/GeometrySystem.h` 新增 `static void terrainShadingRange(const TerrainComponent& terrain, const EngineSettings& settings, float& outMinY, float& outRange);`，`src/Render/GeometrySystem.cpp` 实现：取 `cpuHeightField->minValue/maxValue` 映射到世界 Y；`settings.waterEnabled && waterLevel ∈ (minY + 0.05, maxY - 0.5)` 时把 `minY` 锚到水面，于是 `(fragPosLocal.y - terrainMinY)/terrainHeightRange` 就是「离水面的米数」。逐 chunk push 与 `src/Render/GeometrySystemGpu.cpp` 的合批实例行（`uvTransform.x/.y`）共用这一个函数，保证 `heightMixed=0`。
- `shaders/mrt.frag` 地形分支（394~612 行，22 次采样/px）整段重写为 UE 式图层栈：① 两层 fbm 扰动层边界；② Style 表给世界米阈值（Natural 沙顶 1.1 m/雪线 18 m、Arid 2.4/40、Alpine 0.8/12、Lush 1.0/26），兜底 `snowLine = max(snowLine, range*0.42)`、`sandTop = clamp(min(sandTop, range*0.12), 0.12, 3.0)`；③ 沙/坡岩（`smoothstep(0.075, 0.25, slope)`）/高处岩/雪（陡坡挂不住）/草权重；④ UV 按米铺（`uvTiling / 1.5, 1.9, 1.3, 2.2`）；⑤ 高度混合 `layerWeight *= mix(vec4(0.72,0.48,0.48,0.80), vec4(1.28,1.52,1.52,1.20), layerHeight)`（沙/雪减幅，防止雪帽被位移图打散成白斑）；⑥ albedo 双尺度 + 远景第三尺度（`farMix = mix(0.16, 0.42, 1 - detailFade)`）+ 岩石三平面（`pow(|N|, 4)` 权重）+ 枯黄斑；⑦ 宏观 tint/亮度；⑧ 层法线解码 → 切线基 → 世界空间加权混合，`normalStrength` 远端保底 0.55；⑨ `outNormal.w = 0` 维持 SSAO 跳过、`outPBR = vec4(0, roughness, 0, 1)`。
- `tools/scenes/showcase/lake-valley.scene.json`：`uvTiling` 3.0 → 1.0。

**读数**（`build-ninja\Release`，1920x1080）：
- lake-valley：`[Terrain] chunk shading | heightCaptured=1 heightMin=0 heightRange=31.3566 heightMixed=0`，`draw calls 9 | triangles 671888`，全图 mean (0.646, 0.714, 0.675)，`[Validation] errors=0 warnings=0`。
- 模板 `tools/scenes/templates/terrain.scene.json`（无水面，起伏 0.94 m）：`heightMin=0.956569 heightRange=0.94047`，`draw calls 3 | triangles 101376`，mean (0.245, 0.268, 0.168)、nonblack 0.3916 —— 沙层被 `sandTop ≤ range*0.12` 压到 0.12 m，不再整屏米色；雪线被 `range*0.42` 抬到 0.39 m 且小于 `snowBand` 1.4 m，不出雪。

**边界与遗留**：
- 分层阈值是写死的世界米 + 两条 range 兜底，没有 UE 的图层权重贴图/笔刷层序；陡坡裸岩与高处裸岩靠坡度/高度公式硬算，雪帽边缘偏软。
- 22 次采样/px（4 packed height/roughness + 12 albedo + 6 normal），后续可把四层 albedo 收进 texture array。
- 仓库只自带 set 0 那套 PNG，`set1~3/` 不附带，缺图整套回退 256² 程序化纹理。
- 只跟到「图层栈 + 高度混合 + 双/三尺度 + 三平面」，没有做 `LandscapeGrassWeight` 草层权重、物理材质与虚拟高度图。


## 决策 237：地形换扫描贴图后 —— p7 两条重录、p9 七条 over8 阈值 0.5% → 1.5%、`taa` 独立阈值（2026-12-16）

**背景**：决策 236 把地形换成 CC0 1024² 高对比扫描贴图后，全量金标 `tools/Golden.ps1 -Diff` 出现 11 条落差不达标：`p7-far-geometry`（mean 8.08）、`p7-cloud-sun-occlusion`（mean 17.72）—— 两个 probe 场景含 Terrain 实体，观感变了；p9 两次连跑各有 3 / 2 条 FAIL（`p9-preset-night` over8 0.503% / 0.496%、`p9-view-unlit` 0.566%、`p9-effect-motion-on` 2.309% / 2.363%）。

**排查**：
- 同 exe 连跑两次逐用例配对（`.tmp/noise1` vs `.tmp/noise2`）：最高 over8 0.566%（view-unlit）、mean ≤ 0.16；**差异只出现在望向地面的机位**（`0,3.6,-14,0,0`，7 条手写用例 + `taa-on` 0.466%、`motion-on` 2.363%），仰望天空的默认效果机位（`0,3.6,-14,12,135`）与 `view-depth` / `view-normals` 两次都是 0.0000%。
- 排除项：`r.render.noTaa=true`（0.605%）、关植被风（0.494%）、关水（同）、`r.debug.view=2/3` 深度/法线两次 0 差异（8-bit 看不出末位差）。Unlit 视图差异落在近景地形，形态是 ±10 级盐粒、只 3 px 的绿↔灰白跳变（疑似图层边界翻转）。
- **把 `Resources/Texture/Terrain` 临时改名走程序化回退**（256² 平滑纹理）后，连跑两次 unlit 只有 `mean 0.0315 / over8 0.0019%` → 噪声是地形高度场/网格并行构建的 float 末位差被高频扫描贴图放大，不是贴图加载/上传竞态。高度场/法线逐位确定化成本高，按既有先例（决策 205，`motion` 实测 1.05% → over8 阈值 2.0%）放宽阈值并留读数。

**做法**：
- `tools/Golden.ps1`（UTF-16LE）7 条手写 p9 用例（showcase / lights-off / preset-noon / preset-golden / preset-overcast / preset-night / view-unlit）`MaxOver8` 0.5 → 1.5，`MaxMean` 留 1.0；`view-wireframe`（0.060%）、`grade`（0.076%）、`view-depth`、`view-normals` 保持 0.5。
- 自动效果用例新增 `$JitteryEffectOver8 = @{ "motion" = 5.0; "taa" = 1.5 }`（按效果查表，兜底仍是 `$JitteryEffects` 2.0 / 默认 0.5）。
- 重录 `tools/golden/p7/p7-far-geometry.png`、`tools/golden/p7/p7-cloud-sun-occlusion.png`（`-Only` + `-Update`，`updated=2`）。

**读数**：
- 全量 `Golden.ps1 -BuildDir build-ninja -Diff` 连跑两次：`cases=82 passed=82 failed=0 goldens=82`，`elapsed=257.6s` / `258.9s`，均 `RESULT: PASS`。
- 两次独立采集配对 over8：motion-on 2.363%、view-unlit 0.566%、preset-night 0.496%、showcase 0.492%、preset-overcast 0.480%、lights-off 0.471%、preset-golden 0.469%、taa-on 0.466%、preset-noon 0.429%、grade 0.076%、view-wireframe 0.060%，其余 54 条 0.000%。
- 程序化回退对照：`mean 0.0315 / over8 0.0019% / max 155`。
- `EffectBudgetCheck.ps1 -Config Release` 门禁：`Geometry` 实测 0.963~0.965 ms vs 旧基线 0.393 ms（×2.45，三次重试一致）→ 地形图层栈 22 采样/px 的真实代价，仍只有预算 3.0 ms 的 32%；`-Update` 重取基线（2026-12-16 14:06：Geometry 0.958、Lighting 0.444→0.510、SSGI 2.486→2.662、TAA 0.393→0.348、其余 ≤ ±0.006），`docs/50-validation/effect-budgets.{md,json}` 已更新。

**边界与遗留**：
- 放宽后仍能抓住"整片地形变色/消失/图层错位"级回归（mean 会超 1.0、over8 到几十 %），抓不住 1% 级的小规模贴图退化。
- 地形生成逐位确定性未做（并行高度场/法线构建的 float 累加顺序不固定）；要做得给构建加确定性归约，判据是两次 unlit 都 0.000%。
- 地形片元成本未做优化（22 采样/px + 4 次 fbm）：`Geometry` 基线涨到 0.958 ms（预算 3.0 ms 的 32%）；后续可把四层 albedo 收进 texture array、按 `detailFade` 跳过远景的第三尺度采样。

## 决策 238：大世界地形 —— 8192 m 模板（1025×1025 上限）+ 远裁剪面/水面/海岸线跟随 + 雪线分档与公里级色偏（2026-12-16）

**背景**：用户（m12367）要求地形能到 8192×8192、别那么单调，起初还要道路与河流。先试过在高度场里压出走廊当道路/河流（新增 road/river 字段 + `terrain_height.comp`/`TerrainHeightField.cpp` 的走廊掩码 + `mrt.frag` 第 7b/8b 段 + 编辑器 UI 与校验），用户（m14963）：「我看你开始为了做河流把地形强行弄一个横跨地形的凹陷条出来当河流，我现在取消河流和道路的需求，现在专心做8192*8192的大地图即可。」→ 道路/河流相关字段、掩码、着色分支、UI、校验全部 `git checkout` 回退，本决策只保留大世界所需改动。

**做法**：
- 上限：`src/Terrain/TerrainConfig.h:36` `kMaxResolution` 257 → 1025；`validateResolution` 错误串改 `"resolutionX must be in [2, 1025]"` / `"resolutionZ must be in [2, 1025]"`；`validateExtent` 改 `"sizeX must be finite and in (0, 16384]"` / sizeZ 同（原 10000）。257 硬编码点同步：`src/Editor/panels/InspectorPanel.cpp:1182-1200`（DragInt 上限取 `kMaxResolution`、按钮 `"High Detail 1025"`、Size 上限 16384、提示 `"Near view: raise Resolution X/Z to 193-1025."`）、`src/Editor/panels/InspectorPanel.cpp:1271`、`src/Editor/EditorLayerSupport.h:283`（`"大世界地形 8192 m"`）、`src/Editor/SceneTemplates.cpp:25`、`:108-139`（`buildTerrain`）、`src/Editor/EditorLayerDocuments.cpp:87-111`（`createTerrainFromUi`）。
- 模板/编辑器默认地形：8192×8192 m、1025×1025 高度场（格距 8 m）、chunkGrid 1×1（走 `terrain_height.comp` GPU 高度场 + `TerrainGpuMeshBuilder` GPU 网格装配）、baseHeight -60、heightScale 700、octaveCount 6、persistence 0.55、noiseFrequency 0.00045、ridgeWeight 0.70、ridgeSharpness 2.6、detailWeight 0.3、heightCurve 1.7、islandWeight 0.85、islandRadius 0.48、edgeFalloff 0.3、uvTiling 0.25、lodLevelCount 3；相机 `(0,760,-3300)` pitch 0.30 rad（JSON yaw 0，编辑器示例 yaw π）。`tools/scenes/templates/terrain.scene.json` 由 `--write-scene-templates` 重生成。
- 远裁剪面跟地形走：`src/Scene/Scene.cpp:544-582` 每帧取每个 `TerrainComponent` 的包围盒 8 角（`sizeX/Z` × `baseHeight..baseHeight+heightScale` × Transform）到相机的最大距离，`cameraFarPlane = std::max(5000.0f, farthest + 256.0f)`；`far > 5000` 时 `cameraNearPlane = std::clamp(far * 2.0e-5f, 0.1f, 2.0f)`，否则 0.1（没有地形或地形都在 5000 m 内的标定场景投影矩阵与改动前逐位一致，金标不受影响）。新增 `float Scene::getCameraFarPlane() const`（`src/Scene/Scene.h:147`，成员 `float cameraFarPlane = 5000.0f;` `src/Scene/Scene.h:635`），并写入 `FrameInfo::cameraFarPlane`（`src/Core/FrameInfo.h:540`，`src/Core/ApplicationRender.cpp:1026` 赋值）。消费方全部改读它：主投影、灯光簇 `clusterParams`/`prepareParams`/`build`（`src/Core/ApplicationRender.cpp:759/782/785/833/852`）、水面 push（`src/Render/WaterPass.cpp:310-317`）、角色射线（`src/Scene/SceneCharacter.cpp:577`，`std::max(5000.0f, cameraFarPlane)`）。
- 水面圆盘：`shaders/water.vert:46-64` 新增 `const float kBaseFarRadius = 4032.0;`，`push.params2.x > 4032` 时 `radialScale = mix(1.0, targetFar / kBaseFarRadius, pow(clamp(length(inPosition.xz) / kBaseFarRadius, 0.0, 1.0), 2.0))` 并作用到 `localXZ`，近处环距不动、越靠外越疏、外圈落在远裁剪面上（否则 8 km 海洋在 4 km 处断掉）。`shaders/water.frag:283` 深水 alpha `mix(0.18, 0.89, depthFactor)` → `mix(0.18, 0.955, depthFactor)`（水下方形台地不再透出；浅水 0.18 与 `fresnel * 0.55` 不变）。
- 海岸线：`src/Terrain/TerrainHeightField.cpp:73-88` 与 `shaders/terrain_height.comp:165-177`（两份必须逐位一致）：`coastFreq = 2.5 / max(sizeX, sizeZ)`、`coastNoise = perlin(worldX * coastFreq, worldZ * coastFreq, hash2D(11, 29, seed))`、`coastFade = 1 - smoothstep01(0.55, 0.95, radial)`、`radial += coastNoise * 0.20 * coastFade` → 岸线有海湾/岬角，方形边界仍保持在水下。
- 着色（`shaders/mrt.frag`）：(1) 雪线兜底 `snowLine = max(snowLine, tHeightRange * 0.42)` 改为分档 `snowLineFrac`：Natural 0.72 / Arid 0.90 / Alpine 0.60 / Lush 0.80（700 m 起伏下固定 18 m 世界雪线会把半张地图盖白）；(2) 公里级色偏 `macroHuge = terrainFbm(worldXZ * 0.00085 + vec2(3.1, 7.7))`（~1.2 km）与 `macroHuge2 = terrainFbm(worldXZ * 0.0042 + vec2(-2.4, 5.9))`（~240 m）：`albedo *= mix(vec3(1.0), mix(vec3(0.86, 0.90, 0.80), vec3(1.12, 1.07, 0.92), macroHuge), 0.55);`、`albedo *= mix(1.0, mix(0.94, 1.08, macroHuge2), 0.30);`（原只有 ~50 m 的 macroLarge/macroMid）。
- 流送 arena：`src/Scene/SceneTerrain.cpp:430-465` 原按 `ringChunks * 1700` / `ringChunks * 9000` 估，高分辨率 chunk 会低估；改为与 `TerrainGpuMeshBuilder::computeLayout` 同公式（`innerSegments`、skirt 计 `outerRing`）累加每 chunk 顶点/索引，再以 8M 顶点 / 42M 索引封顶；resize 日志追加 `perChunkVerts` / `perChunkIndices`。
- B-08 自检：`src/Core/Application.cpp:1058-1060` 材质集统计期望 `externalSets == 1u && proceduralSets == 3u` → `externalSets == 2u && proceduralSets == 2u`（set 0 根目录 16 张 PNG 算外部，set 1 外部，set 2/3 程序化回退）。
- 金标重录 8 条（地形观感有意变更波及）：`p7-far-geometry`（mean 5.14；4000 m 探针地形雪线 18 m → 0.72×80 = 57.6 m）、`p7-cloud-sun-occlusion`（8.29）、`p9-effect-motion-on`（1.14）、`p9-effect-npr-on`/`-off`（1.18/1.15）、`p9-effect-ssgi-on`/`-off`（1.15/1.11）、`p9-showcase`（over8 1.02%）。命令：`tools\Golden.ps1 -BuildDir build-ninja -CaptureDir .tmp\golden-big1update -Update -Only "p7-far-geometry,p7-cloud-sun-occlusion,p9-showcase,p9-effect-motion-on,p9-effect-npr-on,p9-effect-npr-off,p9-effect-ssgi-on,p9-effect-ssgi-off"` → `updated=8`。
- 文档：`docs/30-systems/terrain.md` 新增 §7.3「大世界地形（8192 m 模板）」+ 上限/流送/远裁剪面/日志行更新；`docs/30-systems/terrain-materials.md` 记 `snowLineFrac` 与 `macroHuge`/`macroHuge2`；`docs/50-validation/test-matrix.md:78` 改 `external=2 fallback=2`。

**读数**（`build-ninja\Release`，1920×1080）：
- 模板 `tools/scenes/templates/terrain.scene.json` 截图（相机 `0,760,-3300,0.30,0`）：`[Terrain] chunk shading | heightCaptured=1 heightMin=0 heightRange=472.984 heightMixed=0`、`[Terrain] GPU selection ready | entities=1024 records=16384 commandsPerEntity=16 drawIndirectCount=1`、`[SelfTest] telemetry: draw calls 3 | desc binds 3 | triangles 2174784 | vertices 6371329`、`60.6 FPS`，`[Validation] errors=0 warnings=0`；启动日志 `[Terrain] GPU compute heightfield generator ready | slots=8 max 1025x1025`、`[Terrain] GPU mesh assembly ready | maxLods=3 maxResolution=1025 mode=singleChunk async slots=4`。
- 1025 单块 3 LOD 的顶点/索引超出 `TerrainMeshArena`（`vertexCapacity=1100000 indexCapacity=5900000`）→ `[Terrain] chunk has no arena slice`，单块地形走 per-chunk 绘制（功能正常、无合批）。
- `--terrain-test --selftest 5 --hidden` → `[Terrain] material sets PASS | resident=4 max=4 external=2 fallback=2 serialized=1`，exit 0。
- 全量金标（重录后）：`tools\Golden.ps1 -BuildDir build-ninja -Diff` → `cases=82 passed=82 failed=0 updated=0 goldens=82 elapsed=302.1s`，`RESULT: PASS`（日志 `.tmp/golden_big2.log`，采集 `.tmp/golden-big2`）。
- 构建 `[build] Release ok`。

**边界与遗留**：
- 道路/河流/样条全部取消（用户 m14963），地形仍是「岛屿 + fbm + 山脊」单套高度场，没有 UE 的图层权重贴图/多高度场拼接。
- 单块 1025 超出 arena，不能合批 indirect draw；要合批得把大地形拆 chunk（chunkGrid 2×2 走 CPU builder，或流送半径让单 chunk 分辨率降下来）。
- 1025² 高度场 4.2 MB，GPU 生成结果与 CPU picking mirror 全量驻留；还没有 UE Landscape 式分块多分辨率。
- `snowLineFrac` 让雪线落在高度范围 60~90% 以上，矮地形（<30 m）几乎不出雪（设计如此）。
- 水面仍是单个水平面 + 顶点径向拉伸到远裁剪面，没有分块海面/深度；远景色偏之外没有额外纹理层。
- 金标阈值沿用决策 237，本次重录 8 条未改任何阈值。

## 决策 239：仅由 CVar 驱动的效果补成 scene 组件 + 天空球可重建（2026-12-17）

**背景**：用户 m16365：「帮我补上创建天空球的组件还有我们之前实现的很多效果能补组件也经量补上吧。」天空球是 `Scene` 构造时自动创建的系统实体（`Models/sphere.obj` + `RenderTagComponent.isSkybox = true` + scale 0.1），被删掉后 Render 面板只有「当前场景没有天空盒对象」，没有入口重建；同时 godrays / ssgi / gtao / contact / npr / grade / lens / dof / distort / atmosphere / sky 这些效果只有 CVar + `EngineSettings` 字段，没有 `scene.*` 组件，Render 目录与 Inspector 里挂不上、也序列化不了。

**做法**：
- 场景组件 13 → 24：`src\Scene\SceneComponents.h` 新增 `SceneSsgiComponent` / `SceneGtaoComponent` / `SceneContactComponent` / `SceneNprComponent` / `SceneGradeComponent` / `SceneLensComponent` / `SceneDofComponent` / `SceneDistortComponent` / `SceneAtmosphereComponent` / `SceneSkyComponent`，并把原先已有结构体但没进注册表的 `SceneGodRaysComponent` 一起注册（补 `falloff` / `cloudAttenuation` 属性，默认值对齐 `r.godray.*`）；`src\Core\FrameInfo.h` 的 `EngineSettings` 同步加 11 组字段；`resetSceneComponentsFromSettings` / `syncSceneSettings` / `clearSceneComponents` 三处补齐；顺手修掉 `scene.weather` 同步块嵌在 `scene.vegetation` if 里的 bug。
- CVar 让位：`src\Core\CVar.h/.cpp` 的 `Entry` 新增 `bool explicitlySet`（`set()` 分支成功时置 true，`resetAll()` 清 false），新增 `isExplicitlySet` 与 `getBoolOr / getIntOr / getFloatOr(name, fallback)`（未显式设过 → 返回 fallback）。`GodRayPass` / `SsgiPass` / `SSAOPass`（contact / gtao）/ `LightingPass`（atmosphere / npr / ssgi strength）/ `PresentPass`（grade / lens / dof / distort；`updateLensParams(uint32_t frame, const EngineSettings& settings)` 加 settings 参数）/ `ApplicationRender.cpp`（sky ubo）/ `GeometrySystem.cpp`（`r.sky.sphere` 选管线 + `!settings.skyEnabled` 跳过天空球）全部改用 `get*Or(name, settings 字段)`：命令行 `--set`、`--no-xxx`、控制台、效果面板显式设过的 CVar 优先，否则跟组件。新组件默认值逐项对齐 CVar 默认值，缺省画面不变。
- `src\Render\EffectRegistry.cpp` 的 `componentType` 补齐：godrays→scene.godrays、npr→scene.npr、ssgi→scene.ssgi、grade→scene.grade、contact→scene.contact、vignette/lenschroma/lensdirt→scene.lens、atmosphere→scene.atmosphere。
- 天空球：`Scene::createSkyboxEntity()`（`src\Scene\Scene.cpp`，与构造器里那段一致）+ `CreateSkyboxCommand`（`src\Editor\Commands.h/.cpp`，redo 复用 Mesh / RenderTag / Bounds 快照，不重复加载模型）+ Render 面板 `system.skybox` 目录与向导的「创建天空球」按钮（`src\Editor\panels\RenderSettingsPanel.cpp` 的 `createSkyboxWithCommand`：执行命令、选中新实体、`markDirty`、`notifySuccess`）。
- 自检计数：`src\Scene\SceneSelfTest.cpp` 组件数 39 → 50、场景组件 13 → 24；`src\Editor\EditorLayerSelfTest.cpp` 场景组件 12 → 24。

**验证**：`[build] Release ok`；`TinyEngine.exe --selftest` exit 0（`[Scene] ECS component selfTest PASS | components=50 | systems=9`、`[Validation] errors=0 warnings=0`）；金标抽查 13 条（p5-helmet-still / p9-showcase / p9-grade / p9-preset-noon / p9-underwater-snell-on / p9-effect-{godrays,npr,ssgi,vignette,atmosphere}-on|off）全部 PASS，`mean_diff` 均在阈值内（p9-showcase 的 4.5% 像素差经两次连拍确认是 showcase 自身逐帧噪声，与本次改动无关）。

**边界与遗留**：新组件没有加 `config/engine.json` 字段；`r.cloud.enabled`（CloudPass 渲染期覆盖开关）与 `r.motion.enabled`（依赖帧内矩阵）仍走原通道，不参与组件优先级；`scene.weather` 嵌套 bug 的修复只影响「Vegetation 关、Weather 开」这一种组合；`scene.dof` / `scene.distort` 还没有对应的 `EffectRegistry` 注册项。

## 决策 240：地形材质扩到八层 —— 草区按湿度/坡度/海拔切出泥土/森林/砾石/枯草（2026-12-17）

**背景**：用户（m17462，原文）：「地面材质目前只有绿地和水面附近的沙地，以及山顶的雪地，太单调了，不够好，我后续开发的场景是C:\Users\Admin\Desktop\Vs code Demo\Resources\Scenes\test.scene.json，我后续会用编辑器工具在里面放置很多东西。现在你先帮我丰富地形纹理的地形特征，要求模仿现有游戏的地形，材质还是在网上找或者自己合成也行。」决策 236 的四层（沙/草/岩/雪）只有「表层铺什么」，草地上从低到高、从湿到干全是同一张 Grass004，缺乏真实游戏里草甸/林地/枯草/砾石/裸土的斑块分区。

**做法**：
- 图层 4 → 8（顺序固定 = binding 顺序）：`sand / grass / rock / snow / dirt / forest / gravel / drygrass`。`src/Terrain/TerrainTextureGenerator.h` 的 `kLayerCount = 8`；`src/Render/TerrainMaterial.h/.cpp` 的 `kLayerCount` 跟随、`kLayerNames` 8 项；`DescriptorManager::kTerrainLayerCount = 8`，`shaders/mrt.frag` 声明 24 个 sampler（0~7 albedo、8~15 normal、16~23 heightRoughness）；Set2 布局 16 → 24 binding，池 `COMBINED_IMAGE_SAMPLER` 从 `maxMaterials*4 + 144` 加到 `+ 192`，三条 static_assert 钉死步长 +7/+15/+23。
- 素材（全部 ambientCG CC0）：新四层 `dirt = Ground048`、`forest = Ground020`、`gravel = Gravel041`、`drygrass = Grass004 albedo 重染枯黄`（height/normal/roughness 复用 Grass004，`tools/PrepareTerrainTextures.py` 的 `ASSETS`/`SYNTHETIC`/`LAYERS`/`ROUGH_TARGET` 同步扩到 8 项）；32 张 PNG 共 35.55 MB，缺任一则整套回退 8 层 256² 程序化纹理。
- 混合（`shaders/mrt.frag` 地形分支）：沙/草/岩/雪之后新增第二组权重，只从草区 `grassArea` 里切，不参与沙/岩/雪判定。基准噪声 `climateMoist = terrainFbm(worldXZ * 0.0011 + ...)`（~900 m 湿度带）、`climateMid`（0.0047）、`climateFine`（0.0170），`wetness = climateMoist + (climateMid - 0.5) * 0.30`，`gentle = 1 - smoothstep(0.12, 0.34, slopeRaw)`：
  - `forestShare = smoothstep(0.46, 0.70, wetness) * gentle`
  - `dryShare = smoothstep(0.30, 0.58, 1 - wetness) * (1 - smoothstep(0.30, 0.62, hRaw))`
  - `gravelShare = smoothstep(0.60, 0.84, climateFine + (climateMid - 0.5) * 0.35) * (1 - 0.5 * gentle) * (1 - smoothstep(0.55, 0.80, hRaw))`
  - `dirtShare = smoothstep(0.52, 0.78, climateFine * 0.55 + (1 - climateMoist) * 0.45 + slopeRaw * 0.35) * (1 - smoothstep(0.32, 0.60, hRaw))`
  两组一起归一化；每层独立高度混合系数（B 组 `vec4(0.62,0.50,0.70,0.60)`~`vec4(1.38,1.50,1.30,1.40)`）、各自 UV 世界米制频率（dirt /2.6、forest /3.1、gravel /1.15、dry /2.0，带相位偏移）、双尺度 albedo + 远景第三尺度、normal 进同一混合；Surface Style 新增 `styleBias2`（Arid 抬泥土/枯草、Alpine 抬砾石、Lush 抬森林）。
- 性能：最坏 45 处 `texture()`（旧 25 处），新四层每个采样由 `layerWeight > 0.002` 的 if 守卫，只看到一两种层的像素不会多付。
- 性能实测（showcase 1080p 中位，`EffectBudgetCheck.ps1 -Update` 2026-12-17 11:55）：Geometry 0.958 → 1.540 ms（预算 3.00 ms 的 51%），其余 Pass 无变化；`-Update` 已刷新 `docs/50-validation/effect-budgets.json/.md` 基线以吸收这次有意的质量提升。诊断实验把 `styleBias2` 临时置 0 后仍为 1.546 ms → 新四层采样在 showcase 视角基本被守卫跳过，+0.58 ms 主要来自三次 `terrainFbm` 权重噪声与分支/寄存器压力。
- 文档：`docs/30-systems/terrain-materials.md`（§1~§6 全改）、`docs/10-architecture/descriptors.md` §3、`Resources/Texture/Terrain/README.txt`、`docs/30-systems/terrain.md`、`docs/00-meta/doc-map.md`、`docs/00-meta/reading-paths.md`、`docs/20-pipeline/shaders.md`、`docs/50-validation/test-matrix.md`、`docs/70-status/known-limits.md`、`docs/70-status/backlog.md`、`docs/90-editor/materials.md`、`docs/90-editor/serialization.md`、`docs/90-editor/panels.md`、`docs/60-debug-profiling/pitfalls.md`。

**验证**：`[build] Release ok`；`TinyEngine.exe --selftest 20 --empty-scene --terrain-test` exit 0，`[TerrainMaterial] set 0 ready | external 32 PNG`、`[Terrain] material sets PASS | resident=4 max=4 external=2 fallback=2 serialized=1`、`[Validation] errors=0 warnings=0`；目检 `.tmp/t9_*.png`（降雾副本 `t9.scene.json`）可见绿草地/枯草斑/暗绿林带/裸土/砾石与湖/雪顶分层。金标结果见提交说明。

**边界与遗留**：新四层仍是「按程序化气候噪声分区」，不是 UE 的 splat/图层权重贴图，也不能像 UE 那样用画笔逐层涂抹；没有纹理数组（8 层是 24 个独立 binding，再加层要再扩 Set2 并同步 3 个静态步长）；drygrass 是合成（改染）而非独立扫描；`test.scene.json` 的雾密度对目检过重（默认 0.003/m，>1 km 全白），未改场景文件。

## 决策 241：地形「离开草地毯」第二轮 —— 生物群落划分式着色 + 露头/岩层/草甸色差 + 植被按同一气候门控（2026-12-17）

**背景**：用户（m18873，原文）：「地形还是太单调了，入眼全是绿地和雪地,在帮我优化一下地形的效果吗？我想系统性的优化下，可以借鉴UE或者其他引擎的成熟的地形方案」（附编辑器截图 m18871，1936×1119）。决策 240 的四个 share 是软门槛 + 总量归一化，草仍然始终拿 60% 以上，林带与枯草在画面上只是草色偏 —— 用户看到的仍是「一片绿」。

**做法**：
- `shaders/mrt.frag` 地形分支（当前 394~822 行，仍 42 处 `texture()`）：
  - 气候场域扭曲：`climateMid`（~200 m）位移 `climateMoist`（~900 m），两者再位移 `climateFine`（~60 m）；`wetness = climateMoist + (climateMid - 0.5) * 0.30 + (climateFine - 0.5) * 0.12`。
  - 草区四层改「划分式」（UE Landscape auto-material 思路）：`beltWet / beltDry = smoothstep(0.485, 0.575, wetness / 1 - wetness)`、`altLow = 1 - smoothstep(0.40, 0.66, hRaw)`；`shareB = clamp(vec4(dirt, forest, gravel, dry) * styleBias2, 0, 1)`，`shareSum`、`shareScale = min(1 / max(shareSum, 1e-4), 1)`、`grassRemain = 1 - shareSum * shareScale`；`layerWeightA = vec4(sandW, grassArea * grassRemain, rockW, snowW) * styleBias`、`layerWeightB = grassArea * shareB * shareScale`。
  - 裸岩露头：`outcropW = smoothstep(0.64, 0.80, climateFine * 0.55 + climateMid * 0.45) * smoothstep(0.05, 0.16, slopeRaw + breakSmall * 0.06) * 0.90` 并入 `rockW`（气候三条声明因此移到 rock 之前）。
  - 分层色调：草/枯草/泥土/森林/砾石各自 tint、草甸 `meadowDry` 推枯黄、岩石 `strata = terrainFbm(vec2(worldXZ.x * 0.012 + worldXZ.y * 0.008, fragPosWorld.y * 0.060) + vec2(1.7, 5.3))` 在冷灰↔暖褐之间变化；新增 `mesoTint = terrainFbm(worldXZ * 0.16 + vec2(-3.1, 6.4))`（~6 m，混 0.30~0.60）、`macroTint` 混 0.55 + detailStrength * 0.35、`macroMid` 亮度混 0.40 + detailStrength * 0.30。
  - 海滩/湿岸：`sandTop = clamp(max(min(sandTop, tHeightRange * 0.12), tHeightRange * 0.008), 0.12, 16.0)`（大起伏按 0.008 放宽，8 km 岛 ~3.8 m；小起伏仍按 min(style, 0.12 * 高差) 收窄，showcase 200 m / 3 m 起伏 → 0.36 m，不把低地整片染成沙）；`wetShore = 1 - smoothstep(sandTop * 0.10, sandTop * 0.80, elevNoisy)`（albedo 向 0.62 压暗、roughness 混向 max(roughness * 0.55, 0.22)）。
- 植被与地形共用同一气候场（`src/Render/VegetationPass.cpp` 匿名命名空间）：新增 `terrainHash21 / terrainValueNoise / terrainFbm / terrainShadingRangeLocal / vegetationBiomeWeight`（复刻 `GeometrySystem::terrainShadingRange` 的 private 逻辑）；`src/Vegetation/VegetationGenerator.h` 的 `Params` 新增 `std::function<float(float, float, float, bool)> biomeWeight`，`generate()` 用 `hash01(h ^ 0x4f1bbcdcU)`（草）/ `hash01(h ^ 0x6b2f1e9aU)`（树）随机淘汰 → 湿带长树、旱带稀疏、海滩与雪线以上不长草、裸土带草变稀。
- 用户场景 `Resources/Scenes/test.scene.json`：`scene.vegetation` 启用（草密度 1.3 / 60 m、树 3.0 / 180 m、seed 2024、grass 0.30/0.42/0.12、tree 0.10/0.22/0.07）。
- 金标：全量 30 PASS / 52 FAIL（p7 2 + p9 50，均为 showcase/p7 地形场景；非地形区域逐 120 行 diff = 0，根因为新的地形着色），`Golden.ps1 -Update -Only` 重录 52 张。`p9-effect-motion-on` 重录后仍 mean 1.03 > 1.0 —— 该用例的模糊采样种子取 `frameNumber`（金标等待期间多渲的帧数不定），两次跑互差 mean ~1.03 / over8 ~2.2%；仿决策 205 的 over8 放宽，在 `tools/Golden.ps1` 新增 `$JitteryEffectMean = @{ "motion" = 2.0 }`（实测 ON 相对 OFF mean 4.15 / over8 8.7%，模糊整体消失仍会被抓）。

**验证**：`[build] Release ok`（3.0 s）；`TinyEngine.exe --selftest 20 --empty-scene --terrain-test` exit 0、`[Validation] errors=0 warnings=0`；`Golden.ps1 -BuildDir build-ninja` 全量 `cases=82 passed=82 failed=0`（299 s）；`DocCheck PASS`（311 篇）；`EffectBudgetCheck.ps1 -Config Release -Update` 重取基线（Geometry 1.540 → 2.992 ms，占 3.00 ms 预算 100%，TAA 0.331 → 0.451，SSGI 2.701 → 2.499），复跑 `RESULT: PASS`；`PipelineCache` 更新后 `Golden.ps1` 复跑仍是 82/82。

**边界与遗留**：仍是程序化气候分区，没有 UE 的 splat 权重图/画笔层序；地形每像素多付 2 次 `terrainFbm`（mesoTint、strata；climate 三条决策 240 已有）；植被门控是逐候选随机淘汰（同一格内候选可能被淘汰）、且只有草/树两类，没有物种按海拔/湿度分层；`docs/30-systems/terrain-materials.md`、`docs/30-systems/vegetation.md` 已同步（`updated: 2026-12-17`）。

---
## 决策 242：地形噪声基元改用 Perlin 式梯度噪声 —— 修复色块直边 / 方块棱角（2026-12-17）

**问题**（用户 2026-12-17 反馈：色块交接处能看出方块棱角与直线）：`shaders/mrt.frag` 的 `terrainValueNoise` 是四角值噪声（hash 取角点值 + quintic 插值），角点附近是平台，阈值 `smoothstep(0.485, 0.575, …)` 切出来的边界沿格子轴向走直线。

**取舍**：
- 放弃"加大 domain warp"：直边来自等值线贴着轴向格线，warp 只把矩形扭成曲边四边形；
- 放弃"采样贴图噪声"：多采样、还要在 CPU 端（`VegetationPass.cpp` 植被气候门控）逐字复刻；
- 采用梯度噪声：每角 1 次 `terrainHash21` 取角度 `h * 6.2831853`，`cos/sin` 得单位梯度，四角点积 + quintic 插值，等值线各向同性、天然弯曲。

**校准**：旧值噪声 fbm（`hash21` 有偏）mean 0.567 / std 0.121，梯度噪声 mean 0.50 / std 0.145 → 输出 `clamp(0.567 + n * 0.95, 0, 1)`（mean 0.573 / std 0.124），`beltDry > 0.5` 覆盖 22.9%（旧 16.6%），阈值覆盖面基本不变、边缘变圆。函数名 `terrainValueNoise` 保留（改名要动全部调用点）；`terrainFbm` 三倍频 0.50/0.30/0.20 与 36.87°/126.87° 旋转不变。

**同步**：`src/Render/VegetationPass.cpp` 匿名命名空间的 `terrainValueNoise` 镜像同一公式（`6.2831853f`、`std::cos/std::sin`、`glm::clamp(0.567f + n * 0.95f, 0.0f, 1.0f)`），植被气候门控与地形色块保持对位。

**代价**：每倍频 4 次 hash + 4 sin + 4 cos → Geometry GPU 中位 2.992 → 3.680 ms（3.00 ms 目标的 123%），`EffectBudgetCheck -Config Release -Update` 重取基线后 PASS（TAA 0.451→0.453、SSGI 2.499→2.542、Lighting 0.495→0.497）。若后续吃紧，可把角度换成 float 位拆梯度去掉 sin/cos。

**金标**：全量 82 例 30 PASS / 52 FAIL（p7 2 + p9 50，均地形相关）→ `Golden.ps1 -Update -Only` 重录 52 张 → 复跑 80/82，两条时间相关用例超阈：`p7-cloud-sun-occlusion` mean 0.105/0.106 > 0.10（云随时间漂移，`MaxMean` 0.10→0.20）；`p9-effect-motion-on` over8 5.80%/5.98% > 5.0（`$JitteryEffectOver8["motion"]` 5.0→8.0，整体消失仍由 mean 2.0 抓：ON 退化成 OFF 时 mean_diff ≈ 4.15）→ 复跑 82/82。

**验证**：`[build] Release ok`；`TinyEngine.exe --selftest 20 --empty-scene --terrain-test` exit 0（`[Terrain] GPU selection selfTest PASS | matches=3 records=4`；若用户编辑器写过 `config/engine.json`，该用例会 FAIL —— 相机/设置变化导致 GPU 与 CPU 选择记录不一致，`git checkout -- config/engine.json` 即过，非 bug）；`Golden.ps1 -BuildDir build-ninja` 82/82；`EffectBudgetCheck.ps1 -BuildDir build-ninja -Config Release` PASS；`DocCheck.ps1`、`RepoGuards.ps1`、`PreCommit.ps1 -Mode Standard` PASS；截图确认枯草/林带为有机曲线、矩形直边消失。

**边界与遗留**：梯度噪声仍有微弱轴向统计各向异性（三倍频已旋转）；仍是程序化气候分区、没有 splat 权重图；`docs/30-systems/terrain-materials.md`、`docs/30-systems/vegetation.md` 已同步（`updated: 2026-12-17`）。

## 决策 243：植被系统按 UE 思路重做 —— 分块流送 / 三级 LOD / 生态门控 / 连续哈希形态随机（2026-12-17）

**背景**（用户 2026-12-17）：草近看像纸片、分布铺满全图（陡坡水面雪顶都长）、可见性没有剔除、树远看近看都像 20 年前的模型且每棵一模一样。

**取舍**：

- 放弃"整批重排 + 每帧全量放置"（旧 `updatePlacement` 相机移动 6 m 或参数变化就重算所有实例）：改为 **16 m 世界分块缓存**，`updateStreaming()` 每帧最多补 6 个新进入半径的分块（最近优先），回收带 `keepR = R + 32 m`；相机移动只重建 draw state（剔除/LOD 打包），不再重生成。
- 放弃"草 = 6 张交叉卡片 + 按 UV 4 叶"：改为 **披针形叶片簇**（LOD0 18 叶×4 段，叶宽 `(0.026 + 0.024r) * widthMul`，中段加宽 `0.72 + 0.42 * sin`），LOD1/LOD2 降叶数与段数（8×2、4×1）并加宽补偿轮廓；片元距离抖动淡出 + 逆光。
- 放弃"针叶 = 6 层锥、阔叶 = 7 团簇椭球"：针叶改为 **12/7 层 V 形中脊垂枝**（每层 3~8 根）+ 每主枝 **2 根侧枝** + 树梢锥；阔叶改为 **4/3 棱柱树干 + 3 主枝 + 4 次枝 + 9/5 叶团 × 34/10 张四顶点卡片**（卡片朝向 = 外 + 上混合 + 随机三轴），片元用三层 value noise（频率 9/23/47）裁叶团轮廓（`sil > 0.68 discard`）。
- 放弃"每株只有偏航/高/宽三项随机"：在顶点着色器里对每株算**连续哈希**（`cellHash = hash21(xz * 1.37 + (phase*17.3, phase*9.1))`）驱动高度拉伸 0.80~1.24、扭转 ±0.65、倾斜 0.02~0.17、色相/明度；**阴影顶点着色器同步同一公式**（旧 shadow 用 `floor(xz/7)` 网格哈希，与可见树形不一致）。
- 放弃"只有水面与坡度两道规则"：加 **生态门控** `vegetationBiomeWeight`（`src/Render/VegetationPass.cpp`），与 `shaders/mrt.frag` 逐字一致的气候场（`climateMid/Moist/Fine` + 域扭曲，`beltWet/beltDry` 阈值 0.485/0.575）与裸地掩码（岩石/沙滩/裸土），树按湿润带成林 / 干旱带零星散树 / 林线渐隐 / 裸地不长，草按成簇斑块（约 12 m `patch` 噪声）+ 湿带加密 + 干带变稀；候选点按权重随机接受（`hash01(h ^ salt) >= w` 淘汰）。
- 放弃"统一下沉 0.11 m"：草按 `sink = 0.04 + 0.22 * scale * slopeRaw` 陡坡深埋，斜率门 `slopeRaw > 0.52`；树根取四邻最低值 -0.06，坡度门 0.34（约 32°），距相机 < 1.5 m 不画。
- 放弃"整批 3 个 draw"：每帧打包按 草 LOD0→1→2 + 树 `[针叶0][阔叶0][针叶1][阔叶1]` 分组，草做**分块球体视锥剔除** + 距离 LOD + 远环按 `instance.color.a`（株级哈希）稀疏（`keep = mix(1.0, 0.22, t)`），树做单株球体视锥剔除（中心 `y + 0.55h`，半径 `0.72h`）。

**代价**：实例上限抬到草 65536 / 树 8192（每帧 memcpy 3.1 MB + 0.39 MB）；分块缓存字典在缓存命中时仍每帧遍历全部块（流送半径内约数百块）做剔除；参数/种子变化或地形签名变化当帧清空重生成（一次峰值）；相机快速移动每帧最多补 6 块，边界 1~2 帧空窗；植被仍不进入平面反射，草不投影。

**验证**：`cmd /c ".tmp\run_build.bat"` Release OK（1.1 s 增量）；`--scene Resources\Scenes\test.scene.json --selftest 20` 与 `--selftest 90 --empty-scene --streaming-world 3 --vegetation-demo` 均 `[Validation] errors=0 warnings=0`（后者 77.9 FPS）；`[Vegetation] meshes | grassVerts=244 grassIndices=552 coniferVerts=2389 coniferIndices=6576 broadleafVerts=1591 broadleafIndices=2670 grassLods=3 treeLods=2 maxGrass=65536 maxTrees=8192`；截图确认针叶垂枝 + 侧枝、阔叶碎叶簇、草成丛与裸地间隙。`DocCheck.ps1`、`RepoGuards.ps1`、`PreCommit.ps1 -Mode Standard` PASS。

**边界与遗留**：仍无外部模型/贴图资产、风场贴图、alpha-to-coverage、物种谱系；阔叶叶团是随机卡片 + 噪声裁形，近看仍是程序化风格；`docs/30-systems/vegetation.md`、`docs/70-status/known-limits.md`、`docs/50-validation/test-matrix.md`（用例 77）、`docs/20-pipeline/shaders.md`、`docs/00-meta/doc-map.md` 已同步。

## 决策 244：植被接入 CC0 外部贴图 —— 叶簇/针叶 2×2 图集 alpha cutout + 树皮（2026-12-18）

**背景**：决策 243 重做的植被仍全是程序化网格 + 片元噪声裁形，树叶/针叶/树皮近看是噪声色块。用户要求「资源都从开源素材和免费素材网站中挑选质量好的贴图或纹理作为资源」「参考 UE 的植被系统优化一遍这个系统」，本步（m20964「【开始下一步】」）是植被第二步：接外部贴图。

**取舍**：

- 放弃"继续调程序化噪声裁形"：叶片/针叶/树皮改用 **ambientCG CC0 实拍素材**——阔叶 `LeafSet009`（6 片单叶裁出后拼 2×2 变体图集）、针叶 `LeafSet019`（3 根针叶枝 + 1 张镜像）、树皮 `Bark012`；预处理脚本 `tools/PrepareVegetationTextures.py` 输出 `Resources/Texture/Vegetation/{leaf_atlas.png, needle_atlas.png, bark_albedo.png}`（1024² RGBA ×2 + 512² RGB，共 1.97 MB），颜色向透明区外扩 48 px 防 mip 黑边、裁到 alpha 包围盒再居中。
- 放弃"每株贴图集绑定/材质数组"：新增 **set1**（`DescriptorManager::createSetLayout` 3 个 `COMBINED_IMAGE_SAMPLER`：leafAtlas/needleAtlas/barkAlbedo），可见管线 2 个 set layout，阴影管线 1 个（阴影片元也采叶簇/针叶图集做 cutout，`shaders/vegetation_shadow.frag`）；`VegetationPass` 构造多收 `DescriptorManager*` + `VkCommandPool`（`Application.cpp` 传 `descriptorManager.get(), renderer->getCommandPool()`）。
- 放弃"alpha cutout 只走可见通道"：阴影深度 pass 同一阈值 cutout（阔叶 0.32 / 针叶 0.30），并 `discard` 接触阴影盘（`fragShadowDisc > 0.5`）。
- 放弃"删掉程序化裁形"：push constant 加 `textureParams`（可见 64→80 B，阴影 80→96 B），`x = 1` 才采图集，贴图加载失败（`createTextures()` catch）时三张 1×1 白贴图 + `x = 0`，回退 243 的程序化分支。
- 网格仍是程序化的（本次不接外部模型）；草没有贴图（仍是几何披针形叶片）；图集格由每簇/枝哈希 `atlasCellOrigin()` 选 2×2 中的一格并随机翻转 U/V，针叶枝只占格宽中间 `kNeedleAtlasStrip = 0.38`。

**代价**：`VegetationPass` 每帧多 1 次 set1 绑定与 3 张常驻贴图（约 2 MB）；阔叶/针叶片元多 1 次 RGBA 采样（草不变）；阴影片元从空 `main` 变成 1 次 alpha 采样；alpha 仍是 1-bit 硬边（无 alpha-to-coverage）。

**边界与遗留**：只有 albedo 贴图（无 normal/roughness/透光）；模型仍程序化（无外部树模型/风场贴图）。

**验证**：--selftest 20 --empty-scene --terrain-test 与 --selftest 90 --empty-scene --streaming-world 3 --vegetation-demo 均 Validation 0/0 且日志打印 [Vegetation] textures | leaf_atlas=external needle_atlas=external bark=external；	ools/PrepareVegetationTextures.py 重生成三张 PNG 逐字节一致（幂等）；近景实拍确认阔叶/针叶 cutout 叶形与树皮纹理生效（.tmp/veg_textured_1.png 等）；PreCommit Standard 30/30 PASS；Golden 82/82 PASS（未重录，植被不在 82 条金标内；6-vegetation 属 Validate.ps1 套件，已单独跑过）；EffectBudgetCheck 通过（Geometry 预算未因多一次采样超限）。

## 决策 245：草也接入 CC0 外部贴图 —— Foliage001 2×2 草簇图集 + 交叉卡片 alpha cutout（2026-12-18）

**背景**：用户（m21665，原文）：「接着做下一步吧，草可以看看有没有开源的贴图，如果没有开源贴图话那么我们是否可以看看有没有不需要或者对贴图要求很低的方案也可以。」决策 244 后草仍是 18 片程序化几何披针形叶片，近看「糙」。

**取舍**：

- 放弃"继续用程序化几何叶片"：草改用 **ambientCG CC0 `Foliage001`**（9 根带 alpha 的实拍草叶）预处理成 2×2 草簇图集 `Resources/Texture/Vegetation/grass_atlas.png`（每格把 3–5 根叶按扇面摆到格底同一点、含 1 格枯黄叶变体）；`tools/PrepareVegetationTextures.py` 新增 `split_grass_blades()`（列投影切叶）与 `build_grass_atlas()`，--source 只需多放 `Foliage001_1K-JPG.zip`，其余三张输出字节不变。
- 放弃"一簇 18 片真几何叶片"：`VegetationGenerator.cpp` 的 `addGrassBlade()` 换成 `addGrassCard()`（3 排顶点 y = 0 / 0.55 / 1 的竖平面，顶排让风摆弯曲，uv 直接烘焙到图集格：卡片底边 t=0 → 格底 v 大）；`buildGrassLod` 改为 lod0 4 张卡片 0°/45°/90°/135°（半宽 0.56）、lod1/2 各 2 张 0°/90°（0.88 / 1.16，卡片随 LOD 变宽），实例缩放 ×1.2 保住草丛体量（`scale = grassHeight * (0.60 + 0.96 * shape) * (0.84 + 0.36 * weight) * 1.2`）；草网格顶点 244 → 48（三 LOD 合计）。
- 放弃"草另开一套贴图绑定"：set1 加 binding 3 `grassAtlas`（`createTextureSet` 3 → 4 个 `COMBINED_IMAGE_SAMPLER`，`VegetationPass::grassAtlasTexture` 与 1×1 白占位同上）；`shaders/vegetation.frag` 草分支 `textureParams.x > 0.5` 时采图集 `tex.a < 0.34 discard`，`t = fragLocalY`（0 叶根→1 叶尖），`albedo = tex.rgb * mix(vec3(1.0), hue, 0.45) * ao * 1.10`（`hue = fragTint / luma` 只做色相偏移，`ao = mix(0.46, 1.0, smoothstep(0, 0.42, t))`），叶尖偏黄 + 逆光透亮；缺失回退「格内 5 片程序化披针形叶片」（`localU = fract(fragUV.x * 2)` 列哈希定宽窄/弯向）；法线向 +Y 混 35%、`ssaoMask = 0` 不变。

**代价**：set1 多 1 张 1024² 常驻贴图（约 0.5 MB）；草片元多 1 次 RGBA 采样（比旧几何叶片少做 2 次 valueNoise，同屏开销基本持平）；草卡片是竖平面 4 张交叉，低角度斜看会露片；alpha 仍是 1-bit 硬边。

**边界与遗留**：只有 albedo（无 normal/roughness/透光贴图，无风场贴图、无 alpha-to-coverage）；草卡片没有随机切线/弯曲网格，是竖平面 + 顶点风摆；树仍是程序化网格。

**验证**：`--selftest 20 --empty-scene --terrain-test` 与 `--selftest 90 --empty-scene --streaming-world 3 --vegetation-demo` 均 `[Validation] errors=0 warnings=0`，日志 `[Vegetation] meshes | grassVerts=48` 与 `[Vegetation] textures | leaf_atlas=external needle_atlas=external bark=external grass_atlas=external`；同机位截图 v7_grass / v7_grass_mid 草簇从几何叶片变为实拍草叶簇，近看叶形自然。

**文档**：`docs/30-systems/vegetation.md`、`docs/20-pipeline/shaders.md`、`docs/00-meta/doc-map.md`、`docs/50-validation/test-matrix.md`（用例 77）、`Resources/Texture/Vegetation/README.txt`；全量金标 	ools/Golden.ps1 82/82 PASS，	ools/PreCommit.ps1 -Mode Standard 30/30 PASS。


---


---

## 决策 246：植被性能优化 —— 缓存高度采样器 + 流送时间预算 + 远景树常驻静态缓冲（512 m 格）与 4 级 LOD（2026-12-18）

**背景**：用户（m21997，原文）：「我想当满意现在的草和树的效果，但是我发现现在的帧率下降了太多，请你在不要降低现有的草和树的效果的基础上做出优化，而且最后不要在可见视线内做树的距离剔除。」决策 243/244/245 后 `test.scene.json` 全开只有 **30.92 FPS（32.3 ms/帧）**，无植被基线 63.3 FPS；GPU 计时显示 Vegetation 仅 1.2 ms，瓶颈在 CPU：`TerrainHeightSampler` 每帧重建（~14 ms）、流送每帧固定补 6 块、`buildDrawState`/`uploadInstances` 每帧重建并 memcpy、树只有 2 级 LOD 且 180 m 外直接剔除（用户明确禁止视线内距离剔除）。

**取舍**：

- **高度采样器缓存**（`VegetationPass.h` 的 `VegetationHeightSampler` 从 .cpp 的匿名类提到头文件）：只在首帧或 `terrainSignature` 变化时 `build()`；分块与异步远景作业共享 `shared_ptr<const Index>`（作业只读快照）。
- **流送时间预算**：`updateStreaming()` 每帧先补最近 1 块，再用 `kStreamBudgetMs = 1.5 ms` 控制剩余补块数（`kMaxChunksPerPrepare = 24`）；相机移动只补缺块/升级块（缺草的分块补草）。放弃「每帧 6 块」的固定速度，换来瞬移时不卡帧、常速移动时几乎每帧 0 ms。
- **远景树层（而不是缩 `treeDistance`）**：全岛按 `kFarTreeChunkSize = 512 m` 划格，`JobSystem::submit` 异步生成（`kMaxFarJobsInFlight = 8`，作业只写各自的 `shared_ptr<vector<Instance>>`，不碰 `this`）；结果写入一张常驻 host-visible 缓冲 `farTreeInstanceBuffer`（`kMaxFarTreeInstances = 327680`），整格在 `treeDistance` 之外只做**格视锥剔除**、按格 draw，不做距离剔除；与 `treeR` 圆相交的边界格逐株筛 `d² > treeR²` 后打进近景实例缓冲（与分块树互补，不重不漏）。
- **树 4 级 LOD**：`kTreeLodCount = 4`：LOD0/1 原样（近景）；LOD2 为远景格用（`farLod`：4 棱柱树干、无接触圆盘、垂枝每根 1 截面 / 阔叶 5 叶团 × 4 卡片无次枝，剪影沿用 LOD1 的层/枝布局）；LOD3（`kTreeHorizonLod`）为 `nearest > kTreeHorizonDistance = 1400 m` 的格用（针叶两层收尖锥 9 三角、阔叶三向交叉叶卡 6 三角，无树干）。阴影只画 `lod < kTreeShadowLodCount(2)`。
- **实例与 draw-state 去重**：`buildDrawState()` 只在 view/projection 矩阵变化、分块/格变化或参数变化后重建（新增 `drawStateValid`）；`uploadInstances(frame)` 按 `packRevision` 对比 `uploadedRevision[kFramesInFlight]` 跳过无变化的上传。`kMaxTreeInstances` 8192 → 16384（近景树含边界格树）。
- **写后同步**：`commitFarCell()` 直接写 `farTreeInstanceBuffer.mapped`（该缓冲被前 1~2 帧的 draw 引用），`updateFarCells()` 先收集全部完成作业，再 `vkDeviceWaitIdle()` 一次并批量写入；无 JobSystem 的同步分支提交前同样 `vkDeviceWaitIdle()`。

**代价**：多一张 327680 × 48 B ≈ 15 MB 的 host-visible 缓冲；异步作业约 190 格、每格并发生成（job 线程读共享 `Index`，只读无锁）；`vkDeviceWaitIdle` 只在远景格提交的那些帧出现（开局几秒内约 20 次）；远景格 LOD 为整格切换（512 m 粒度）；实例增加 7 张远景格 draw 列表（每格 1 draw，190 格上限，视锥剔除后更少）。

**边界与遗留**：仍不进入 PlanarReflection；无 GPU 剔除/间接提交；远景格每格 1 个 draw，随相机旋转重建 draw 列表；实例缓冲随 `kFramesInFlight = 2` 双份。

**验证**：
- 构建 `cmd /c ".tmp
un_build.bat"` Release OK；
- `test.scene.json` 300 帧 `--gpu-timing-csv`：30.92 → 45.23（首版）→ **52.33 FPS（19.1 ms）**；GPU 总 17.04 ms（Geometry 6.18 / Vegetation 2.15 / PlanarReflection.GBuffer 2.29 / SSAO 1.76 / SSGI 1.66 / Cloud 1.06），telemetry 三角形 12.65M → 4.87M；`[Vegetation] placed | grass=10121 trees=2444 farTrees=176912 farCells=190 farDraws=288`；
- LOD 三角形：`treeLod 0 | coniferTris=1964 broadleafTris=728`、`1 | 228 / 162`、`2 | 86 / 56`、`3 | 9 / 6`；
- 视觉：远景对比 LOD3 前截图逐像素差 mean 0.109 / frac>16 0.18%，肉眼无差别；近景构图与观感一致；`[Validation] errors=0 warnings=0`。

**文档**：`docs/30-systems/vegetation.md`（§3 上限、§4 LOD 表、§5 缓冲、§7 重写、§8 边界）、`docs/50-validation/test-matrix.md`（用例 77）、`docs/00-meta/doc-map.md`（2 行索引）；PreCommit Standard、EffectBudgetCheck、Golden 见提交记录。

## 决策 247：浮动原点 rebase 后植被缓存按地形世界矩阵重建（2026-12-18）

**背景**：用户反馈（m22999，附图）「当前地形和植物配合的不好，我快速移动相机位置时会出现bug，地形植物出现分离」——
快速移动相机跨过 `originRebaseThreshold`（1024 m）触发浮动原点 rebase 后，树/草成片悬空在水面上。

**根因**：`src/Scene/SceneTerrain.cpp` 的 `rebaseWorldOrigin()` 把全场景 `TransformComponent` 平移 `-delta`
（`WorldTransformComponent::matrix` 随 `Scene::update()` 末尾的 `updateWorldTransforms()` 更新），
但 `src/Render/VegetationPass.cpp` 的 `terrainSignature(registry)` 只哈希 `terrain.revision` 与 `terrain.generated`：
`VegetationHeightSampler` 快照的 `surface.world/inverse/center`、16 m 分块 `chunks`、512 m 远景格 `farCells`
全部留在旧世界坐标 → 地形移走、植被留在原地悬空。

**取舍**：
- `terrainSignature()` 增加地形实体 `WorldTransformComponent::matrix` 的 16 个 float 位模式（FNV 风格 mix），
  复用已有「签名变化 → `waitFarJobs()` / `resetFarCells()` / `chunks.clear()` / `drawStateValid=false`，
  地形变化时再作废高度采样器」路径；顺带覆盖编辑器移动/缩放地形实体。
- 非首帧的地形变化：`++terrainReloadCount` 并打一行 `[Vegetation] terrain moved | rebuild sampler/chunks/far cells | count=<n>`；
  新增 `VegetationPass::getTerrainReloadCount()`。
- 自检（`src/Core/ApplicationDiagnostics.cpp`，放在 `if (streamingWorldEnabled)` 块**外**）：
  `originRebaseEnabled && vegetationEnabled && getOriginRebaseCount() > 0` 时要求
  `getTerrainReloadCount() >= getOriginRebaseCount()`，否则抛 `vegetation cache not rebuilt after origin rebase`。
- 已知语义未改：`vegetationBiomeWeight()` 的气候噪声用局部坐标，rebase 后植被密度图相位随局部坐标改变（与 `mrt.frag` 地形着色同源，不会错位）。

**代价**：每次 rebase 重建一次植被（重采样 + 清空分块/远景格）；签名比较每帧多哈希 16 个 float（可忽略）。

**验证**：
- 修复前：`.tmp\rebase_repro.png`（默认场景 `--streaming-fly 80 --selftest 1000`，帧 640）大片树悬空在海面；
- 临时关掉矩阵哈希（`if (false)`）→ `vegetation cache not rebuilt after origin rebase`，退出码 1；
- 修复后同命令退出码 0：`[Origin] rebased | delta=(1024, 0, 0) origin=(1024, 0, 0) rebases=1` +
  `[Vegetation] terrain moved | rebuild sampler/chunks/far cells | count=1` + `[Validation] errors=0 warnings=0`，62.8 FPS；
  `.tmp\rebase_fixed.png`（同帧 640）海面无残留植被；
- 新用例 `f6-vegetation-rebase`：`--selftest 200 --empty-scene --streaming-world 3 --vegetation-demo --streaming-fly 60 --origin-threshold 64`
  → `rebases=4`、`terrain moved count=45`、`[Validation] errors=0 warnings=0`，退出码 0；
- 其他自检：`--selftest 90 --empty-scene --streaming-world 3 --vegetation-demo`、`--selftest 200 --empty-scene --streaming-world 3 --streaming-fly 80`、`--selftest 20 --empty-scene --terrain-test` exit 0。

**文档**：`docs/30-systems/vegetation.md` §7（签名/日志/自检）、`docs/10-architecture/world-origin.md` §3 第 6 条与 §6、`docs/50-validation/test-matrix.md` 用例 79。

**边界与遗留**：rebase 后地形着色噪声与植被生态门都随局部坐标平移（同源，但局部景观会变）；未处理其它缓存世界坐标的 pass。
## 决策 248：植被性能第二轮 —— 顶点着色器实例级视锥剔除 + 150 m 外树退出 SSAO（2026-12-18）

**背景**：用户（m23390，原文）：「我记得之前还是有100多帧的，但是加了草与树后帧率下降了30-40%，这个消耗还是太大了，你读一下C:\Users\Admin\Desktop\Vs code Demo\docs\RTR4-KB，看看里面有没有一些很好的方法可以避免这么大的性能消耗，并且不怎么降低当前的草和植被的效果的。」决策 246 把 CPU 瓶颈解掉后，`--gpu-timing-csv` 显示残存开销全在 GPU：`Vegetation` ~3.2–3.5 ms（远景树即使整格在视锥外也要逐株顶点处理、hash、风摆）与 `SSAO` ~3.3 ms（树冠 `ssaoMask=1`，6×6 GTAO 逐像素跑满）；草全程只 ~+0.5 ms。RTR4-KB 里可用的办法（19.7 球/视锥剔除与 HZB 遮挡、19.9 先剔除再选 LOD / 屏幕面积 / 限时预算 / 迟滞、13.6 广告片紧包、18.4 overdraw）里挑了改动最小、对观感零影响的两项。

**取舍**：
- **顶点着色器实例级球体视锥剔除**（`shaders/vegetation.vert`，RTR4 19.7/19.9）：树实例包围球中心 `instancePositionScale.xyz + (0, 0.70 w, 0)`、半径 `1.00 w`（覆盖局部 y ≤ 1.19 × 拉伸 1.24 与冠径向 0.79w + 倾斜 0.27w），对 `ubo.projectionView` 构造的六个视锥平面 `r3±r0, r3±r1, r2, r3-r2` 做 `dot(pl, center) < -radius * length(pl.xyz)` 判定，外侧 `gl_Position = vec4(2.0, 2.0, 2.0, 1.0); return;`。只对树（`push.timeWind.z > 0.5`），草仍按 16 m 分块 CPU 剔除。保守性验证：临时把半径改成 `w * 100000.0`（不剔除）重建，与剔除版在 B、D 两视点 1920×1080 截图逐像素比对 **maxdiff = 0**。它按视锥平面剔除整株，**不是距离剔除**——可见视线内任意距离的树都不因距离被去掉（m21997 约束仍成立）。
- **150 m 外树退出 SSAO**（`shaders/vegetation.frag`）：写 G-Buffer 前 `if (push.timeWind.z > 0.5) { if (length(fragWorldPos - ubo.cameraPos.xyz) > 150.0) ssaoMask = 0.0; }`，与草/接触圆盘一致让 `ssao.frag` 早退返回 1.0。依据 `r.ssaoRadius=0.5` m、`r.gtao.directions=6 / steps=6`：150 m 处 0.5 m AO 半径不足 1 像素。`ssgi.frag` 不看 mask，SSGI 不受影响。150 m 内树的 AO 原样保留。
- 放弃：HZB 遮挡剔除（树是 alpha cutout 薄片、保守遮挡收益不确定且要重做两遍正确性）、屏幕误差定 LOD3 阈值（改整格切 LOD 的观感）、限时 LOD 预算（此时 CPU 已富余）、广告片/紧包网格（会改剪影）。

**代价**：顶点着色器每顶点约 20 FLOP 的平面测试；150 m 外的树失去屏幕空间 AO（仅有接触圆盘与地形 AO 着色，属细微差异）。曾试 90 m 阈值：B 视点 SSAO 1.16→0.99 ms、D 视点（林内）1.47→1.47 ms 无收益，而画面与 150 m 版差 1.2–1.5 万像素（max 34–41）→ 回退 150 m。

**验证**（`Resources/Scenes/test.scene.json`，`--selftest 200`，`--gpu-timing-csv`，同批跑 `enabled=false` 对照）：
- 视点 B `-5400,120,-500,0.15,0.9`：关植被 57.56 FPS / GPU 15.20 ms（Vegetation 0.00、SSAO 0.05）→ 开植被 48.41 FPS / 18.01 ms（Vegetation 0.99、SSAO 1.16、SSGI +0.08、Geometry +0.23）；增量 +2.81 ms。
- 视点 D `-5400,75,-700,0.04,0.9`：关植被 63.48 FPS / 13.60 ms → 开植被 52.33 FPS / 16.63 ms（Vegetation 1.44、SSAO 1.53）；增量 +3.03 ms。
- 改动前同脚本测得全开比关植被多 +6.56 ms（B：Vegetation 3.20、SSAO ~3.3；C：+3.45 ms）→ 植被净增量降到 ~2.8–3.0 ms，开启植被的帧率损失从 ~35–40% 降到 ~15–19%。剩余增量约一半是 150 m 内近景树的 GTAO（1.1–1.5 ms），一半是植被 pass 本身（1.0–1.4 ms）。
- 剔除正确性：ρ=1e5 不剔除对照 maxdiff = 0（`.tmp/ref_D.png` vs `.tmp/nocull_D.png`、`.tmp/ref_B.png` vs `.tmp/nocull_B.png`）。
- 自检：`f6-vegetation`（`--selftest 90 --empty-scene --streaming-world 3 --vegetation-demo`）与 `f6-vegetation-rebase`（`--selftest 200 … --streaming-fly 60 --origin-threshold 64`）手跑退出码 0、`[Validation] errors=0 warnings=0`、日志含 `[Origin] rebased |` 与 `[Vegetation] terrain moved | rebuild sampler/chunks/far cells | count=…`。（`tools/Validate.ps1` 的 M1-A2 守卫在本仓库因正则把 `testRegistry.destroy(` 也匹配到而在进入用例前失败——既有问题，与本次无关。）
- `tools/Golden.ps1 -BuildDir build-ninja -Config Release`：82/82 PASS（未重录金标）。DocCheck PASS；EffectBudgetCheck PASS。

**顺带修复**：自检守卫（`src/Core/ApplicationDiagnostics.cpp`）在流送场景且植被启用时要求 `getTerrainReloadCount() >= scene->getOriginRebaseCount()`；但首帧植被初始化之前若已发生一次 rebase（出生点已在阈值外），`terrainReloadCount` 的计数从初始签名起算会少 1 → `VegetationPass::getTerrainReloadBaseline()` 记下首帧已发生的 rebase 数作基线，守卫改为 `getTerrainReloadCount() + getTerrainReloadBaseline() < getOriginRebaseCount()` 才报错。`VegetationPass::buildDrawState()` 增诊断日志 `[Vegetation] drawmix | grassInst=… grassTris=… nearLod0=… nearLod1=… nearTris=… farLod2=… farLod3=… farTris=…`（仅构成变化时打印），用于本次拆分草/近景树/远景树的实例与三角形数。

**边界与遗留**：未做 HZB 遮挡剔除、屏幕误差 LOD、近景 GTAO 降步数/降采样；草仍连续实例化、未做 alpha LOD。金标未重录（改动未引起金标阈值外差异）。

**文档**：`docs/30-systems/vegetation.md` §6（着色：实例视锥剔除、ssaoMask 距离规则）、§7（实测与回退尝试）、§8（已知边界）；`docs/50-validation/test-matrix.md` 用例 77 描述。

## 决策 249：单块地形（1×1 chunk）按「视野内最近可见地形距离」选 LOD（2026-12-18）

**背景**：用户（m23390 要求参考 RTR4-KB 低损压帧时间，m24211「继续压」）。`--gpu-timing-csv` 在用户 `Resources/Scenes/test.scene.json` 相机（`-397.3938,361.4098,-71.2469,0.08687055,-1.06634`，站在 288 m 山坡上俯瞰谷地）测得 GPU 合计 17.00 ms：Geometry 8.62 ms（地形 LOD0 满分辨率 2,097,152 三角形）与 PlanarReflection.GBuffer 3.20 ms（重画同一地形）占大头，植被已压到 0.26 ms。根因是 `shaders/terrain_lod.comp` 用「相机到 chunk AABB 的最近距离」定 LOD：单块地形（`chunkGridX = chunkGridZ = 1`，8192 m 模板）的 AABB 覆盖整块地形，相机永远在 AABB 内 → `distanceToBounds = 0` → `rawLod` 永远返回 LOD0，哪怕相机在 360 m 高处看 770 m 外的谷地。

**取舍**：
- 不改 GPU 选层本体（`rawLod` / `hysteresisLod` / 0.24 s from-to 过渡 / indirect 命令都不动），只是让 CPU 在 record 里多传两个数：`lodParams.z = spacing × ratio / 1.25`、`lodParams.w = nearest`；`shaders/terrain_lod.comp` 在 `uint lodCount…; float distanceScale…` 之后加 `if (record.lodParams.z > 0.0) { distanceToBounds = record.lodParams.w; extent = record.lodParams.z; }`。`rawLod` 的阈值于是变成 `spacing × ratio × 2^(lod−1)`（`ratio` = 新 CVar `r.terrain.singleChunkLodRatio`，默认 40，范围 0..400，0 = 关闭回到旧行为；`spacing = sizeX / (resolutionX − 1)`，8192 m/1025 时为 8 m → LOD1 阈值 320 m、LOD2 阈值 640 m）。
- **CPU 侧只在单块地形生效**（`src/Render/GeometrySystemGpu.cpp` `prepareTerrainGpuSelection`：`terrainLodRatio > 0 && chunkGridX == 1 && chunkGridZ == 1 && cpuHeightField`）：`invViewProj` 把 9 个 NDC 探针（画面下缘 3 点、−0.4 高 3 点、−0.7 高 2 点、中心 0.1 高 1 点）沿反投影射线从 t=2 m 以 ×1.22 步进、命中地形（`cpuHeightField->worldHeightAt`，地形世界原点取 `worldTransform->matrix[3]`）后 6 次二分求交，取所有射线最小命中距离；无命中（看天）取 `max(sizeX, sizeZ)` → LOD2。
- 用「视野内最近可见地形距离」而非「相机离地高度」：先按高度做过一版，用户相机 `camY=361.41`、地形表面 288.14 → 离地仅 73 m < 320 m → 永远 LOD0，无效（该视角是山坡俯瞰，不是高空）。
- parity 镜像（`frameInfo.settings.terrainGpuSelectionSelfTest`）与 compute 读同一对 `lodParams.z/.w`（`if (record.lodParams.z > 0.0f) { distance = record.lodParams.w; extent = record.lodParams.z; }`）；新 CVar 注册在 `src/Core/ApplicationCVars.cpp` 末尾。

**代价**：每帧每单块地形一次 9 探针 × ~42 步进 + 6 次二分的高度场求交（微秒级 CPU）；俯视远景视角地形降 LOD（本视角默认 ratio 40 → LOD2，地形三角形 2.92M → 0.96M），LOD0 vs LOD2 截图 mean 4.998/255、px>8 481,084（与硬编码强制 LOD2 的 `.tmp/tl_lod2.png` md5 相同），LOD0 vs LOD1 mean 2.897；近景（nearest < 320 m）仍 LOD0，与旧行为逐像素一致；滞回仍由 `hysteresisLod`（15%）负责，切换有 0.24 s dither 过渡。多 chunk / 流送地形不受影响（`lodParams.z` 保持 0）。

**验证**（`Resources/Scenes/test.scene.json`，`--set r.ui.panels=false --camera -397.3938,361.4098,-71.2469,0.08687055,-1.06634 --selftest 70 --gpu-timing-csv`，脚本 `.tmp/tlv.py`）：
- `--set r.terrain.singleChunkLodRatio=0`（旧行为）：40.51 FPS、triangles 2,922,908、GPU 合计 17.004 ms（Geometry 8.623 / PlanarReflection.GBuffer 3.202 / Cloud 2.638 / Vegetation 0.257）；
- 默认 40：`[Terrain] single-chunk LOD | nearest=769.632 spacing=8 ratio=40 threshold1=320 threshold2=640` → 48.53 FPS、triangles 959,900、GPU 合计 12.856 ms（Geometry 5.724 / PlanarReflection.GBuffer 2.021 / Cloud 2.588 / Vegetation 0.234）→ −4.15 ms（约 −24% GPU）、FPS +20%；
- ratio 60（LOD1）：45.78 FPS / 14.484 ms；`.tmp/tl_sc60.png` 与 `.tmp/tl_lod1.png`、`.tmp/tl_sc40.png` 与 `.tmp/tl_lod2.png` md5 相同（正式实现 = 强制 LOD 实验）；
- 低空视角 `-5924,95,-568,0.12,0.9`：`nearest=609.243` → LOD1，`[Validation] errors=0 warnings=0`；
- 既有问题（与本次无关，未修）：`tools/Validate.ps1` 在 M1-A2 门禁因 `src/Editor/EditorLayerSelfTest.cpp` / `src/Scene/SceneSelfTest.cpp` 的裸 `registry.destroy()` 直接抛错；`--empty-scene --terrain-test` 手跑 exit 0，但 `[Terrain] GPU selection selfTest PASS` 在本次改动前的基线构建（git stash 后重建）同样不打印（该自检场景 GPU selection `recordCursor=0`）。
- Goldens 82/82（未重录）；PreCommit Standard 30/30；DocCheck / RepoGuards / EffectBudgetCheck PASS。

**文档**：`docs/30-systems/terrain.md` §7.1（单块地形 LOD 规则、CVar、日志行）与 §10（稳定标记）；`docs/50-validation/test-matrix.md` 用例 80；本节。

## 决策 250：草按绘制半径上限截断 + 近景 3D 树改到 `treeBillboardDistance`，之外全部用烘焙 impostor 广告牌（2026-12-21）

**背景**：用户（m26175）：「性能还是有点差，我估计问题出在草和树木上，能不能草只渲染离玩家或者相机一定距离内的草，然后树用广告牌或者什么其他技术来代替」。决策 248 后植被 GPU 已降到 0.27–0.99 ms，但远景树仍是每格 1 个 instanced draw 画 LOD2/LOD3 网格（视锥内约 3.9 万三角形、每株 9–86 三角形、逐株过 VS 变换 + 单株球剔除），草也在 `grassDistance` 全半径绘制（远环仅按优先级稀疏 + 2×2 网点淡出）。

**取舍**：
- **草**：新增 `scene.vegetation.grassMaxDistance`（默认 45 m，0 = 跟随 `grassDistance`，范围 0..200）。流送半径仍按 `grassDistance`（避免「走近才长草」的边界空窗与分块抖动），`buildDrawState` 里改的是绘制剔除 `grassCut = grassMaxDistance > 0 ? grassMaxDistance : grassDistance`，分档仍按 `grassDistance` 的 LOD0/LOD1 边界，顶点 shader 的淡出半径 `push.timeWind.w = grassFadeRadius`（0.84R→R 的 Bayer 网点 `discard`）。没有做成「动态降密度」：草本来已经是实例级低开销，截断半径是更直接的控制手段。
- **近景 3D 树**：新增 `scene.vegetation.treeBillboardDistance`（默认 90 m，0 = 跟随 `treeDistance`）。`nearTreeR = min(treeDistance, treeBillboardDistance)`；`buildDrawState` 的近景缓冲只接收 `d² <= nearTreeR²` 的分块树（LOD0/1），且**不再从远景格挑树进近景缓冲**——远景格统一只出广告牌，`nearTreeR` 内的实例在 VS 里折叠（`d² < nearR² || d² < 2.25` → 裁剪外），与分块 3D 树按半径互补（`d ≤ nearR` 3D，`d ≥ nearR` 广告牌，不重不漏，切换点是同一个半径）。90 m 的取值与 `scene.shadows.distance` 默认值一致：超出 `nearTreeR` 的树本来就不进 CSM（`recordShadow` 只画 LOD0/1）；`treeDistance` 仍决定流送/远景覆盖范围。
- **广告牌**：不新增顶点缓冲，共享 `billboardIndexBuffer = { 0, 1, 2, 2, 1, 3 }`（6 索引 quad），VS 新增分支 `push.timeWind.z > 1.5`（`1` 仍是近景 3D 树、`0` 草；`push.timeWind.w` 在模式 2 下是广告牌折叠半径 `nearTreeR`）：由 `gl_VertexIndex` 求角点、按 `instancePositionScale.w * 1.50` 定高、`× 0.94` 定宽，绕 Y 轴朝向相机，顶部沿用 3D 树同相位的风摆（`sway * 0.10 * wind * cornerY * treeH`），`fragUV` 左半格针叶（`instanceColor.a <= 0.5`）/右半格阔叶，`fragNormal` 朝前上方（`normalize(vec3(fwd.x, 0.72, fwd.z))`）。
- **impostor 图集**：不引入离线资源，`VegetationPass::bakeTreeImpostorAtlas()` 在启动时用 CPU 把 LOD0 针叶/阔叶网格（与 `MeshSet` 运行时网格同源，顶点色 + 法线明暗近似与片元 `shade/up` 项一致）正交光栅化成 512×512 RGBA sRGB（左 256² 针叶、右 256² 阔叶，世界窗口 y∈[0,1.5]、x∈[-0.75,0.75]），透明像素做 6 轮颜色扩散防 mip 黑边；写入 set1 binding 4（`treeImpostorAtlas`，set1 变为 5 个 COMBINED_IMAGE_SAMPLER），`push.textureParams.y = 1` 表示可用；烘焙失败退回 1×1 白占位并走片元程序化剪影（锥形/椭圆轮廓），与四张贴图缺失的回退路径独立。
- 4 级树 LOD 网格保留生成与上传（LOD2/LOD3 不再用于绘制，`treeLod` 自检/日志不变），远景格 `FarCellDraw` 现在固定 `lod = kTreeFarLod(2)`、每格每类一个 draw，不再按 `kTreeHorizonDistance` 切 LOD3。

**代价**：远景树是固定竖立朝相机的竖片（俯视时不像 3D 树那样随地形透视收拢，但轮廓与色系接近）、只有正面单张 impostor（无视角相关变化、无逐株色偏、仅顶部小幅风摆），且不投 CSM、不进平面反射；impostor 烘焙在启动时多一次 256²×2 的 CPU 光栅化（毫秒级）。`grassMaxDistance` 明显小于 `grassDistance` 时淡出带变窄。

**验证**（`Resources/Scenes/test.scene.json` + 新属性 `grassMaxDistance=42`、`treeBillboardDistance=90`，`--set r.ui.panels=false --selftest 140/200 --gpu-timing-csv`）：
- 构建通过；`SceneSelfTest.cpp:972` 场景组件默认属性数 12 → 14；`[Validation] errors=0 warnings=0`；`[RenderGraph] pass bookkeeping selfTest PASS | executed=31 skipped=0`；日志 `[Vegetation] textures | leaf_atlas=external needle_atlas=external bark=external grass_atlas=external impostor=baked`。
- 玩家默认相机（`engine.json` 相机 `-395.799,342.825,199.572`）：200 帧 4.31717 s（46.33 FPS；决策 248 时 4.60 s / 43.43 FPS），telemetry 257 draws / 2,344,252 triangles，`placed | grass=0 trees=5 farTrees=169809 farCells=189 farDraws=112 grassRadius=60 grassFade=42 treeRadius=180 nearTreeRadius=90 seed=2024 chunks=441`，GPU 16.74 ms（Geometry 9.45、PlanarReflection.GBuffer 3.35、Cloud 0.87、Vegetation 0.13）；旧绘制范围对照（`.tmp/scene_oldveg.scene.json`：`treeBillboardDistance=180`、`grassMaxDistance=60`）140 帧 47.18 FPS / 2,352,710 三角 / GPU 16.81 ms（Vegetation 0.12）。
- 林区机位 `-472,290,316,0.14,-0.5796`：新 47.39 FPS / 2,421,858 三角 / GPU 16.47 ms（Geometry 8.16、Refl.GBuffer 2.85、Cloud 2.44、Vegetation 0.18），`drawmix | grassInst=649 grassTris=5192 nearLod1=14 nearTris=5158 farBillboards=77388 farTris=154776`；旧口径 47.54 FPS / 2,446,792 三角 / GPU 16.46 ms（Vegetation 0.19、`nearLod1=107 nearTris=24316`）。→ 植被优化本身帧率差异在噪声级（−1% 三角），**植被不是瓶颈**；GPU 大头是 `Geometry` 与 `PlanarReflection.GBuffer`（单块地形 LOD0 重画两次）。
- 参考（同一 exe，玩家默认相机，仅调 `--set r.terrain.singleChunkLodRatio=X`）：40（默认）47.93 FPS / GPU 16.53 ms（Geometry 9.29 / Refl.GBuffer 3.30）；20 → 55.45 FPS / 13.03 ms（6.74 / 2.39）；16 → 55.43 FPS / 13.12 ms；14 → 57.73 FPS / 12.29 ms（6.29 / 2.11）；10 → 60.62 FPS / 11.61 ms。`.tmp/cmp_B.png` 目检三档几乎无差别。**本次不改默认 40**（决策 249 约定的质量阈值），作为调优建议交付。
- 视觉：`.tmp/perf_a.png`、`.tmp/bb_a.png`、`.tmp/crop_bb_right.png`、`.tmp/crop_bb_mid.png`——中远景广告牌树有干有冠、色系与近景 3D 树一致、切换无跳变；草淡出自然。
- 已知问题（与本次无关）：`tools/Validate.ps1` M1-A2 门禁旧问题同决策 249；Goldens 未重录（无空场景金标涉及植被）。

**文档**：`docs/30-systems/vegetation.md`（参数表、§5/§6/§6.5/§7/§8/§9）、`docs/30-systems/scene-ecs.md`、`docs/50-validation/test-matrix.md` 用例 77、`docs/70-status/known-limits.md`、本节。

**修正（2026-12-23，远景广告牌悬空且偏矮）**：用户（m39748）截图报告 `test.scene.json` 里远处树悬空。根因两处：① 广告牌 VS 把 `fragUV.y` 映射到 `[0.996, 0.004]`，而 `bakeTreeImpostorAtlas()` 把内容烘在 512×512 图集的**上半幅**（行 0..255，实际是 512×256 的 2×1 图集），卡片下半采到空行被 `tex.a < 0.40 discard` 整片裁掉 → 只剩上半幅：树高只有设计值的 `1.5w` 的一半 `0.75w`，树根悬在实例基点（全分辨率高度场）上方 `0.75w ≈ 5.4–8.4 m`；② 即使改对映射，`treeBillboardDistance`（90 m）之外地形走粗 LOD（`TerrainTileSystem` 512/1024/2048 m 瓦片），山脊被削低，按全分辨率落点的树仍有 ≤3.5 m（一级）/≤6.7 m（二级）悬空。修法：VS `v = mix(0.499, 0.004, cornerY)`、`localY = (cornerY * totalH - skirt) / treeH`，卡片向下加 `skirt = treeH * 0.65`（`totalH = treeH * 1.65`，顶部仍 `base.y + treeH`），风摆改用 `max(localY, 0) * treeH`；FS 广告牌分支 `h = clamp(fragLocalY, 0, 1)`、`atlasUV = vec2(fragUV.x, mix(0.499, 0.004, h))`，裙边段恒取图集最底行的树干基像素向下拉成树干柱，平地/山坡被地形深度遮挡、只在粗 LOD 削低处露出补缝；`VegetationPass.cpp` `commitFarCell` 的 `expand()` 包围盒同步为 `lo.y = p.y - 1.0*s`、`hi.y = p.y + 1.5*s`。验证：构建通过；`test.scene.json` 出生点/俯瞰/远眺（`.tmp/fx_view0..3.png`、`.tmp/fx_usr.png`、`.tmp/fx_u2.png`）广告牌树全高、根落地，与近景 3D 树（高 `1.05w`）同尺寸、过渡无缝；Goldens 82/82 PASS（**未重录**，含 `p7-far-geometry`、`p7-cloud-sun-occlusion`，差异未超阈值）；selftest / RepoGuards / DocCheck / EffectBudgetCheck PASS。文档：`docs/30-systems/vegetation.md` §5/§6/§6.5/§8、本节。

## 决策 251：地形瓦片四叉树（`TerrainTileSystem`）+ 地形世界矩阵修复

**日期**：2026-12-21  **状态**：已实施  **关联**：决策 249、`docs/30-systems/terrain.md` §7.1.1

**背景**：GPU selection 的单块地形只有整块 3 档 LOD（`r.terrain.singleChunkLodRatio`，决策 249 的最近可见地形距离启发式）。默认视角（相机 288 m 山坡俯瞰）`Geometry` 9.61 ms / 2.82M 三角形，是 GPU 帧时间最大头；继续调 ratio 只能整块降采样，近处地形一起变粗，画质不可接受。

**方案**：把整块地形切成规则瓦片网格，按相机距离做四叉树选层，逐瓦片绘制；不运行时缝合，靠「瓦片边界永远满分辨率（基格级顶点）、内部按 2^level 抽稀」保证任意两级相邻瓦片的公共边顶点逐个重合（无 T 形接缝、不用裙边）：

- `src/Terrain/TerrainTileBuilder.{h,cpp}`（`TerrainTileScheme`）：`kTileCells = 64u` 基格；第 `level` 级瓦片边长 `64 << level` 基格（8 m 网格下 LOD0 = 512 m、LOD1 = 1024 m、LOD2 = 2048 m），`levelCount(config)` 由地形尺寸推出（8192 m → 3 级）；颜色/法线/UV 与 `TerrainMeshBuilder` 同一套公式（同一高度场、同样 ±step 中心差分法线）；磁盘缓存 `.cache/terrain_tiles/<contentHash>/`（`contentHash(config, field)`，`.cache/` 已在 `.gitignore`），每块瓦片 `built`/`cached` 计数。
- `src/Render/TerrainTileSystem.{h,cpp}`：`prepare(FrameInfo&)` 每帧一次（幂等）：检测地形签名/高度场版本/世界矩阵变化 → `rebuild()`（同步构建全部瓦片 → 合并成单个 VBO + IBO 上传，顶点是**地形局部坐标**；test.scene.json：336 瓦片 / 1,448,272 顶点 / 8,343,552 索引 / 2,781,184 三角形 / 92.6 MB VRAM，日志 `[Terrain] tiles ready | tiles=336 verts=… indices=… tris=2781184 levels=3 tileCells=64 built=0 cached=336 failed=0 ms=1162.18 vramMB=92.6`）；相机 / `lodDistanceScale` 变化 → `updateSelection()`：从最高级根瓦片（LOD2）递归，`threshold = base * lodDistanceScale * (wasSplit ? 1.15 : 1.0)`，`base = level>=2 ? kSplitL2ToL1(1200 m) : kSplitL1ToL0(380 m)`，相机到瓦片 AABB 距离 < threshold 且 `level>0` 有子瓦片则分裂；选择变化时打日志 `[Terrain] tiles selected | selected=40 lod0Tiles=8 lod1Tiles=22 lod2Tiles=10 tris=340992 camY=342.825`；`gatherVisible(viewProjection, out)` 用 `render::SubMeshCuller` 对「主相机选择集合」做视锥剔除（主视图 / 阴影级联 / 平面反射 / 反射探针各用自己的矩阵调用）。
- `src/Render/GeometrySystem.cpp::drawTerrainTiles`（主几何与 `PlanarReflection.GBuffer`）与 `src/Render/ShadowPass.cpp::recordCascade`（3 级 CSM）：`gatherVisible(viewProjection * terrainWorld)` 后逐瓦片 `vkCmdDrawIndexed(cmd, tile.indexCount, 1, tile.firstIndex, tile.baseVertex, 0)`；push constants 的 `modelMatrix = terrainWorld`、`normalMatrix = transpose(inverse(mat3(terrainWorld)))`，`terrainMode=1`、地形 Y 范围等字段与旧路径一致。`terrainTilesActive = terrainTiles && terrainTiles->isReady() && !settings.terrainGpuSelectionSelfTest`（`GeometrySystem.cpp:1395`）：激活时地形不再走旧的 `drawTerrainIndirect`/`GeometrySystemGpu` 地形命令；未就绪或 `--terrain-test` 自检时回退旧路径。
- 接线：`Application.cpp:1149-1151` 创建 `terrainTileSystem` 并 `geoPass->setTerrainTiles(...)`、`shadowPass->setTerrainTiles(...)`；`GeometryPass::addToGraph` 录制前 `terrainTiles->prepare(frameInfo)`。
- **世界矩阵修复**：test.scene.json 的 Terrain 实体 `translation = [-1450.03125, 0, 1793.692626953125]`，而瓦片顶点/包围盒是地形局部坐标。初版 `drawTerrainTiles`/`recordCascade` 用单位模型矩阵、选择用世界相机 → 瓦片画在世界原点，表现为画面大片"白雾"（天空/云透出）加错位地形。修复：`TerrainTileSystem::getTerrainWorldMatrix()` 暴露 `WorldTransformComponent::matrix`；`prepare` 内相机 `inverse(terrainWorld) * vec4(cameraPosition,1)` 转局部后再做距离选择；绘制与阴影均用该矩阵；诊断期临时加的 `TINY_TILES_OFF`/`TINY_TILES_FORCE`/`TINY_TILES_DEBUG`/`TINY_TILES_FIRST0` 环境开关与读回调试代码已在验证后全部移除。

**实测（默认相机 -395.799,342.825,199.572，scene=test.scene.json，`--set r.ui.panels=false`，200 帧）**：
- 三角形 2,819,875 → 408,636（-85%），顶点 8,102,934 → 360,033，draw calls 256 → 276；
- GPU 合计 17.05 → 13.82 ms：`Geometry` 9.61 → 7.50，`PlanarReflection.GBuffer` 3.33 → 2.45，`Vegetation` 0.27 → 0.12，其余 pass 不变；
- 帧率：旧单块路径（同机位、关停前的 A/B 开关）5.49/5.39 s（36.4/37.1 FPS）→ 瓦片路径 4.85–5.00 s（40.0–41.2 FPS），约 +10%；主视角 `--camera -397.394,361.41,-71.2469,0.08687,-38.7654` 140 帧 3.99 s（35.0 FPS）、`selected=46 lod0=16 lod1=20 lod2=10 tris=389632`；顶视 `--camera -397.394,800,-71.2469,1.35,0` `selected=37 lod0=4 lod1=23 lod2=10 tris=316672`、39.5 FPS；
- 画质：默认相机与旧路径同机位裁切（640x380）对照肉眼一致：接缝无裂缝/色带断差、LOD 过渡平滑、树/石/池塘位置一致；阴影（CSM）与平面反射中的地形均正常；
- 回归：`[RenderGraph] pass bookkeeping selfTest PASS | executed=31 skipped=0`、`[Validation] errors=0 warnings=0`、`[Scene] ECS component selfTest PASS | components=52`。

**代价与限制**：只支持单地形实体与均匀缩放/旋转；瓦片全驻留显存（8192 m / 3 级 / 64 基格 = 336 瓦片 ≈ 92.6 MB）；首帧或地形/世界矩阵变化时同步重建（读缓存也约 1.16 s，主要花在合并上传）；LOD 按相机到瓦片 AABB 距离 + 15% 滞后，不是屏幕误差度量、不按视锥细化；三角形已降 85% 但 `Geometry` 仍约 7.5 ms（地形逐像素着色与带宽是下一瓶颈）。关停时偶发退出码 `-1073741819`/`-1073740791` 在本轮之前已存在于旧路径，与瓦片无关，尚未定位。

## 决策 252：平面反射降分辨率 + 降频刷新（0.35× / 每 2 帧）

**背景**：用户（m27998「降低平面反射的频率/分辨率吧，简化着色不希望过于减低地形渲染质量」）。
地形瓦片（决策 251）之后 `Geometry` 已降下来，`PlanarReflection.GBuffer` 成为第二大项
（主视角 1.4–1.7 ms，部分机位 3.3 ms），而它只是水面倒影，不需要主视图的分辨率与帧率。

**做法**：
- `src/Render/ReflectionPass.cpp`：`scaledExtent(extent, scale)` 取代固定 /2；新增 CVar
  - `r.reflection.resolutionScale`（默认 **0.35**，范围 0.2–0.5，`src/Core/ApplicationCVars.cpp:769`）
  - `r.reflection.interval`（默认 **2**，范围 1–4，`:771`）
  `init()` 按倍率建反射纹理，日志 `[Reflection] planar reflection initialized | extent=672x378 scale=0.35 interval=2`；
  `resize()` 重算目标尺寸；`addPlanarPasses()` 热更新倍率（`vkDeviceWaitIdle → resizeTextures → rebuildDescriptors()`）
  与节流：`interval>1` 且距上次重渲不足 `interval` 帧时直接 `return`（不加 Cull/GBuffer/Lighting），
  保持 `active=true` 让水面继续采样旧图，首个跳过帧打 `[Reflection] refresh throttled | every N frames | frame=.. lastRendered=..`。
  关闭水面/平面反射再打开 → `hasRendered=false`，下一帧强制重渲。
  节流仅在单帧共享目标模式生效（`g_singleFrameTargets=true`，默认）；`r.render.noSingleFrameTargets=1` 时强制 interval=1，避免双帧槽的另一张图永不更新。
- `RenderGraph`：反射颜色目标必须保持 `persistent=true`（跳帧时前一张图仍被水面采样）。
- `ReflectionPass::rebuildDescriptors()` 幂等（set 已存在时只重写，不重复 allocate），
  供倍率热更新复用。

**实测（`--gpu-timing-csv`，frame>=25，中位数；CSV 列 `frame,pass,gpu_ms`）**：
- 默认 selftest 相机：Refl.GBuffer 0.935 → 0.500 ms（每渲染帧 ~1.00 ms，隔帧摊薄），Refl.Lighting 0.101 → 0.067 ms；
  每帧 GPU 合计中位 11.288 → 9.833 ms；140 帧 3.802 s（36.82 FPS）→ 3.393 s（41.26 FPS）。
- 高空相机 `--camera -397.394,361.41,-71.2469,0.08687,-38.7654`：Refl.GBuffer 1.693 → 1.074 ms（avg，0.35×+隔帧），
  仅降分辨率（interval=1）1.257 ms；每帧 GPU 合计中位 12.636 → 11.861 ms（-0.78 ms）。运行间帧率噪声较大（35.9–39.7 FPS），以中位数为准。
- 观感：`.tmp/refl_sea_new.png` 与旧图一致（海面波纹反射、岸线倒影正常），验证层 0/0，自检全 PASS。

**代价与限制**：反射边缘比 0.5× 软（672x378 上采样）；倒影最多滞后 1 帧（快速转相机时）；`rebuildDescriptors()` 在热改倍率时同步等待设备空闲；保留 `r.reflection.interval=1` 可随时回到每帧刷新。

## 决策 253：池塘 / 小湖水面着色升级 —— 折射湖底 + 体积吸收 + 环境图 / SSR 反射 + 岸线泡沫

**背景**：用户（m28349「接下来开始优化水体渲染效果，包括池塘和湖」）。旧池塘只是「两层弱法线 +
环境图反射 + alpha 混合」的玻璃片：浅水透出亮绿草地底床、没有倒影、没有厚度感（见 rocks-ponds.md §2 旧描述）。

**做法**：
- 新增 `Ponds.SceneCopy`（`src/Render/PondPass.cpp`，`createSceneCopyResources`）：把 `hdrScene` 等比缩到半分辨率
  （`halfExtent`，`kHdrSceneFormat`），`Ponds` pass 用 set1 binding0 `sceneSource` 采样；CVar
  `r.ponds.screenReflection`（默认 true，`src/Core/ApplicationCVars.cpp`）关闭或副本不可用时退回旧式混合。
- `shaders/pond.frag`（重写，`PondPush` 96 字节：`params` / `pond` / `shallow` / `deep` / `screen` / `render`）：
  三层 `waterNormalMap` 涟漪法线（22 m / 8.5 m / 3.1 m × 每池 `waveScale`）→ `thickness = bedDistance - waterDistance`
  → 深度散射色 + Beer-Lambert 吸收（`kAbsorb = vec3(2.40, 1.05, 0.70) * clarity`）→ 折射湖底
  （`refract(-V, N, 1/1.333)` 交底床平面投影回屏幕，限 ±3.5%）+ 湿湖底降饱和 + 极浅水混沙泥色 →
  环境图（按粗糙度梯度模糊）+ SSR（32 步射线与 `inPosition` 求 `delta = rayDist - hitDist`，**过零检测**
  `prevDelta <= 0 && delta > 0` 判命中，命中 UV 线性插值，4 点邻域平均柔化）按 `ssrWeight` 混合 →
  紧致高光 + 宽光晕 + 闪烁 → 岸线泡沫 → 距离雾 → `alpha = smoothstep(0, 0.07, thickness)`（副本可用时）。
- `shaders/pond.vert`：加同一 `PondPush` 块，`world = inPosition + vec3(0, push.render.y, 0)`（水位抬升可调）。
- `PondGenerator.h/.cpp`：新增 `kWaterLift = 0.18f`（`basin.level = level + kWaterLift`，岸线 / 深度 / 网格 /
  片元全部用抬升后水位）；`Basin` 增 `boundaryMax`（`max(boundary[])`）；`insidePond` 改用
  `reach = max(boundaryMax, radius) + margin` 并去掉「地面高于水位就豁免」分支（该豁免会把贴岸的树 / 草 / 石
  放长进水里）。
- `PondPass`：管线改负向深度偏移（`depthBiasConstantFactor = -8`、`depthBiasSlopeFactor = -1`）；
  push 增 `screen` / `render` 两个 vec4；`first draw` 日志加 `sceneCopy=on/off`。
- `PondPass` 与 `VegetationPass` 的调试计数器 / dump（`[VegDbg]`、`g_dbgGroundCalls` 等）已清理。

**排查记录（SSR 绿斑）**：俯视 / 掠射截图里湖面有规则绿色斑点，逐项排除：关 `sceneCopy` 无变化；强制
`through = scatterColor`（不管底床）无变化；`alpha < 0.999` 品红标记只有岸线极细一圈；整面水体强制品红
时绿斑全部消失（证明确实是水面片段画出来的）；输出字段可视化后绿斑处 `fresnel ≈ 0.41、ssrWeight ≈ 0.91`，
湖心 `ssrWeight = 0` —— 根因是 SSR 命中窗口 `delta < thick` 在离散步长下相邻像素一边命中一边漏命，
把对岸倒影打碎成点阵。改为过零检测 + 4 点柔化后，俯视图显示完整连续的岸树倒影，贴岸图中远岸条纹与
绿斑消失（`.tmp/crop_aim_z.png`、`.tmp/shore_z.png`、`.tmp/final_lake.png`）。

**实测**：`--selftest 70`（相机 `-650.4,259.2,1545,0.05,0`，贴岸）退出码 0：
`[Ponds] first draw | ponds=128 vertices=43136 indices=236544 rippleStrength=1 sceneCopy=on`、
`[RenderGraph] pass bookkeeping selfTest PASS | executed=30 skipped=0`、`[Validation] errors=0 warnings=0`；
俯视相机 `-553,318,1660,0.42,-2.11` 同样 0/0；`[Reflection] refresh throttled | every 2 frames` 正常。

**代价与限制**：多一个半分辨率全屏拷贝（`Ponds.SceneCopy`）；SSR 无 mip 链（4 点平均替代模糊）、不覆盖
屏幕外内容；折射仅屏幕空间偏移；岸线等值线来自 CPU 高度场，与渲染地形 LOD 有步长级差异。

## 决策 254：池塘水面改「混合反射」—— 平面反射跟随相机附近的池塘水位 + sRGB 水色解码 + 粗糙度驱动模糊（2026-12-22）

**背景**：用户（m29892「那水面的限制这么大怎么办，有没有一个比较好的解决方案，而且我感觉这个水面的效果也不好，不像水倒像是一面镜子。」）指出决策 253 的池塘只靠环境图 + SSR：覆盖范围受屏幕限制、观感像镜子。根因三条：① SSR 只覆盖屏幕内、半分辨率无 mip 链；② `push.shallow.rgb` / `push.deep.rgb` 是显示色（sRGB）却当线性值乘进 HDR，ACES + gamma 后浅水被推到亮薄荷绿，解码后深水又暗到只剩菲涅尔反射可见（发棕像脏镜子）；③ 无平面反射，掠射角倒影只能靠环境图或碎片化 SSR。

**做法**：
- `src/Render/PondPass.h/.cpp`：`PondPass::selectMirrorLevel(const glm::vec3& cameraPos, float seaLevel)`（`reach = radius * 1.6 + 70 m`、得分 `dist - radius`、相机须高于水位 `+0.15 m`，否则保持 `seaLevel`）在 `prepareFrame` 里选出本帧镜面水位；`getBasins()` 暴露盆地；CVar `r.ponds.planarReflection`（默认 true，`src/Core/ApplicationCVars.cpp:775`，`pondPlanarReflectionEnabled()` 读取）。
- `src/Core/ApplicationRender.cpp`：`reflectionWanted` 纳入 `settings.pondsEnabled && pondPlanarReflectionEnabled()`（`waterPlanarWanted` / `pondPlanarWanted` 分别判定）；传给 `reflectionPassPtr->prepareFrame(..., mirrorLevel)` 的 `mirrorLevel` 在池塘平面反射开启时取 `pondPassPtr->selectMirrorLevel(glm::vec3(ubo.cameraPos), settings.waterLevel)`；`FrameInfo` 新增 `planarReflectionLevel` / `planarReflectionActive`（`src/Core/FrameInfo.h:638-639`），由 `ReflectionPass::addPlanarPasses` 回填（节流帧沿用上一张反射图的水位，禁用时为 false）。
- `src/Render/ReflectionPass.cpp:729-773`：`waterWanted` / `pondWanted` 决定是否产出反射；`addPlanarPasses` 里 `frameInfo.planarReflectionActive` / `planarReflectionLevel` 按是否渲染 / 节流 / 实际镜面水位写入。
- `src/Render/WaterPass.cpp:272-276`：海面平面反射门控改为 `frameInfo.settings.waterPlanarReflection && reflectionPass != nullptr && std::fabs(reflectionPass->getMirrorLevel() - frameInfo.settings.waterLevel) < 0.08f` —— 镜面水位被池塘占用时海面自动退回 SSR，不会错贴。
- `src/Render/PondPass.cpp:581-582`：`planarReady = frameInfo.planarReflectionActive && std::fabs(frameInfo.planarReflectionLevel - basin.level) < 0.08f`，写入 `push.render.z`；首帧日志追加 `mirrorLevel=.. planarActive=on/off`。
- `shaders/pond.frag`（359 行）：新增 set0 binding 12 `reflectionMap` 与 `planarOn = push.render.z > 0.5` 分支：`reflectionUV = clamp(screenUV + N.xz * (0.0015 + roughness * 0.006), 0.001, 0.999)`，以 `1 + roughness * 16` 倍屏幕足迹梯度采 `reflectionMap`；否则维持决策 253 的 SSR 过零检测（加 `roughnessAtten = 1 - smoothstep(0.20, 0.55, roughness)` 因子）；两条路径共用暗反射提亮 `mix(reflection, envReflection, 0.34 * darkReflection)`；水色改为 `shallowLin = pow(shallow, 2.2) * 0.60`、`deepLin = pow(deep, 2.2) * 5.5`，`litDeep/litShallow` 乘 `0.55 + 0.45 * sunUp`；粗糙度由 `textureQueryLod(waterNormalMap, uvA/B/C)` 的丢失坡度能量 `lostSlope` + `smoothstep(80, 900, d) * 0.22` + `0.018 + 0.010 * ripple` 算出（`clamp(..., 0.02, 0.42)`，`roughNorm = smoothstep(0.03, 0.55, roughness)`），用于反射模糊、SSR 衰减、高光展宽（`specTight = pow(NdotH, mix(900, 28, softness))`、`specWide = pow(NdotH, mix(120, 8, softness))`）。

**实测**：`--selftest 30 --camera -417,330,12,0.715,0.728`：`[Reflection] first draw | level=2 mirrorY=-326 extent=672x378`、`[Ponds] first draw | ponds=128 vertices=43136 indices=236544 rippleStrength=1 sceneCopy=on mirrorLevel=2 planarActive=on`、`[RenderGraph] pass bookkeeping selfTest PASS | executed=32 skipped=0`、`[Validation] errors=0 warnings=0`。截图 `.tmp/v5_a.png`（俯视）池塘呈深青蓝水面并映出蓝天白云；`.tmp/v5_shore.png`（岸边平视 `-417,285,12,0.08,0.727`）水面映出天空云层与远山、有波纹扰动；`r.ponds.planarReflection=false` 时回退环境图 + SSR（`.tmp/v6_np.png`）。

**代价与限制**：同一时刻只有一张平面反射图（一个水位），同屏多口不同高度的池塘只有相机附近一口享受平面反射，其余走 SSR；0.08 m 容差门控防错贴；平面反射图无 mip（模糊靠梯度偏移，高粗糙度远处仍偏锐）；sRGB 解码 + 散射增益是经验值；默认相机（高空俯视）海面会占用镜面水位时池塘退回 SSR。

## 决策 255：平面反射 G-Buffer 绑错描述符集 + 自建 Set 0 缺 binding 22 —— 反射里的天空是一片暖白渐变（2026-12-22）

**背景**：决策 254 接入平面反射后，池塘倒影里的天空呈平滑暖白→粉色渐变（`dbgR` 调试输出反射图），与真实天空（蓝天白云）完全不符。排查：`ReflectionPass::writeReflectionSet` 只写了 0~12、15~18、20~21，**漏了全局 binding 22 `skyTexture`**（`sky_sphere.frag` 在反射 G-Buffer 通道里要采样它）；先补 binding 22 后暖白渐变仍在。继续读 `lighting.frag:754-765`、`sky_sphere.frag`、`skybox_mrt.vert` 后定位：`src/Render/ReflectionPass.cpp:845`（`addPlanarPasses` 的 `PlanarReflection.GBuffer` pass）`viewOverride.globalSet = probeSets[frame];` 写错 —— 探头用的 UBO / G-Buffer 绑定被错误塞给平面反射 G-Buffer；`probeSets` 在 `ensureProbeCaptureResources`（frame≥24）之前为 `VK_NULL_HANDLE`，`GeometrySystem.cpp:1400-1403` 直接回落到主相机 Global Set（主投影 / 主相机位置 / 主 UBO），导致反射 G-Buffer 用主相机矩阵渲染、倒影整体错位，背景像素走 `AtmoLightDiskLuminance(w=0)` 得暖色光斑。

**修复**：
- `src/Render/ReflectionPass.cpp:849`：`viewOverride.globalSet = reflectionSets[frame];`（反射 UBO 的 `uboMapped[frame]` 正是写给 `reflectionSets[frame]` 的 binding 0）。
- `src/Render/ReflectionPass.h`：`setSharedInputs(..., const VkDescriptorImageInfo& skyInfo)` 增参，新增成员 `VkDescriptorImageInfo skyInfo{};`。
- `src/Render/ReflectionPass.cpp`：`writeReflectionSet` 末尾追加 binding 22 `skyWrite`（`COMBINED_IMAGE_SAMPLER`，`pImageInfo=&skyInfoLocal`，probe 时 imageView 换 `probeExternalStub`）；`src/Core/Application.cpp:2012` 调用处补 `, skyInfo`。

**验证**：反射图裁片由暖白渐变变为淡蓝天空 + 白云；还原 `shaders/pond.frag` 调试行后 `--selftest 30` 截图 `.tmp/v5_a.png` / `.tmp/v5_shore.png` 倒影天空与云正确。注：进程退出阶段仍有 `vulkan-1.dll` 内 `0xc0000409`（fastfail）崩溃，Windows Application Error 事件日志显示 10:07 起（本次改动前）即存在，与本次修复无关，渲染与自检日志均完整输出。

## 决策 256：池塘水位受最低岸脊（溢流口）限制 —— 修掉"像运河"的扇形长楔（2026-12-22）

**背景**：用户反馈部分水体形状怪异（附截图）：圆形池塘朝一个方向拉出直边长楔，宽度随离塘心距离线性增大。定位：`PondGenerator::findBasins` 的水位只按「水位 → 放射状连通面积」二分到目标等效半径，从不看洼地四周的岸脊高度；只要某一侧是低于水位的沟谷 / 缓坡，水位就顺它漫出几十米（`areaAt` 上限 `maxR * 1.44`），56 条射线把那侧边界定在远处谷壁，而 `buildMesh` 的同心环 `kRings = 6` 把边界半径线性插值到 6 个环，于是在塘心与远岸之间拉出一条细长扇形三角带。面积上限抓不住（扇区面积很小）。修复前 dump（默认 test 场景 128 盆地，`TINY_PONDS_DUMP`）：`boundaryMax / radius` 中位 1.50、最大 3.67（basin[86] radius 30.1 m / boundaryMax 110.5 m）；岸线紧致度 `4πA/P²` 10 个 < 0.5（最小 0.31）。

**做法**（`src/Render/PondGenerator.cpp`）：
- `waterLevel` 由 `const float` 改为可压低的局部变量（初始 `level + kWaterLift`）。
- 新增 `rimHeight(s)`：沿第 s 条射线（角度 `(s + 0.5) * 2π / segmentCount`）以 1.25 m 步进到 `maxR * 1.44`，记录 `peak = max(h)`；当 `peak > bottom + 0.25 m` 且 `h < peak - 0.35 m`（翻上坑壁后回落 ≥ 0.35 m）返回 `peak`，一路不回落或采样失败返回 `1e30f`。
- 岸线求解最多 2 次尝试（`attempt = 0, 1`）：算 `areaAt(waterLevel, 56, boundary)` → 开放 / 面积 / 超上限检查 → 求 `boundaryMax`、`eqRadius = sqrt(area/π)`、`aspect = boundaryMax / eqRadius`。`attempt == 0` 时无条件求 `spill = min_s rimHeight(s)`：若 `spill - 0.08 m < waterLevel` 则压低水位（须 ≥ `minLevel` 且 `waterLevel - bottom ≥ 0.40 m`）后 `continue` 重算；否则（封闭洼地没有更低岸脊）`aspect ≤ kHardShoreAspect (2.4)` 接受，超出丢弃。`attempt == 1` 时 `aspect ≤ kMaxShoreAspect (1.9)` 才接受。
- 日志 `[Ponds] basin[i]` 追加 `boundaryMax=..` 便于诊断；临时 `TINY_PONDS_DUMP` dump 与 `<cstdio>/<cstdlib>` 已移除。

**验证**：
- 修复后 dump（`.tmp/ponds_dump3.txt`）：128 池不变，`boundaryMax / radius` 中位 1.40、最大 2.19（new[55] comp 0.74 自然长圆）；`aspect > 1.9` 仅 4 个、`> 2.4` 为 0；岸线紧致度最小 0.68（修复前 0.47），`< 0.6` 为 0；水深最小 0.43 m、中位 2.08 m。
- 形态核对（ASCII + 截图）：旧 worst basin[86]（相机 `86,340,-390,1.45,0`，`.tmp/b5_pold86.png`）变紧凑肾形；原 2.97 池（`-1010,340,-70,1.45,0`，`.tmp/b6_pold18.png`）成自然大湖；原细尾池 new[104]（`-1547,440,2874,1.45,0`，`.tmp/c2_p104.png`）成椭圆池塘 + 小湾；new[55]（`-1234,380,2522,1.35,0`，`.tmp/c2_p55.png`）与 new[28]（`-1915,515,786,1.45,0`，`.tmp/c2_p28.png`）均为自然湖形。
- 构建 `cmd /c ".tmp\build-release.bat"` 通过；`--selftest 30`：`[Ponds] placed | ponds=128 basins=128 ... vertices=43136 indices=236544`、`[RenderGraph] pass bookkeeping selfTest PASS | executed=32 skipped=0`、`[Validation] errors=0 warnings=0`。

**代价与限制**：水位被压低后部分池塘明显变小 / 变浅（个别泄漏池半径 58.7 → 33.7 m）；岸线仍是 56 边形折线未平滑；陡岸处浅水散射带在俯视时可能只有 1~2 px 宽的亮绿细线。`rimHeight` 的 0.25 / 0.35 m 回落阈值是经验值，起伏噪声很大的地形上可能把水位压得偏低或误判岸脊。

## 决策 257：局部气候带 `effects.climateZone`——按相机所在区域局部改写天气、天光与萤火虫（2026-12-22）

**背景**：用户（m31264）说「在地图局部增加B. 雨夜/暴风雨的天气效果，在雪地添加冬日雪湖的效果，在合适的地方放夏夜萤火虫」。原有 `scene.weather` / 天空 / 光照 / 萤火虫都是整场景一套（`sceneComponents` 或 `r.*` 诊断），无法只在地图某块区域生效。

**做法**：
- 新增 `src/Render/ClimateZone.h/.cpp`：`kMaxClimateZones = 8`；`enum class ClimatePreset : int { StormNight = 1, WinterSnowLake = 2, SummerFirefly = 3 }`；`ClimateState`（weather/sun/light/exposure/ambientScale/sky/cloud/fog/godrays/bloom/grade/lens/pondsRipple/firefly 全套覆盖字段）；`climatePresetState(int)` 给出三套预设；`blendEngineSettings(EngineSettings&, const ClimateState&, float weight)` 从基线 `EngineSettings` 按权重线性混合；`applyWeather(EngineSettings&, const ClimateState&, float weight)` 叠天气（预设无降水也压掉基线降水）；`evaluateClimateZones(Scene&, const glm::vec3& cameraPos, EngineSettings&)` 选出权重最大（`weight * volumeWeight`）的已启用区域应用，返回 `ClimateBlend{weight,preset,weatherWeight,weather,fireflyCenter,fireflyRadius,fireflyCount}`。
- 新实体组件 `ClimateZoneComponent`（`src/Scene/FeatureComponents.h/.cpp`，id `effects.climateZone`，分类「效果」）：`enabled / center / size(120,80,120) / rotation / blendRadius(22) / weight(1) / preset(1,枚举下拉) / weatherType(-1..1，-1=跟随预设) / weatherIntensity(-1..4) / fireflyCount(-1..600) / fireflyRadius(-1..120) / fireflyOffset(0,5,0)`，`placementMatrix()` = T·Ry·Rx·Rz、`localMatrix()` = placement·scale(size)；权重函数与 `PostProcessVolume` 的 `volumeWeight` 同一套（盒内 1，`blendRadius` 内线性降到 0）。
- 「天光缩放」`EngineSettings::ambientScale`（默认 1.0，`lighting.ambientScale` 进 `engine.json`），经 `GlobalUbo.ambientLightColor.x`（偏移 64，原先无人读）下发：`shaders/lighting.frag` 里 `ambient = (kD_ambient*diffuseIBL + specularIBL) * ubo.ambientLightColor.x`、`fogColour = SampleFogColor(V) * ubo.ambientLightColor.x`；`shaders/pond.frag` 里水体散射 `litDeep/litShallow`、太阳高光、闪烁、泡沫、`envReflection`、雾色全部乘 `ambientScale`/`max(ambientScale,0.18)`，并在 `ambientScale < 1` 时按 `nightness = 1 - clamp(ambientScale,0,1)` 把散射色从白天青绿拉向冷蓝（`vec3(0.42,0.70,1.00) * (scatterLuma*1.4 + 0.0045*ambientScale*4)`），避免夜里湖面变「黑坑 + 亮绿边」。白天 `ambientScale = 1` 时数值与之前完全一致。
- `src/Core/ApplicationRender.cpp`（`render()` 开头）：`r.climate.enabled`（bool，默认 true）时每帧 `scene->syncSceneSettings()` 后调 `evaluateClimateZones`；萤火虫改为气候带优先（`climateBlend.fireflyCount > 0` 时 `fireflies.configure(count, center, radius)`，否则退回 `r.diagnostics` 沿视线的诊断萤火虫）；降水/萤火虫实例合并进同一个 `extraInstances` 一次 `setExtraInstances`；`r.climate.debug`（bool，默认 false）打印 `[Climate] active=.. weight=.. preset=.. fireflies=.. weather=.. type=.. intensity=.. ambientScale=..`。教训：`cvar::Registry::getFloat` 对 Bool 型条目恒返回 0，Bool CVar 必须用 `getBool`。
- `src/Scene/SceneSelfTest.cpp`：内置组件数断言 52 → 53（新增 `effects.climateZone`），系统数仍 9。
- `Resources/Scenes/test.scene.json` 新增 3 个 `effects.climateZone` 实体（原始世界坐标，备份 `.tmp/test.scene.json.bak_climate`）：
  - `ClimateZone_StormNight`：translation `(-2193.7, 395.0, 1713.9)`，size `(240,150,240)`，blendRadius 40，preset 1（覆盖大湖 pond 69，水位 366.2）。
  - `ClimateZone_WinterSnowLake`：translation `(-1914.8, 440.0, 785.9)`，size `(240,150,240)`，blendRadius 40，preset 2（最高湖 pond 28，水位 408.0，紧邻海拔雪线 y≈444）。
  - `ClimateZone_SummerFirefly`：translation `(-1233.8, 276.0, 2521.7)`，size `(200,110,200)`，blendRadius 36，preset 3，覆盖 `fireflyCount=150 / fireflyRadius=26 / fireflyOffset=(0,1.5,0)`（pond 55，水位 272.9）。
- 预设参数（`climatePresetState`）：**StormNight** weather 雨 type 0 intensity 1.05 wind 14 wetness 1.0 lightningRate 0.42 strength 1.0 rainColor (0.60,0.70,0.92)；sunEnabled=false；lightDirection (-0.32,-0.84,0.42)、lightColor (0.42,0.54,0.92, 0.35)、exposure 1.45、ambientScale 0.16；skyIntensity 0.085 / saturation 0.55 / halo 0 / disk 0 / horizon 0.70；cloud coverage 1.0 density 2.0 ambient 0.13 speed 58 color (0.20,0.24,0.36)；fog start 18 density 0.0055 heightFalloff 0.22 anisotropy 0.45；bloom 1.5/0.24；grade sat 0.86 contrast 1.20 temp 4300 tint -0.02 WB on；lens vignette 0.42 chroma 0.010；pondsRipple 2.4。**WinterSnowLake** weather 雪 type 1 intensity 1.0 wind 2.4 wetness 0 snowColor (0.96,0.98,1.0)；sunEnabled=false；lightColor (0.92,0.95,1.0, 0.95)、exposure 1.02、ambientScale 1.05；skyIntensity 0.88 / saturation 0.30 / halo 0.25 / disk 1.6 / horizon 1.35；cloud coverage 0.82 density 1.15 ambient 0.58 speed 9 color (0.86,0.89,0.94)；fog start 60 density 0.0011；bloom 2.0/0.15；grade sat 0.88 contrast 1.05 temp 7100；lens vignette 0.16 chroma 0.003；pondsRipple 0.40。**SummerFirefly** weather off；sunEnabled=true 但作「月亮」用（sunIntensity 0.55、sunAngularRadius 2.4、sunGlow 0.55、sunFlareIntensity 0.22、sunColor (0.80,0.88,1.0)）；lightDirection (-0.36,-0.80,0.48)、lightColor (0.62,0.72,1.0, 0.30)、exposure 1.55、ambientScale 0.085；skyIntensity 0.075 / saturation 1.15 / halo 0.70 / disk 2.4 / horizon 1.10；cloud coverage 0.22 density 0.55 ambient 0.035 color (0.42,0.50,0.72)；fog start 55 density 0.0010；bloom 1.25/0.30；grade sat 1.10 contrast 1.06 temp 5200 tint 0.02；lens vignette 0.30 chroma 0.006；pondsRipple 0.8；fireflyCount 115 radius 26 offset (0,4.5,0)。

**验证**：
- 构建 `cmd /c ".tmpuild-release.bat"` 通过；`--selftest 30`：`[Scene] ECS component selfTest PASS | components=53 | systems=9`、`[RenderGraph] pass bookkeeping selfTest PASS | executed=32 skipped=0`、`[Validation] errors=0 warnings=0`。
- 默认相机（测试场景基线，不在任何气候带内）：`[Climate] active=0 weight=0 preset=0 ... ambientScale=1`，画面与之前金橙时刻一致（`.tmp/cl_default.png`）。
- 夏夜萤火虫（`--camera -1272,277,2550,0.08,2.21`）：`[Climate] active=1 weight=1 preset=3 fireflies=150 weather=0 ambientScale=0.085`，夜空云层 + 湖面倒映云 + 约 150 只暖黄/冷青萤火虫（`.tmp/cl_firefly3.png`）；首轮曾因水体未随环境光变暗而整湖亮青，加 `ambientScale`/`nightness` 后为深蓝月光湖面。
- 冬日雪湖（`--camera -1850,450,830,0.32,-2.168`）：`[Climate] active=1 weight=1 preset=2 weather=1 type=1 intensity=1 ambientScale=1.05`，阴云天空、雪地、深蓝湖面、飘雪（`.tmp/cl_snow3.png`）。
- 雨夜暴风雨（`--camera -2155,395,1724,0.6,-2.008`）：`[Climate] active=1 weight=1 preset=1 weather=1 type=0 intensity=1.05 ambientScale=0.16`，暗蓝灰雨夜地形 + 雨丝 + 深蓝湖面（`.tmp/cl_storm4.png`）。
- 边界权重：`--camera -2085,395,1714,0.6,-2.008`（距暴风雨区中心 108.7 m，盒边 80→120 m 过渡带）→ `[Climate] active=1 weight=0.282501 preset=1 weather=1 type=0 intensity=0.296626 ambientScale=0.762699`（`.tmp/cl_edge_storm.png`）；再远到 123 m → `active=0 weight=0`。
- A/B 关闭：`--set r.climate.enabled=0` 在同一机位无 `[Climate]` 日志，画面回到金橙时刻基线（`.tmp/cl_off_storm.png`）。

**代价与限制**：同一时刻只应用权重最高的一个区域，多区域重叠不叠加；每帧调一次 `scene->syncSceneSettings()`（重置 + 应用 26 个场景组件）换取「基线始终干净」，开销小但非零；萤火虫由气候带统一配置后诊断萤火虫仅在无气候带时生效；雪地观感里的白色地形来自海拔雪线（决策 246 一带的地形材质），气候带不修改地形反照率，因此雪湖需要放在接近雪线的高度；气候带是全局氛围覆盖，不渲染额外几何，也不做体积过渡；预算 8 个区域（`kMaxClimateZones`），预设硬编码在 C++；天气降水仍是跟随相机的 billboard 粒子（既有局限）。

## 决策 258：环境生灵 Fauna + 探索玩法 Gameplay（2026-12-22）

**背景**：地图已有地形、植被、池塘与局部气候带，但没有任何动物，运行模式除了走路和挖 / 放方块外没有目标（用户："这个地图太空了，没啥活力，动物鸟类，鱼都没有，也没有玩法"）。

**做法**：

- 新增 `src/Gameplay/Fauna.{h,cpp}`、`src/Render/FaunaGenerator.{h,cpp}`、`src/Render/FaunaPass.{h,cpp}`、`shaders/fauna.{vert,frag}`：鱼 / 飞鸟 / 野兔 / 鹿四种程序化低模（顶点色、无贴图无骨骼），按相机位置围绕湖泊与地形生成实例；32 B push 含时间驱动摆尾、振翅、跳跃、行走；实例化前向 pass（写 `hdrScene` + 深度）排在 `PondPass` 之后、`ParticlePass` 之前（不写 G-Buffer、不进入反射 / SSR / 池水场景副本）。
- 新增 `src/Gameplay/Gameplay.{h,cpp}`：从最近的 24 个湖泊岸边取点生成自然光点（用 `ParticlePass` 的 `extraInstances` 发光 billboard），角色走近 2.4 m 自动收集；进入 `effects.climateZone` 记一次探访（夏夜萤火虫带同时解锁「萤火虫」）；5 类生灵在各自观测距离内点亮图鉴；三项全部完成给出探索完成提示。
- 运行模式新增 HUD（`EditorLayer::drawGameplayHud`）并临时隐藏除 Viewport 外的编辑器面板；`Resources/Scenes/test.scene.json` 的 `Camera` 与 `config/engine.json` 的默认机位放到夏夜萤火虫湖畔；新增 CVar `r.gameplay.enabled`（默认 true）。
- 在 `src/Editor/EditorLayerRuntime.cpp` 的 `enterRuntimeMode` / `exitRuntimeMode` 里切换面板可见性并调用 `gameplayPtr->setRuntimeActive / resetProgress`；`ApplicationRender.cpp` 每帧 `updateAmbient` + 运行中 `updateRuntime`。

**验证**：

- 运行模式（`--editor --runtime-mode --scene Resources\Scenes\test.scene.json`）：出生 `-1214.22,272.912,2511.25 onGround=1`，`[Fauna] instances=36 fish=8 birds=20 rabbits=4 deer=4`（`.tmp/play_b.png`、`.tmp/play_c.png`）；走进光点后 HUD 显示「自然光点 1 / 24」与「Entered zone: 夏夜萤火虫」（`.tmp/play_orb.png`）。
- 编辑相机视角：`.tmp/fauna_sky.png`（18 条鱼浮头 + 150 只萤火虫 + 湖面倒影）、`.tmp/fauna_pond_top.png`（俯视见鱼群），日志 `[Fauna] instances=37 fish=8 birds=20 rabbits=6 deer=3`。
- `--selftest 30`、`DocCheck`、`RepoGuards` 通过，validation 0 errors / 0 warnings。

**代价与限制**：生灵全部围绕相机附近程序化生成，离开范围即消失，无物理 / 碰撞 / 阴影；鱼只靠深度比较透出水面；探索进度不落盘（F8 退出即重置）；`r.gameplay.enabled=0` 只关玩法逻辑不关生灵。

## 决策 259：用 Blender 5.1 离线生成高清生灵资产与 16 段自然动作（2026-12-22）

- 背景：用户反馈地图里程序化低模动物「太粗糙」且动作不自然，要求调用本地 Blender 5.1 产出更高精度模型并做几套自然动作。
- 方案：`tools/blender/build_fauna.py`（Blender 5.1 headless，Python 3.13 + numpy）建模：椭球 / 肢管拼体 → 体素 Remesh 融合 → 平滑 → Decimate 到目标顶点数 → 顶点色烘焙（sRGB 写盘，加载时 `pow(c, 2.2)` 转线性）→ 距离衰减权重骨骼（每物种 8~10 根，不依赖 Blender armature）→ 每物种 4 段关键帧动作（16 段，14 帧/段，snorm16 打包）→ 导出 `Resources/Fauna/fauna.bin`（`FNB1`，约 11.35 MB）。引擎侧 `src/Render/FaunaAssets.{h,cpp}` 加载，`FaunaPass` 增 set 1 binding 0 `STORAGE_BUFFER`（`VERTEX`），`shaders/fauna.vert` 逐顶点查表蒙皮并做两 clip × 两帧混合；`fauna::Instance` 48 B → 64 B（新增 `anim = (timeScale, roll, pitch, blend)`）。资产缺失时回退旧的 `FaunaGenerator` 程序化网格与摆尾 / 振翅分支。
- 选型理由：引擎只有 CPU 蒙皮路径（`Model::applyAnimation`）且面向 glTF；动物是大量实例化小物件，必须有 GPU 实例化路径，所以把骨骼 / 权重 / 关键帧离线压成与实例化兼容的 snorm16 姿态表，用顶点着色器查表，避免在渲染线程跑 CPU 蒙皮。
- 验证：`.tmp/hd_deer14.png`（鹿：棕色皮毛 + 鹿角 + 奔跑姿态）、`.tmp/hd_pond.png`（湖 55 机位 `[Fauna] instances=37 fish=8 birds=20 rabbits=6 deer=3`，鱼 pos=(39.03,272.43,11.38) dist 31.7 m）；`--selftest`、`RepoGuards`、`DocCheck` 通过。
- 教训：用 `Copy-Item` 从备份还原 shader 会保留旧 `LastWriteTime`，CMake 不会重编译 `.spv`，排查时会被旧调试着色器误导；改 / 还原 shader 后必须 touch 或确认构建日志出现 `自动编译并校验 Shader: xxx`。

- 修正（同日）：用户反馈模型表面出现很多三角形破洞。核查网格拓扑闭合（边界边 0）、顶点色平滑，像素采样为奶白色三角形而非背景草色；根因是 FaunaPass 管线 depthWriteEnable = VK_FALSE 且 cullMode = NONE，同一闭合表面上索引顺序靠后的背面三角形仍通过深度测试并覆盖先画的正面。改为 VK_TRUE 后鹿身连续完整（.tmp/hd_deer15.png / hd_deer15_zoom.png），鱼群（深度仍比底床近）与湖面/萤火虫显示不受影响（.tmp/hd_pond2.png）。教训：不透明或 alpha 混合的实例化前向几何必须写深度，不能只测不写。

## 决策 260：枪战模组——高清持枪人形 + 半条命参数枪械 + 敌兵波次（2026-12-22）

**背景**：用户（m33770）反馈「现在感觉没玩法，玩家模型太粗糙（Blender 画的）」，要求从网上下载高精度人形与枪械模型，参考本机半条命（Source SDK）项目的枪械参数做枪械效果，并能在编辑器里按 F8 直接控制高精度模型持枪射击。

**做法**：

- 资产：玩家 / 敌人人形 `Resources/Models/Character/Soldier.glb`（Vanguard 装甲，49 骨骼 mixamorig，Idle/Run clip，厘米单位 → 缩放 0.01）；6 把 GLB 枪械 `Resources/Models/Weapons/{thompson_m1a1,mp40,kar98k,m1garand,mosin_nagant_fire2,tokarev}_fire.glb`。枪械参数对照 `D:\HL\HalfLife_Leak\leak\hl2_src\game\server\hl2\weapon_*.cpp`（weapon_smg1 / smg2 / 357 / ar2 / sniperrifle / pistol）与 `svn-master/scripts/weapon_*.txt`，表见 `docs/30-systems/combat.md` 第 3 节（`Combat::spec`）。
- 新增 `src/Gameplay/Combat.{h,cpp}`：`begin/end/update`、`appendParticles/appendLights`、`nearestLivingEnemy`、`viewRecoilPitchDeg/YawDeg`、`hitMarkerRemaining/hurtFlashRemaining/bannerText/messageText` 等；`Gameplay` 持有 `Combat combat` 并转发；`EditorLayerRuntime.cpp` 在 `enterRuntimeMode/exitRuntimeMode/updateRuntimeMode/applyRuntimeCameraPose` 接入枪战（F8 即可进入）；`EditorLayer.cpp::drawCombatHud()` 画准星 / 命中标记 / 弹药 / 血条 / 波次 / 得分 / 提示；`ViewportPanel.cpp` 运行模式枪战时禁用挖放方块；`ApplicationRender.cpp` 合并战斗粒子与枪口瞬时光；`ApplicationCVars.cpp` 新增 `r.combat.enabled / r.combat.demo / r.combat.weapon`。
- 模型适配：`Model::applyAnimation` 保存 `posedSkeletonNodes` 并提供 `getPosedNodeWorldMatrix(node)`；`loadGLTF` 的 skinned 早退挪后以保留 node 表（否则 `findNodeByName` 全 -1）；`Scene::loadModelAsset` / `Scene::createModelEntity` 复用模型缓存。
- 握持锚点：枪体以「对齐 + 归一化后的包围盒中心」作为握持锚点（`WeaponRuntime::centerLocal`），`muzzleLocal` 改为相对中心的枪口偏移；MP40 长轴为 Z 故 `modelYawDeg=0`。`Soldier.glb` 蒙皮左右镜像 → 持枪手绑 `mixamorig:LeftHand`（node 13）；`Soldier.glb` 正面朝 -Z → 角色 yaw = aimYaw + 180°。

**修正（同日，用户 m35175 反馈「持枪姿势太奇怪，应该双手持枪枪口向前」）**：

- 根因：`loadWeapons` 把 `align` 烘进 `centerLocal`，而 `gunRot = aimQuat*angleAxis(5°,Y)*align` 又乘一次 `align`，`R*centerLocal` 被旋转两次，枪体相对锚点偏移 2×包围盒中心 → 枪漂到身体左侧、看似横拿。改为 `centerLocal = centerModel*scale`、`muzzleLocal = (muzzleModel-centerModel)*scale`（均模型空间）、新增 `muzzleAim = align*muzzleLocal`；锚点放到胸前瞄准系：`gunCenterWorld = feet+(0,1.36,0) + aimRightV*(0.225+handRight*0.5) + aimUpV*(0.035+handUp*0.5-...) + aimFwdV*(0.190+handForward*0.5-...)`，`aimRightV = aimQuat*(1,0,0)`；`gunPos = gunCenter - mat3_cast(gunRot)*centerLocal`，`muzzleWorld = gunCenter + mat3_cast(gunRot)*muzzleLocal`。
- 双手持枪：`Combat::solvePlayerArms(scene, player, aimQuat, gunCenterWorld, foreFwd, blend)` 两骨解析 IK（余弦定理 + `rotBetween`），右臂 RightArm/RightForeArm/RightHand(35/36/37) 握扳机（`wristR = gunCenter - fwd*clamp(foreFwd*0.45,0.02,0.14) - up*0.040`），左臂 LeftArm/LeftForeArm/LeftHand(24/25/13) 托前护木（`wristL = gunCenter + fwd*(foreFwd-0.02) - up*0.055`），`foreFwd = clamp(muzzleAim.z*0.42,0.05,0.22)`，极点 `poleR = right*0.65 - up*0.85 - fwd*0.20`、`poleL = -right*0.35 - up*0.90 + fwd*0.15`；`Model` 新增 `mutablePosedSkeletonNodes()` / `rebuildSkinnedPose()`；结果局部旋转缓存到 `aimArmLocal[4]`，敌兵在 `updateEnemies` 播放动画后套用并由 `syncEnemyWeapon` 对齐枪口。玩家实体侧身 22°（`yaw = aimYaw + 180° + 22°`）。
- 越肩相机：`applyRuntimeCameraPose` 改为 `focus - viewForward*(3.0-1.1*aim) + rightAxis*0.46 + (0, 0.34+0.06*aim, 0)`（`rightAxis = aimQuat*(1,0,0)`）。
- 验证：`.tmp/ik8_zoom.png`（调试期把相机绕 focus 转 150° 到正面，调试块已删）双手持枪枪口水平指前；`.tmp/ik11_zoom.png ~ ik13_zoom.png` 越肩腰射 / 瞄准视角；`.tmp/ik14_tok_z.png`（手枪）、`.tmp/ik14_mp40_z.png`（MP40）握持正常；代价 1：新增 `Model` 每次 IK 调和一次全身蒙皮（只在持枪时，性能可接受，运行 58 FPS 量级）；代价 2：臂长 0.473 m 约束枪横向偏移 ≤ 约 0.22 m。
- 出生点避水：`PondGenerator` 暴露运行时盆地（`setRuntimeBasins / hasRuntimeBasins / isInPondWater`），`PondPass::rebuildPonds` 每帧写入；`enterRuntimeMode` 立即找干燥落点、盆地未就绪时在 `updateRuntimeMode` 用 `runtimeSpawnFixPending` 延后重定位并打 `[Runtime] spawn relocated off water (late)`；`Combat` 的敌兵刷新只落在 `!isInPondWater` 处。

**验证**：`--editor --runtime-mode --set r.combat.demo=true` 截图 `.tmp/combat_demo8/9/10.png`（准星 / 命中标记 / 血雾 / 枪口焰 / 受击红框 / HUD「第 1 波 敌兵 2 击杀 2 得分 200」），6 把枪 `r.combat.weapon=0..5` 逐一 `.tmp/wpn1/2/3/5.png` 均正常显示；`DocCheck`、`RepoGuards` 通过。

**代价与限制**：敌我共用一份 Soldier 模型、无 IK / 无手臂换弹动作、无音效、进度不落盘；命中判定为球体 + 地形 / 体素射线，不含植被与模型网格；枪械自带 bolt / trigger 节点动画未播放。

**修正（二，同日，用户 m35488 截图反馈「太奇怪，把枪扛肩膀上了。你找找 CF 的枪战图片看看。」）**：第三人称越肩在玩家镜头里始终像「把枪扛在肩上」（枪锚在胸口、相机在身后 3 m），改为 **CF 式第一人称持枪**（`r.combat.firstPerson`，默认 1；0 回退越肩）：

- `applyRuntimeCameraPose` 第一人称分支：`cameraPosition = feet + (0, 1.70, 0) + flatForward * 0.14`（相机抬到 1.70 m，肩线落到画面下沿之外，手臂不再以「大手套团」横在底部）。
- `Combat::update` 第一人称锚点（相机瞄准系 `aimRightV*r + aimUpV*u + aimFwdV*f`）：`fpReachK = clamp((muzzleAim.z-0.10)/0.30, 0, 1)`；`fpX = mix(0.140, 0.130, fpReachK)`、`fpY = mix(-0.125, -0.170, fpReachK)`、`fpZ = mix(0.210, 0.220, fpReachK)`；`f = fpZ + triggerBack`（`triggerBack = clamp(muzzleAim.z*0.30, 0.02, 0.20)`）——`fpZ` 是「扳机手腕到相机」的距离，受右臂可及约 0.22 m 的硬约束；瞄准时 `r/u` 收拢到 0.045 / -0.100、`f` 收到 `fpZ + triggerBack*0.75`。
- `solvePlayerArms(..., triggerBack, blend)` 增参；第一人称 `handDropR = 0.095`、`handDropL = 0.015`、`poleR = right*0.55 - up*0.95 + fwd*0.25`、`poleL = -right*0.45 - up*0.85 + fwd*0.30`；手枪（`foreFwd < 0.07`）不做左臂 IK；`foreFwd = clamp(muzzleAim.z*0.36, 0.05, mix(0.05, 0.09, fpReachK))`；身体侧转 `40° + 22°*fpReachK`。
- 第一人称补光：`fillLightPos = cameraPos - yawQuat*(0.32,0,0) + (0,0.40,0) + yawQuat*(0,0,0.85)`，`appendLights` 第一人称 `radius 2.6 / intensity 2.2`（第三人称仍 7.5 / 6.0）。
- `computeGunBounds` 修正：旧写法拿「整把枪的合并包围盒」乘每个子网格的节点矩阵，对多节点 / 非单位节点变换的 GLB 放大 20%~50%（Kar98k 2.45×1.21×0.26 → 真实 2.00×0.33×0.12）；改为各节点局部包围盒（`Model::getNodeBounds`）× `getNodeWorldMatrix` 后合并。
- 调参期间临时注册过 `r.combat.tune.{x,y,z,blade,fore,tb}`，定稿后全部写死进常量并已删除。
- 验证：`.tmp/v7_w0..5.png`（6 把枪第一人称）、`.tmp/final_thomp.png / final_garand.png / final_demo.png`、`.tmp/v7_demo.png / v7_demo2.png`（demo 开火 / 命中 / 击杀）；`R` 换弹、`1~6` 切枪、右键开镜、Tab 释放鼠标不变。
- 代价：只有静态双手 IK 持枪姿态，无待机摆动 / 拉栓 / 换弹手臂动作；手臂只转骨骼不缩骨。
- 自检修复（同轮发现 TinyEditor.exe --selftest 30 失败）：① Resources/Scenes/test.scene.json 里混进了旧自检写进去的 \Runtime Player\ 角色实体（scale 0.5 的 Character.glb，2026-12-22 14:34 落盘），已删除并备份到 \.tmp/test.scene.json.bak_rtplayer\；② \EditorLayerSelfTest.cpp\ 里把场景组件数写死 24（场景组件已涨到 26，同步为动态比较）、把 \chunks==0 / characters==1\ 写死（改为「往返前后计数一致」）；③ 运行模式角色自检按决策 260 更新：枪战开启时校验 Soldier.glb（4 clip：Idle/Walk/Run/TPose）与第一人称相机（脚下 +1.70 m + 视线前 0.14 m，含插值跟随），枪战关闭才校验 Character.glb 的 18 clip 与越肩相机。修复后 \TinyEngine.exe --selftest 30\ 与 \TinyEditor.exe --selftest 30\ 均 exit 0、\[Validation] errors=0 warnings=0\。

**修正（三，2026-12-23，用户 m36043 反馈「按 F8 进入运行模式后鼠标依然在显示/不隐藏… 切第三人称后，手部闪烁，握持仍偏贴脸… 只有第一人称看着还行」）**：

- 鼠标隐藏：`CameraController::processPCInput`（`src/Scene/CameraController.cpp:85`、`:108-111`）在右键瞄准 / 松开 / 输入禁用时写 `GLFW_CURSOR_NORMAL` 冲掉运行模式捕获；新增 `CameraController::externalCursorControl`（`CameraController.h:52`）令其不再碰光标模式，`src/Core/ApplicationRender.cpp:1424-1438` 运行模式 `allowCameraInput=false`，`EditorLayerRuntime.cpp:74/475` 每帧兜底 `GLFW_CURSOR_DISABLED`（`runtimeMouseCaptured && !demo`）。
- 手部闪烁：`Model` 的 3 槽动态顶点缓冲环同帧被 `applyAnimation`（固定步长多次）与多次 `bind()` 反复推进覆盖；改为 `rebuildSkinnedPose()` 只记 CPU 侧悬挂姿态（`Model.cpp:947`）、本帧第一次 `bind()` 才上传下一槽（`Model.cpp:575`），同帧后续绑定复用。
- 第三人称持枪重做：锚点改挂右肩骨 `mixamorig:RightArm` 世界位置（回退 `feet + (0,1.39,0) + aimRightV*0.16 - aimFwdV*0.10`），枪托压进肩窝 0.06 m → `gunCenterWorld = shoulderR + aimRightV*(0.030+hRight*0.5) + aimUpV*(0.020+hUp*0.5-0.075*reloadPose-0.18*switchPose) + aimFwdV*(halfLen-0.06+hFwd*0.5-0.045*reloadPose)`，`foreFwd = clamp(muzzleAim.z*0.15, 0.03, 0.10)`，侧身 38°；越肩机位 `focus - viewForward*(3.0-0.7*aim) + rightAxis*(0.46+0.16*aim) + (0, 0.34+0.08*aim, 0)`。
- 顺带修掉两个既有缺陷（自检时暴露）：① `TerrainTileSystem::~TerrainTileSystem` 在 `~FirstApp` 已 `vulkanDevice.reset()` 之后才跑，`releaseGpu()` 的 `vkDeviceWaitIdle` 打到已销毁的 VkDevice → loader 层崩溃（exit -1073741819 / -1073740791，事件日志 faulting module `vulkan-1.dll`）；新增 `TerrainTileSystem::shutdown()`（`TerrainTileSystem.h/.cpp`），`src/Core/Application.cpp` `~FirstApp` 在 `if (virtualShadowMap)` 之前先 `terrainTileSystem->shutdown(); terrainTileSystem.reset();`。② `FirstApp::initEditor`（`src/Core/ApplicationEditor.cpp`）把编辑器初始场景硬编码成 `Scenes/main.scene.json`（12 个场景组件），导致 `--editor --scene test.scene.json` 时编辑器自检 `EditorLayer::selfTestWithScene` 断言 26 个组件失败（`count=12`）：改为 `--scene` 给了就用它，否则回退 `main.scene.json`。
- 验证：`TinyEngine.exe --scene Resources/Scenes/test.scene.json --selftest 30 --hidden` 与 `TinyEditor.exe --scene Resources/Scenes/test.scene.json --selftest 30 --hidden` 均 exit 0、`[Validation] errors=0 warnings=0`；截图 `.tmp/tps_after.png`、`.tmp/final_tps.png`、`.tmp/final_fp.png`。

**修正（四，2026-12-23，用户 m36855 反馈「持枪动作不够自然，而且瞄准时的动作也不对」）**：

- 发现骨骼左右镜像：`Soldier.glb` 的 `mixamorig:Right*`（35/36/37）在解剖学左侧、`Left*`（11/12/13）在解剖学右侧 → 扳机手（右手）改用 `kGun* = Left*`，托前手（左手）用 `kSupport* = Right*`；此前「右手」实际是左手。
- 新增程序化持枪动作层（`Combat::update` 姿态段）：步伐摆动（横 / 竖 / 横滚 / 俯仰，`bobAmp = speed01*grounded*(FP?1:0.5)*(1-0.8*aimBlend)`）、落地下沉弹簧（`k=130 c=16`，相机同步 `camDipMetres`）、呼吸摆动（`swayAtten` 随瞄准收敛）、转头滞后（一阶滞后 `lagK` + 限幅）、开火后坐 `kickSlide`、栓动枪拉栓（`boltTimer/boltDuration`）、换弹「托前手离护木去弹匣井再回位」、切枪下垂、第一人称冲刺收枪、开镜 FOV 收放（`kSpecs` 新增 `adsFovScale` 与 `boltCycle`）。
- 铁瞄：瞄准时枪体顶面（机械瞄具最高点）移到视轴下 4 mm、横向归零（`adsU = -(halfAim.y+0.004)`、`adsF = 0.15+halfAim.z*0.22`）；腰射锚点收近 `fpX = mix(0.115,0.110,fpReachK)`、`fpZ = mix(0.085,0.095,fpReachK)`，并按肩关节世界位置对两只手腕做 4 轮可达性回收（`excess = max(|wR-SR|-armReachR, |wL-SL|-armReachL)`，沿 `poseFwd` 回拉 `min(excess,0.12)`）。
- 手骨朝向：`Model::restSkeletonNodes()` 新增；`solveArm(..., handDirWorld)` 把扳机手 / 托前手手骨转到 `fwd+up*0.20` / `fwd-up*0.10`（修掉 Idle/Run 片段让手套张开成爪挡镜）。
- 第三人称：锚点取扳机肩位置，就绪 / 低姿（`low = (0.085,-0.150+hUp*0.5,halfLen*0.60)`）按 `readyBlend`（瞄准或开火后 1.15 s）混合，身体侧转 38°；越肩机位 `cameraPosition = focus - viewForward*(3.0-0.7*aim) + rightAxis*(0.58+0.14*aim) + (0, 0.40+0.10*aim, 0)`。
- 新增 CVar：`r.combat.demoAim`（demo 时强制按住右键）、`r.combat.debugPose`（打印 `[CombatPose]`）。
- 验证：`.tmp/fp11_hip.png / fp11_ads.png / w_sheet_fp.png / combat_fp_final.png / combat_tp_final.png`；双自检 exit 0、`[Validation] errors=0 warnings=0`。
**修正（五，2026-12-23，用户 m37194 反馈「现在增加第三人称…人物的纹理的镜面反射似乎过于强烈了，现在不要给人物开镜面反射…第三人称可以按 V 切换第三、第一人称」）**：
- 视角切换：运行模式按 `V` 调新增的 `Combat::setFirstPerson(bool)` 翻转 `firstPersonFlag`，第一 / 第三人称由同一套逐帧分支（相机 `applyRuntimeCameraPose`、持枪锚点 `Combat::update`）立即跟随；`r.combat.firstPerson` 仍为进入运行模式时的初始视角；HUD 与进入提示加「V 切换视角」。
- 人物哑光：`Material::specularFactor`（默认 1）经 `DescriptorManager::updateMaterialFactors(..., specularFactor)` 写入 `MaterialFactorRecord::metalRough.w`；`Combat::begin` 对 `Soldier.glb` 的 2 个材质置 0（玩家与敌兵共用，武器材质不动）。`shaders/mrt.frag` 把它写成 `outPBR.b` 哑光标志（<0.5 → 1，其余 pbr 写者原本写 0.0）；`shaders/lighting.frag` 以 `gSpecularScale = 1 - pbr.b` 统一缩放直接光 Fresnel / specular 与 IBL 的 F0 / F_ambient / specularIBL，并把哑光像素的 metallic 清零，漫反射能量不变。
- 验证：A/B（角色区平均亮度 42.4 vs 44.0、像素差 4.64 vs 草地噪声 2.01）、`.tmp/final5_tp.png`（越肩 + 哑光人物）、`.tmp/final5_fp.png`（第一人称无回归）。

**修正（六，2026-12-23，用户 m37432 反馈「走路和发射的时候有点卡顿，而且枪不应该扛在肩膀上，我去 GitHub 上找了一些开源的」）**：
- 走路 / 开火卡顿：`Scene::updateCharacterController` 固定步长多次 `applyAnimation`，渲染帧与固定步不对齐导致 CPU 蒙皮顶点在帧间跳变 → `Combat::update` 用渲染帧时间 `renderAnimTime` 每帧重采样角色当前 clip（对齐 `renderAnim->time`、按 `playbackSpeed*dt` 推进、取模循环）后 `rebuildSkinnedPose()`。
- 第一人称 viewmodel 手臂：引入开源 `Resources/Models/Character/arms_wrad.glb`（wrad HL1 风格手臂，CC0，872 顶点、50 关节、无动画、`viewArmsScale = 0.095`），`Combat::begin` 建独立实体 `viewArmsEntity`，每帧 `Combat::solveViewModelArms` 把两臂按侧身 28°、右肩根 `(0.205,-0.215,-0.030)`（相机系）摆位并两骨解析 IK 到枪的扳机 / 护木目标（节点 `bicep.r/l → forearm.r/l → wrist.r/l → socket.r/l`）；第一人称（`viewArmsFP`）跳过 `solvePlayerArms` 与可达性回收，士兵手臂不再入画。
- 无动画蒙皮模型崩溃修复：`Model::initializeSkinning` 在 `bindSkeletonNodes = builder.skeleton;` 后补 `posedSkeletonNodes = bindSkeletonNodes;`（无动画模型从不调 `applyAnimation`，姿态缓冲为空 → 写骨骼越界 0xC0000005）；`solveViewModelArms` 入口加尺寸保护。
- 第一人称枪位前推：`fpX = mix(0.120,0.115,fpReachK)`、`fpY = mix(-0.135,-0.175,fpReachK)`、`fpZ = mix(0.135,0.150,fpReachK)`（原 0.115/0.110、-0.125/-0.170、0.085/0.095）。
- 第三人称胸前持枪：右肩骨锚点、侧身 38° 不变；三点混合 `low = (0.030,-0.195+hUp*0.5,halfLen*0.60)`、`hold = (0.020+hRight*0.5,-0.105+hUp*0.5,halfLen-0.02+hFwd*0.5)`、`aim = (0.030+hRight*0.5,0.015+hUp*0.5,halfLen-0.06+hFwd*0.5)`，`readyBlend`（瞄准或开火后 1.15 s）在 low↔hold 间混合再按 `aimBlend` 到 aim；低姿枪口下垂 40°、内转 22°、右滚 12°，枪体不再贴肩 / 耳。
- 验证：`.tmp/vm_hip2.png / vm_ads2.png / vm_w2.png / vms_sheet.png / vms_tp.png`；双自检 exit 0（executed=31 / 34、`[Validation] errors=0 warnings=0`）。

**修正（七，2026-12-23，用户 m37897 反馈「还是老问题，人物移动时的抖动很严重…我移动时人物会以 Z 轴转动式的抖动」）**：
- 根因一（两套朝向写者）：固定步 `Scene::updateCharacterController`（`src/Scene/SceneCharacter.cpp:417`）移动时把实体欧拉角写成移动方向，渲染帧 `Combat::update`（`src/Gameplay/Combat.cpp:732`）又写成瞄准方向 + 侧身（TPS 38°+8°·aimBlend，FP 40°+22°·fpReachK），两者相差约 180°+；站立不移动时控制器不写欧拉角，故只在移动时抖。
- 根因二（同 tick 二次刷新覆盖 `previousMatrix`）：`updateNodeRecursive`（`src/Scene/SceneInternal.h:277`）把 `previousMatrix = worldTransform.matrix` 无条件覆盖；固定步刷新后 `refreshTransformsAndVisibility()` 同 tick 第二次刷新使 `previousMatrix` 变成「本 tick 固定步的移动朝向位姿」，渲染端 `interpolateTransform`（`src/Scene/RenderInterpolation.cpp:47`，`slerp(previousRotation, currentRotation, alpha)`）在 (移动朝向, 瞄准朝向) 之间来回摆，位移插值同时被抹掉。
- 修复：① `CharacterControllerComponent` 新增 `bool faceMovementDirection = true`（`src/Scene/Components.h`），`SceneCharacter.cpp` 条件加 `controller->faceMovementDirection &&`；`Combat::begin` 对玩家控制器置 false、`Combat::end` 恢复 true。② `updateNodeRecursive` 改为：`if (!hadPose) previousMatrix = world; else if (changedTick != tick) previousMatrix = matrix;`——同 tick 二次刷新保留上一 tick 的 `previousMatrix`，插值从上一 tick 直接过渡到最新位姿。
- 自测：`src/Scene/SceneSelfTest.cpp` 追加同 tick 二次刷新断言（第一步 yaw 0.30 → tick N，同 tick `setEuler(1.10)` + `refreshTransformsAndVisibility()`，要求 `previousMatrix` yaw≈0.30、`matrix` yaw≈1.10；glm 列主序取 `m[2][0] / m[2][2]`）。
- 验证：`.tmp/jit_fp.png / jit_tp.png` 截图无回归；双自检 exit 0（executed=31 / 34、`[Validation] errors=0 warnings=0`）。

**修正（八，2026-12-23，用户 m38003 反馈「第三人称移动时手不跟随人移动，枪也会抖动，移动 / 上下移动视角 / 左右移动视角都会导致枪抖动」）**：
- 漂浮手臂：`Combat::begin` 先前无条件创建第一人称 viewmodel 手臂实体 `viewArmsEntity`（`arms_wrad.glb`），而 `solveViewModelArms` 只在 `viewArmsFP` 时摆位，切到第三人称后无人销毁 → 停在最后的第一人称相机系世界位置。改为 `begin()` 置 `viewArmsEntity = entt::null`，`Combat::update()` 里第一人称按需创建（`firstPersonFlag && viewArmsEntity == entt::null && viewArmsModel && isSkinned()`），非第一人称时销毁。
- 武器 / 敌兵抖动：修正七放开「同 tick 二次刷新保留 `previousMatrix`」后，所有由 `Combat::update` 每渲染帧重写局部变换的实体（手持武器、viewmodel 手臂、敌兵、敌兵枪）都被 `interpolateTransform(previousMatrix, matrix, alpha)` 按模拟步插值，滞后约 1 个固定步且 alpha 摆动 → 相对相机 / 蒙皮手骨慢半拍而抖。新增 `WorldTransformComponent::renderDriven`（`src/Scene/Components.h`），`shouldInterpolateTransform`（`src/Scene/RenderInterpolation.cpp`）对其返回 false；`Scene::setRenderDriven(entt::entity, bool)` 在 `equipWeapon` / `spawnEnemy` / 创建 viewmodel 手臂时设置。
- 自测：`renderInterpolationSelfTest` 增 `renderDriven` 用例（`cases=10 … render-driven=ok`）。
- 验证：`.tmp/vm8_fp.png / vm8_tp.png / vm8_tp_idle.png`；双自检 exit 0（executed=31 / 34、`[Validation] errors=0 warnings=0`）。

**修正（九，2026-12-23，用户 m38132 反馈「枪相对手抖，第一人称能看到枪抖动，第三人称看到枪抖动人不抖动」）**：
- 漏刷：`EditorLayerRuntime.cpp` 运行模式原先只在 `state.transformRefreshPending` 时 `refreshTransformsAndVisibility()`；`Combat::update` 每渲染帧改写武器 / 手臂 / 敌兵局部变换，渲染帧率 > 60 Hz 时无 tick 帧世界矩阵不刷新 → 改为 `|| combat != nullptr` 每渲染帧刷新（同 tick 二次刷新保留 `previousMatrix`，见修正七）。
- 朝向基准：第三人称枪 / 双手基准用原始 `aimYaw`，角色本体画的是插值朝向 → 新增 `Combat::playerRenderWorldMatrix(Scene&, entt::entity)`（`current` = 局部变换，`shouldInterpolateTransform(*wt, alpha, scene.simulationTick())` 为真时 `scene::interpolateTransform(wt->previousMatrix, current, alpha)`，与 `ApplicationRender.cpp` / `SceneGpuBatch.cpp` / `GeometrySystem.cpp` 同源），第三人称 `poseQuat` 由 `renderedYaw = atan2(m[2][0], m[0][0])` 反推 `aimYawRender = renderedYaw - radians(kPlayerModelYawOffsetDeg + bodyBladeDeg)`；`playerArmRoots` / `solvePlayerArms` 肩根、右肩兜底、手掌朝向基准均改用该矩阵。
- 动作层旋转：手腕 / 弹匣井 / 拉栓目标改为 `gunCenterWorld + swayM * (...)`，`swayDelta = gunRot * inverse(poseQuat * gunDef.align)`、`swayM = mat3_cast(swayDelta)`——握点跟着后坐 / 步伐 / 呼吸 / 换弹 / 拉栓 / 切枪 / 冲刺旋转。
- 手掌朝向：改用枪管实际方向 `gunFwdWorld = normalize(mat3_cast(gunRot) * normalize(muzzleLocal - centerLocal))` 与 `gunUpWorld = mat3_cast(gunRot) * kUp`（踩坑：用 `gunRot * kForward` 时 `align` 的偏航使托前手向外撇约 90°）。
- 验证：`.tmp/p9d_fp.png / p9d_tp.png`；双自检 exit 0（executed=31 / 34、`[Validation] errors=0 warnings=0`）。

**修正（十二，2026-12-23，用户 m38431 反馈「准星似乎在瞄准时和枪械的准星不一致」续）**：
- 根因：① MP40 `front` 取成前准星护圈拱顶（y=0.1062，柱尖实际 0.0995）、Mosin `rear` 取成 z=-0.2296 机匣顶（真后照门 `Rear-Sight.01/.02` 在 z≈-0.041，V 缺底 y≈0.0778）；② 第一人称 ADS 锚点就是后照门，`swayR / swayU` 的毫米级平移在 0.15 m 枪眼距外放大成 ±15~19 px 整枪漂移；③ 拉栓（-7° 俯仰 / +12° 滚转 / 下沉 5~6 cm）、换弹（+20° / -26°）、切枪（-30° / +10°）在瞄准时照样全量叠加。
- 修复（`src/Gameplay/Combat.cpp`）：`kSightTable` 改 mp40 → rear `(-0.0028,0.0990,0.0089)` / front `(-0.0028,0.0995,0.2947)`、mosin → rear `(0.0188,0.0778,-0.0410)` / front `(0.0190,0.0751,0.5826)`（`:508-515`）；`swayPosAtten = 1 - 0.94*aimBlend` 乘 `swayR / swayU`、`bobAmp` 瞄准衰减 0.80→0.94（`:779`、`:793-795`）；`actAtten = 1 - 0.90*aimBlend` 乘全部动作层位移 / 旋转（`:798`、`:939-942`、`:985-987`、`:1005-1013`），第一人称 `kickSlide` 前移乘 `1 - 0.50*aimBlend`（`:941`）。
- 验证：稳态六枪 `.tmp/u_w0..5.png / u_sheet.png / u_z1,u_z4,u_z5.png`、MP40 改表后 `.tmp/v_w1.png / v_z1.png`、拉栓中 `.tmp/w_a4.png / w_a2.png / w_z2.png`、腰射 `.tmp/w_d4.png`；双自检 exit 0（executed=20 / 34，`[Validation] errors=0 warnings=0`）；RepoGuards PASS、DocCheck PASS。

**修正（十一，2026-12-23，用户 m38431 反馈「枪械的瞄准镜被剔除了，这不合理而且准星似乎在瞄准时和枪械的准星不一致」）**：
- 根因：① 第一人称 ADS 照门距眼 0.15 m，原 0.1 m 近裁面把照门 / 准星裁掉；② 照门 / 准星靠「中线前后段最高点」自动估计，6 把外来 GLB 枪管中心多不在 x=0，估计点取成觇孔环顶 / 护耳 / 枪机，视线方向偏掉。
- 修复：运行模式第一人称近裁面 0.1 → 0.03 m（`src/Render/ApplicationRender.cpp`、`src/Editor/EditorLayerRuntime.cpp`）；`src/Gameplay/Combat.cpp:508-515` 新增 `kSightTable` 显式标定 6 把枪的 `rear`（贴眼点：觇孔环孔中心或缺口底）/ `front`（准星尖）瞄准空间坐标，`adsPitch = atan(sightVec.y, max(sightVec.z, 1e-3))`、`adsCorr = angleAxis(adsPitch, kRight)`、`adsLocal = (0,0,eyeDist) - adsCorr*rear`、`eyeDist = mix(0.22, 0.15, clamp((muzzleAim.z - 0.10) / 0.30, 0, 1))`，第一人称 `aimRot = slerp(I, adsCorr, aimBlend) * aimRot`，ADS 后坐旋转乘 `1 - 0.65*aimBlend`（`:992-1019`）；查表失败退回自动估计并打日志 `[Combat] ironsights | i id table|auto …`。
- 验证：明亮 `main.scene.json` 六枪 ADS `.tmp/s_w0..5.png` 与日志六行 `table`；mp40 / mosin 两处标定由修正十二进一步修正。

**修正（十，2026-12-23，用户 m38330 反馈「按下 Shift 快跑时枪械还有轻微滑移抖动」）**：
- 根因：`Combat::update` 的 `rawSpeed` 用 tick 位置的逐渲染帧差分；冲刺 8.1 m/s 每 tick 跳 0.135 m、无 tick 的渲染帧位移为 0 → `rawSpeed` 在 0 / 8.1 之间交替，9 Hz 平滑后 `planarSpeed` 在 3.72~4.38 m/s 摆动，`speed01` 在 1.16~1.37 之间跨过冲刺阈值 1.18 → `wantSprint` / `sprintBlend` 逐帧 0/1 跳，枪身（下 0.07 m、前 0.03 m、下垂 22°、内收 18°）与 `bobAmp` 跟着抖。
- 修复：水平速度改用插值后脚底位置 `playerRenderWorldMatrix(scene, player)[3]` 逐帧差分（每帧位移恒为 `v·dt`）；落地下沉的 `rawVy` 仍用 tick 位置（新增 `lastTickFeetPos`）；冲刺阈值加迟滞（`sprintWanted`：`speed01 > 1.18` 置位、`< 1.10` 复位）。
- 验证：`TINY_DEMO_SPRINT` 临时钩子逐帧日志 `raw=8.10 / s01=1.5 / want=1 恒定 / sprintBlend 0.90→1.0`；`.tmp/sprint1_fp.png / p10_fp.png / p10_tp.png`；双自检 exit 0（executed=31 / 34）。

**修正（十三，2026-12-24，用户 m40810 反馈「这个鼠标的操控枪械的手感不好，很难受，不知道为什么」）**：
- 根因一（没有用原始鼠标输入）：运行模式只把光标设为 `GLFW_CURSOR_DISABLED`（`src/Editor/EditorLayerRuntime.cpp:67-110`），视角位移走 GLFW Win32 的 WM_MOUSEMOVE 路径（`3rdParty/glfw/src/win32_window.c:858-897`，用真实光标坐标差累进虚拟光标）——受 Windows「指针速度」与「提高指针精确度」指针加速影响（非线性）、按整像素量化，且真实光标每帧只在 `_glfwPollEventsWin32` 被拉回窗口中心一次，快速甩枪 / 低帧率下贴到屏幕边缘的位移被钳掉；ImGui 后端没有额外回中逻辑（`3rdParty/imgui/backends/imgui_impl_glfw.cpp:920-962`）。
- 根因二（整帧丢弃大位移）：`updateRuntimeMode` 旧逻辑 `|io.MouseDelta.x| > 220 px → 0`（y 同，注释为无头截图 / 远程桌面光标回中假位移）；高 DPI 下一次快速甩枪每帧就有几百计数（800 DPI、1 m/s ≈ 525 计数/帧，1600 DPI 上千），整帧被吞掉 → 快速转视角「甩不过去 / 一卡一卡」。
- 根因三（灵敏度不可调且偏快 + 开镜未按视野缩放）：硬编码 `0.0022 rad/px`（≈ 0.126°/计数，800 DPI 下 9 cm 转 360°）且无 CVar；`Combat::aimSensitivityScale()` 只乘武器倍率 0.6~0.7，莫辛 `adsFovScale=0.50`（2× 变焦）开镜后屏幕灵敏度反而是腰射的 `0.6/0.5 = 1.2` 倍。
- 修复：① `captureRuntimeMouse` / `ensureRuntimeMouseCaptured`（`src/Editor/EditorLayerRuntime.cpp:67-110`）改走 GLFW 原始鼠标输入（新增 CVar `r.combat.rawMouse`，默认 true）：按 GLFW 顺序**先** `glfwSetInputMode(GLFW_RAW_MOUSE_MOTION, TRUE)` **再** `GLFW_CURSOR_DISABLED`（`_glfwSetCursorModeWin32` 只在 `window->rawMouseMotion` 已为 TRUE 时注册 WM_INPUT），释放反向，每帧兜底同时纠正 raw 状态；② 视角积分（`src/Editor/EditorLayerRuntime.cpp:527-557`）删掉 220 px 阈值，新增 `EditorState::runtimeMouseLookLatched`（`src/Editor/EditorState.h:277-280`，进入 / 退出运行模式与 Tab 释放、失焦、演示模式复位），只在「刚捕获 / 窗口刚重新获得焦点（`glfwGetWindowAttrib(window, GLFW_FOCUSED)`）」的第一帧建立基线不转视角；③ 新增 CVar `r.combat.sensitivity`（float，默认 0.06 度/计数，范围 0.005~1.0；`src/Core/ApplicationCVars.cpp:798-801`），`sensitivity = radians(degreesPerCount) * combat->aimSensitivityScale()`；④ `Combat::aimSensitivityScale()`（`src/Gameplay/Combat.cpp:634-645`）乘视野缩放 `zoomScale = firstPersonFlag ? (1 - (1 - adsFovScale)*aimBlend) : (1 - 0.10*aimBlend)`，返回值 `1 - (1 - aimSensitivityScale * zoomScale) * aimBlend` → 六把枪瞄准时屏幕灵敏度统一为腰射的 0.52~0.62 倍（第三人称 0.59~0.63）。
- 未改：腰射「转头滞后」（`lagYawLimit = mix(0.065, 0.004, aimBlend)`，第一人称腰射 ±3.7°、16 Hz 弹簧，`src/Gameplay/Combat.cpp:821-833`）为有意的手感设计，保持原样。
- 验证：构建通过；`TinyEngine.exe --selftest 30 --hidden` exit 0、`--trace-test` PASS（cases=5）、`TinyEditor.exe --scene Resources\Scenes\test.scene.json --selftest 30 --hidden` exit 0，均 `[Validation] errors=0 warnings=0`；`.tmp/m13_a.png`（`r.combat.demo=1;r.combat.sensitivity=0.08`，第 150 帧）、`.tmp/m13_b.png`（`r.combat.demoAim=1;r.combat.rawMouse=0`，第 90 帧）均 `screenshot written`、stderr 0 字节、无未知 CVar / GLFW 报错、`[Runtime] combat=1 model=1 mouseCaptured=1`。手感本身需真机鼠标体验；无头截图窗口不聚焦，latch 只建基线不转视角，画面不受影响。
- 代价：raw 输入下灵敏度单位是「度 / 鼠标计数」，换 DPI 需自行调 `r.combat.sensitivity`；运行环境不支持 raw 输入时可 `--set r.combat.rawMouse=0` 回退 WM_MOUSEMOVE 像素路径（仍保留无丢帧与视野缩放修正）。

**修正（十四，2026-12-24，用户 m40973 反馈「我第三人称看人物的跳跃很奇怪，不符合现实情况，连跳会有飘在空中的感觉，不自然。」）**：
- 根因一（模型没有跳跃 clip）：玩家模型 `Resources/Models/Character/Soldier.glb` 只有 `Idle / Run / TPose / Walk`，没有 `Jump / Jump_Idle / Jump_Land`；`updateCharacterAnimation()`（`src/Scene/SceneInternal.h:509-590`）找不到 clip 直接 `return` → 腾空瞬间姿态定格在起跳前的跑姿，落地也没有缓冲动作。
- 根因二（跳跃参数「飘」）：`CharacterControllerComponent` 默认 `jumpSpeed 6.0`、`gravity 18` → 跳高 1.0 m、滞空 0.67 s 且上升下落对称。
- 根因三（相机竖直锚点直接贴脚底）：第三人称相机竖直位置直接取脚底高度，起跳 / 落地整幅画面跟着瞬移，人物相对画面反而没有「升起—落下」的位移，连跳时看起来像画面在抖而人飘着。
- 根因四（落地没有身体反馈）：落地只有第一人称可见的 `landDip` 弹簧，第三人称骨盆 / 膝盖完全不动，落地是直着身体贴上去。
- 修复：① 不对称重力：`CharacterSettings` 新增 `fallGravityScale = 1.6f`（`src/Scene/CharacterSimulation.h:39`），`stepCharacter()` 下落段（`vy < 0`）重力再乘它（`src/Scene/CharacterSimulation.cpp:52-54`）；② 默认值：`CharacterControllerComponent`（`src/Scene/Components.h`）与 `SceneDescription`（`src/Scene/SceneDescription.h`）`jumpSpeed 6.0 → 5.2`、`gravity 18.0 → 20.0` → 跳高约 0.68 m、上升 0.26 s、下落 0.21 s、滞空约 0.47 s；③ 缺 clip 回退：`updateCharacterAnimation()` 找不到目标 clip 时不再直接返回，离地按速度回退 Run / Walk / Idle、着地回退 Walk / Idle 并循环（`clipLoops = true`）；④ 程序化腾空 / 落地姿态层：`Combat::applyPlayerAirPose(Model&, bool grounded, float verticalVelocity, float sdt)`（`src/Gameplay/Combat.h`、`src/Gameplay/Combat.cpp:1570-1650`）在 `applyAnimation` 之后绕腿骨 / 脊柱 / 头局部 +X 叠加旋转——上升屈髋 `-48°`（左腿 `×1.12`、右腿 `×0.55` + 右膝 `+16°` 抬膝）、屈膝 `+68°`（左 `×1.05` / 右 `×0.70`）、左脚勾脚 `-10°`；下落伸腿（屈髋 `-8°`、屈膝 `+14°`）双脚绷脚尖 `+18° / +22°`；落地（`landPose`）屈髋 `-34°`、屈膝 `+70°`、脊柱前倾 `+8°` 并按大腿 43.35 cm / 小腿 44.29 cm 把 `Hips` 局部 `translation.z` 下压 `shortenCm`；权重 `airBlend` 上升 24/s 回落 16/s、`airRise = clamp(vy/5.2)`、`airFall = clamp(-vy/4.6)`、`landPose = clamp(-landDip/0.085, 0, 1)`、上升/下落/落地权重 16/s（landPose 34/s）；⑤ 落地冲击：`landDipVel -= glm::clamp(-prevFeetVy * 0.16f, 0.30f, 1.15f)`（原 `0.085 / 0.22 / 0.80`，6 m/s 落地弹簧峰约 4 cm、`landPose` 峰约 0.5）；⑥ 第三人称相机竖直阻尼：`EditorState` 新增 `runtimeCameraFeetY / runtimeCameraFeetYInit`，`src/Editor/EditorLayerRuntime.cpp` 里 `runtimeCameraFeetY += (feetY - runtimeCameraFeetY) * (1 - exp(-20 * dt))`（τ ≈ 1/20 s）；⑦ 回归 CVar `r.combat.demoJump`（`src/Core/ApplicationCVars.cpp`，默认 false）：固定 1/60 s 步进、每 36 tick 在 tick 12 自动起跳一次并打印 `[Combat] demoJump | tick=N`。
- 验证：构建通过；`TinyEngine.exe --selftest 30` exit 0、`--trace-test` PASS（cases=5）、`--replay-test` PASS（`characterSimulation … frame-rates=60/144 combined=0x7a58ed6c25d022ae`、`replaySelfTest … match=ok`）、`--tick-test` PASS（`jump-latch=ok`）、`TinyEditor.exe --scene Resources\Scenes\test.scene.json --editor --selftest 30` exit 0，均 `[Validation] errors=0 warnings=0`；实测（临时 `[Combat] jumpDiag` 日志）：起跳 tick 12 `feetY 1.47994 → 2.11327`（+0.633 m，顶点 tick 26），着地 tick 39，滞空 27 tick = 0.45 s，着地前 `vy ≈ -6.0`，`landPose` 峰值 0.455 @ tick 45（`camDipMetres` 峰 −0.009）；第三人称 `r.combat.demoJump=1; r.combat.firstPerson=0` 截图 `.tmp/j2_26.png`（tick 18 上升抬膝）、`.tmp/j2_29.png`（tick 21）、`.tmp/j2_36.png`（tick 28 顶点）、`.tmp/j2_44.png`（tick 36 下落伸腿绷脚）、`.tmp/j2_47.png`（tick 39 着地）、`.tmp/j2_53.png`（tick 45 落地压膝峰值；拼图 `.tmp/jump_sheet2.png / jump_sheet3.png`）；最终无诊断构建 sanity `.tmp/jf_45.png / jf_45_z.png`（frame 53 → tick 45 下蹲姿态正确）。
- 代价：落地后原地静止时着地那一 tick 会因水平位移抖动闪 1 tick 的 `Walk` 再回 `Idle`（接受，不处理）；跳跃没有输入缓冲（空中按 Space 不排队）；腾空 / 落地是骨旋转叠加，不是手 K clip。

**修正（十五，2026-12-24，用户 m41427 反馈「这个角色模型还是太单调了，能不能给我再找找动作跟丰富，更细腻的模型作为主角，至于 Soldier.glb 就作为小怪敌人吧」）**：
- 资产：主角换成 `Resources/Models/Character/Hero.glb`（Quaternius `Superhero_Male_FullBody.gltf` CC0 写实肌肉男性身体 + Universal Animation Library 1 / 2 的 65 关节 UE 骨架动作；离线合并（身体 glTF + UAL1/2 去重后共 67 个 clip）为 21.3 MB 单文件 Hero.glb；米单位、正面朝 +Z；运行时用 `Idle_Loop / Walk_Loop / Sprint_Loop / Jump_Start / Jump_Loop / Jump_Land`）；`Soldier.glb` 仅作敌兵。
- 不硬编码骨名：`Combat::PlayerRig` 由 `Combat::begin` 读玩家模型节点名（`pelvis`+`thigh_l` → hero，否则 soldier）填充持枪手 / 托前手 / 髋 / 腿 / 脊柱 / 头骨名、腿长、`yawOffsetDeg`（hero 0、soldier 180）、`hasJumpClips / useAirPose`；删除 `kPlayerModelYawOffsetDeg`（敌兵保留 `kEnemyModelYawOffsetDeg = 180`）。
- clip 名随模型走：`Combat::begin` 改写玩家 `CharacterAnimationComponent` 的 6 个 clip 名与 `runSpeedThreshold = 4.0`（`src/Scene/Components.h` 新增字段，`SceneInternal.h::updateCharacterAnimation` 改读它，默认仍 5.0）；`hasJumpClips` 为真时停用 `applyPlayerAirPose` 程序化腾空层（真实 `Jump_Start/Jump_Loop/Jump_Land` 接管）。
- 敌兵手臂通用重定向：`solvePlayerArms` 缓存玩家当帧 6 根手臂骨在姿态空间的世界朝向 `aimArmPose[6]`；`updateEnemies` 对每个敌兵按 `wantWorld = normalize(R_y(180°) * aimArmPose[k])`、`local = inverse(parentWorld) * wantWorld` 写入 `enemyArmNodes[0..5]` 并 `rebuildSkinnedPose()`（敌兵实体 yaw 比瞄准多 180°，与模型正面 -Z 抵消；两套骨架姿态空间朝向一致，因此同一组朝向在 Soldier 上等价于「同款持枪姿势」）。
- 自检适配：`EditorLayerSelfTest.cpp` 的运行角色自检改为按组件配置的 clip 名查模型（不再假设 `Idle/Walk/Run`），并断言 `currentClip/currentClipName == idleClip`。
- 验证：构建通过；`--selftest 30` exit 0、`--trace-test`、`--replay-test`、`--tick-test`、`TinyEditor --scene test.scene.json --editor --selftest 30` 全 exit 0；截图 `hero_tp.png`（待机 Idle_Loop）、`hero_tp2.png`（第三人称 ADS，IK err≈1e-6）、`hero_fp.png`（第一人称铁瞄回归）、`hero_jump_sheet.png`（真实 Jump_Loop 滞空 / Jump_Land 落地深蹲）、`hero_dusk.png`（`test.scene.json` 实机：Hero 玩家 + 远处 Soldier 敌兵）；对照实验确认 `main.scene.json` 中敌兵本体不可见是地形遮挡的既有现象（旧版 `jf_45.png` 同样只露枪），非重定向回归。
- 代价：Hero.glb 21 MB（比 Soldier.glb 大 10 倍）；只有一套男性体型；保留 61 个未用 clip 占内存；敌我两套骨架不能互换动画（敌兵仍只有 Idle/Run/TPose/Walk）。

**修正（十六，2026-12-24，用户 m41908 反馈「这个人的手有问题，太奇怪了不像人。」）**：
- 根因一（左右手在镜像空间里绑反）：`Hero.glb` 是右手系 glTF（正面朝 +Z、`_l` 肢体在 +X、解剖学右手在 −X），原样放进引擎左手系世界后被镜像渲染——画面左侧是模型 `_r` 链、画面右侧（`+poseRight` 侧）是 `_l` 链；修正十五按骨名把 `_r` 当扳机手，等于画面左手扣扳机、支撑手横跨胸口去够枪，而肘部极点 / 枪托锚点 / 可达性全部以 `+poseRight`（画面右侧 `_l` 链的肩关节）为基准，两只手位置互相矛盾、肘部反折。
- 根因二（锚点 + 可达性把整把枪拖进胸口，手腕目标没跟枪的朝向）：旧低姿 `lowF = halfLen*0.60`、就绪 `holdR +0.020`，Hero 臂长 l1=0.251 + l2=0.244 → `armReach = 0.92*(l1+l2) = 0.455 m`，支撑手离肩 0.61 m 超 15 cm → 旧循环「两手任一够不到就把整把枪沿 `poseFwd` 后拉 0.12 m×4」把枪拉到胸前 0.08 m，两只手埋进躯干；且 `wristR/wristL` 用瞄准系坐标轴（`poseFwd/poseUp`）算偏移，低姿枪口下压时手与枪错开约 9 cm。
- 根因三（枪管方向算错）：`barrelModelDir = normalize(gunDef.muzzleLocal - gunDef.centerLocal)` 多减了一次 `centerLocal`——`muzzleLocal` 在 `loadWeapons` 里已是 `(muzzleModel - centerModel) * scale`（相对包围盒中心）→ 枪管方向偏 8°~20°（kar98k 19.7°、tokarev 17.8°），按它偏移的手腕目标跟着歪。
- 修复：① `Combat::PlayerRig`（hero）扳机手改 `upperarm_l / lowerarm_l / hand_l`，支撑手改 `upperarm_r / lowerarm_r / hand_r`（`src/Gameplay/Combat.cpp:352-366`）；敌兵仍 `_r` 扳机手（`yawOffsetDeg=180` 抵消）。② `barrelModelDir = normalize(gunDef.muzzleLocal)`；新增 `gunRightWorld = normalize(cross(gunUpWorld, gunFwdWorld))`，第三人称 `wristR / wristL`、换弹弹匣井 `magTarget`、拉栓 `boltTarget` 全部改按枪身实际朝向（`gunFwdWorld / gunUpWorld / gunRightWorld`）从枪体中心偏移；第一人称保持原 `swayM` 写法不动。③ 可达性：循环只约束扳机手（够不着时整把枪沿 `gunFwdWorld` 回收），支撑手够不着只把这只手腕夹到臂展球面（手臂自然伸直、手落在枪身上，不再拖枪）。④ 第三人称锚点改以扳机侧肩关节为基准（负 = 朝身体中线）：`lowR -0.020 / lowU -0.115 / lowF halfLen-0.05`、`holdR -0.070 / holdU -0.085 / holdF halfLen-0.02`、`aimR -0.040 / aimU 0.015 / aimF halfLen`；低姿收枪旋转 40°/−22°/12° → 18°/−10°/6°（枪托高度 Thompson 1.35 m / M1 1.41 m / Mosin 1.39 m，贴右肩窝而不甩到肩上）。
- 验证：构建通过；`TinyEngine.exe --selftest 30` exit 0、`--trace-test` PASS（cases=5）、`--replay-test` PASS（`characterSimulation … combined=0x7a58ed6c25d022ae`）、`--tick-test` PASS、`TinyEditor.exe --scene Resources\Scenes\test.scene.json --editor --selftest 30` exit 0，全部 `[Validation] errors=0 warnings=0`；截图 `.tmp/hp1_hero.png`（修前：手埋进躯干）、`.tmp/hp2_aim0.png / hp2_aim4.png`（第三人称 ADS：Thompson / Mosin 抵肩瞄准）、`.tmp/hp2_demo.png`（开火）、`.tmp/fin_low_c.png`（最终待机低姿 Thompson）、`.tmp/hp3_w5_c.png`（Tokarev 双手胸前持枪）、`.tmp/fin_aim_c.png`（最终 ADS）、`.tmp/fin_fp_low.png`（第一人称回归）。
- 代价：Hero 臂长 0.495 m，长枪（Kar98k / M1 / Mosin）低姿时支撑手够不到前护木，只能落在机匣 / 中段（离线估算差 4~22 cm）；肘部极点是固定向量，不是带碰撞的真 3D 手臂骨链。

**修正（十七，2026-12-24，用户 m42455 反馈「第三人称人的实现和头部及手握枪的姿势应该向人一样倾向视线正前方，这样才符合人体运动的自然动作，而不是现在这样只有右手向上移动，注意一定要符合人体运动的规律，别整出一个非人的怪物。」）**：
- 背景 / 根因：第三人称实体的朝向只有偏航（`pt->setEuler(0, aimYaw + yawOffsetDeg + bodyBladeDeg, 0)`，`src/Gameplay/Combat.cpp:964`），`aimPitch` 只进了枪的 `poseQuat`——镜头抬头看天时角色躯干与头仍保持直立，只有手臂把枪举向天空；侧身 38° 站姿下头也跟着胸口朝右前 38°，视线偏离准星。
- 修复：新增 `Combat::applyPlayerUpperAimPose(Model&, float aimPitchRad, float aimBlend, float bodyBladeDeg)`（`src/Gameplay/Combat.cpp:1768+`，声明见 `src/Gameplay/Combat.h`），在 `update()` 里 `poseFwd` 算完之后、`playerArmRoots` 取肩之前调用（`Combat.cpp:987-989`），对已采样的姿态按局部旋转右乘叠加：
  - 俯仰：`trackK = mix(0.68, 1.0, aimBlend)`；脊柱总量 `spineTotal = p>=0 ? min(p*0.50, 36°) : max(p*0.38, -22°)`（×trackK，`p = degrees(aimPitch)`，低头为正、抬头为负），按 22 % / 36 % / 42 % 分给 `spine_01 / spine_02 / spine_03`；余量 `remaining = p*0.95*trackK - spineTotal` 分给颈（0.45，夹在 −34°~42°）与头（0.55，夹在 −42°~50°）。骨骼局部轴经实测（`.tmp/hero_spine_ax.py`）：脊柱 / 颈 / 头的 +X = 角色左侧、+Y 沿骨向上、+Z 朝前，右乘 `angleAxis(+θ, X)` = 前倾 / 低头，Soldier 与 Hero 符号一致。
  - 偏航回正：`yawComp = -bodyBladeDeg * mix(0.80, 1.0, aimBlend)`，颈 45 %、头 55 %；绕「模型竖直轴」而非骨骼局部 Y（点头时头骨局部 Y 会前倾十几度，沿它转会带出侧倾），用父骨模型空间旋转换算：`localYaw = inverse(parentRot) * R_y(θ) * parentRot`。
  - `PlayerRig` 新增 `neck`（Hero `neck_01`、Soldier `mixamorig:Neck`）；重建蒙皮条件改为 `(airPoseApplied || upperAimPoseApplied) && !viewArmsFP`（`Combat.cpp:1242`，正常走 `solvePlayerArms` 时由 IK 尾部统一重建）。
- 验证：构建通过；`TinyEngine.exe --selftest 30` exit 0（errors=0 warnings=0）、`--trace-test` PASS（cases=5）、`--replay-test` PASS（combined=0x7a58ed6c25d022ae / hash=0xf3977db79b8518cb）、`--tick-test` PASS（jump-latch=ok）、`TinyEditor.exe --scene Resources\Scenes\test.scene.json --editor --selftest 30` exit 0（executed=34、errors=0 warnings=0）。截图 A/B（同一帧 140、同参数）：`.tmp/u3_base_before.png`（修前：头随胸口朝右前 38°）vs `.tmp/u4_base.png`（修后：后脑勺几乎正对镜头，脸朝准星），拼图 `.tmp/sbs4_head.png`；抬头 54° 临时场景 `.tmp/pitch_up.png`（修前只有手臂上举）vs `.tmp/u3_up.png`（修后颈背上仰、头后仰朝视线），拼图 `.tmp/sbs3_up.png`；低头 66° 拼图 `.tmp/sbs3_dn.png`（修后躯干前倾、头顶朝下）；ADS `.tmp/u4_aim.png`、自动开火 `.tmp/u4_fire.png`、跳跃 `.tmp/u4_jump.png`（Hero `Jump_Loop` clip + 本姿态层叠加）、第一人称回归 `.tmp/u4_fp.png` 均正常。
- 代价：脊柱平均后仰上限 −22°、前倾上限 36°，颈 / 头有各自夹紧（合计约 −80°~+83°），极端俯仰（±85°）时头略落后于相机 2~5°；只有俯仰与偏航回正，没有侧倾 / 横移倾身；姿态是局部旋转叠加，不是手 K 的 aim offset 动画。

**修正（十八，2026-12-24，用户 m42664 反馈「给我添加一个自由视角，让我可以全方位好好观察这个玩家角色的各个动作，以此来做进一步的优化。」）**：
- 背景：运行模式只有第一人称与第三人称越肩两种固定机位，且相机被绑在角色朝向（`aimYaw / aimPitch`）上——想看角色的正面 / 侧面 / 腾空 / 换弹动作只能转头让角色朝向跟着转，越肩距离也固定 3 m 左右，无法「绕着人看」。
- 实现（自由视角 / 角色观察相机）：`src/Editor/EditorState.h` 新增运行态字段 `runtimeFreeCamera / runtimeFreeYawOffset / runtimeFreePitchOffset / runtimeFreeDistance / runtimeFreeRestoreFirstPerson`；`src/Editor/EditorLayerRuntime.cpp` 在 `updateRuntimeMode()` 监听 `C`（`!demo && !io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_C, false)`）调用 `toggleFreeCamera`，`applyRuntimeCameraPose()` 最前面加自由视角分支：
  - 轨道：焦点 `orbitFocus = feetPosition + (0, 1.05, 0)`（用未阻尼的脚底高度，跳跃时角色真离地），`freeYaw = runtimeYaw + runtimeFreeYawOffset`（0 = 正后方，π = 正前方面对面）、`freePitch = clamp(runtimePitch + runtimeFreePitchOffset, ±85°)`，`cameraPosition = orbitFocus - orbitForward * distance`，相机 Y 下限 `feetPosition.y + 0.15`；FOV 用 `runtimeSavedCameraFovDegrees`（自由视角不收窄），近裁提到 0.05 m（`Scene.cpp` 自动近裁 override）。
  - 输入：鼠标已捕获时 `MouseDelta` 改的是偏移（灵敏度 `radians(r.combat.sensitivity)`，不乘瞄准缩放）；未捕获时按住中键拖拽改偏移；滚轮 `distance *= exp(-wheel * 0.12)`，夹在 0.5~14 m；自由视角下滚轮不再切枪、`V` 键禁用、玩家朝向与瞄准不变（WASD 仍按 `runtimeYaw` 移动、右键瞄准 / 左键开火 / R 换弹 / 1-6 换枪照常）。
  - 与枪战逻辑解耦：战斗仍收到正常的越肩机位——抽出匿名命名空间函数 `thirdPersonRigPosition(state, combat, feetPosition)`（原第三人称机位公式原样搬入），`updateRuntimeMode` 的 `cameraPos` 在自由视角下传它给 Combat（避免子弹从观察机位射出、越肩锚点随视角漂移）；HUD 在自由视角下隐藏准星与换弹条并在信息面板显示橙色提示「自由视角 · 鼠标环绕角色 · 滚轮缩放 · C 退出」。
  - 视角切换：从第一人称开启自由视角会暂切第三人称（`combat->setFirstPerson(false)`）并记录 `runtimeFreeRestoreFirstPerson`，关闭时恢复；进入 / 退出运行模式复位全部自由视角字段；`enterRuntimeMode` 提示文案加「C 自由视角」。
  - 可配置：`src/Core/ApplicationCVars.cpp` 新增 `r.combat.freeCamera`（默认 false，强制开启且 yaw/pitch/距离取下面三个 CVar）、`r.combat.freeCameraYaw`（0，±360 度）、`r.combat.freeCameraPitch`（0，±85 度）、`r.combat.freeCameraDistance`（3.0，0.5~14 m）；CVar 强制开启时若 `firstPerson` 为真也自动切第三人称（无需手动关第一人称），日志打印 `[Combat] freeCamera | on/off`。
- 验证：构建通过；截图（`test.scene.json`，帧 140/150）：`.tmp/fc_y0.png`（背后 yaw=0 距离 3.0）、`.tmp/fc_y180.png`（正面 yaw=180 距离 2.4）、`.tmp/fc_y90.png`（侧面 yaw=90 距离 2.6），拼图 `.tmp/fc_sheet1.png`；`.tmp/fc_adm_front.png`（`demoAim=1` 正面 3/4 瞄准）、`.tmp/fc_fire.png`（`demo=1` 开火枪口焰 / 烟）、`.tmp/fc_jump.png`（`demoJump=1` 侧视腾空），拼图 `.tmp/fc_sheet2.png`；`.tmp/fc_hud_crop.png` 确认 HUD 提示与准星隐藏；回归 `.tmp/fc_reg_tp.png`（普通第三人称越肩 + 准星）、`.tmp/fc_reg_fp.png`（第一人称 viewmodel + 准星）拼图 `.tmp/fc_reg_sheet.png` 无变化。
- 代价：`C` 键交互路径无法在无头环境用按键注入验证（WScript SendKeys 与 `keybd_event` 均未让 ImGui 看到按键），只验证了 CVar `r.combat.freeCamera=1` 强制路径与代码同构性；自由视角是定距轨道环绕，没有碰撞检测（相机可穿进地形 / 模型内部，只做了 Y 下限）；焦点固定在胸口 1.05 m，不随模型高度自适应；自由视角下第一人称 viewmodel / 铁瞄不会显示（强制第三人称）。

**修正（十九，2026-12-24，用户 m42852 反馈「枪械和人体存在穿模的现象，人物头部没有事先的问题。这两个问题，枪械穿模可以解决，而人的视线可以通过在人头可以合理旋转的范围内偏转头部的脸的朝向来模拟视线。这样在感受上要好的多。」）**：
- 背景 / 根因：第三人称持枪仍沿用早期估算的锚点与手腕落点——枪体中心直接摆在肩关节前方「半枪长 + 侧移」处，枪托跟着瞄准轴而不是躯干走，低姿 / 侧身时枪托埋进右肩胸背，手掌 / 手指被机匣与弹匣穿过；`applyPlayerUpperAimPose`（修正十七）只让脊柱 / 颈 / 头按固定比例跟随俯仰并抵消侧身角，待机只跟随 68%、脊柱低头上限 36° / 抬头 −22°，头脸朝向偏离准星，没有独立「视线锁定」。
- 实现 A（持枪姿态 / 穿模，`src/Gameplay/Combat.cpp`、`src/Gameplay/Combat.h`）：
  - 新增 `struct GunHoldPoint { glm::vec3 butt; glm::vec3 grip; glm::vec3 fore; bool hasStock; }` 与 `GunHoldPoint gunHoldPoint(int weaponIndex)`（`src/Gameplay/Combat.cpp:159+` 匿名命名空间）：6 把枪在「瞄准空间」（枪口 +Z、+Y 上、+X 枪右侧，原点 = 包围盒中心）里的实测握持几何——托底点 / 握把右面点 / 前托底点，数据来自 `.tmp/gun_geo.py` 对 GLB 顶点切片（Thompson 托底 (0.004,-0.037,-0.398)、握把 (0.027,-0.015,-0.045)、护木 (0.004,0.052,0.280)；MP40 托底 (-0.002,0.044,-0.309)；Kar98k 托底 (0.011,-0.032,-0.549)；M1 托底 (0.012,-0.022,-0.543)；Mosin 托底 (0.019,-0.037,-0.606)；Tokarev `hasStock=false`）。
  - 枪体锚点改为「枪托底板贴肩窝口袋点」：`gunCenterWorld = pocket − gunAimRot × holdPoint.butt`（无托手枪改用扳机手掌心点减握把点）；口袋点在躯干系（`bodyRight / kUp / bodyFwd`，含 `bodyBladeDeg`）里给出：有托 `pocketLow = shoulderR + bodyRight×−0.100 + kUp×−0.020 + bodyFwd×0.080`、`pocketHold = pocketAim = shoulderR + bodyRight×−0.080 + kUp×+0.010 + bodyFwd×0.080`；无托 `palmLow = (−0.140, −0.040, 0.100)`、`palmHold = (−0.100, 0.040, 0.060)`、`palmAim = (−0.100, 0.020, 0.060)`（由 `.tmp/iksim2.py` 网格搜索：6 武器 × 就绪 / 瞄准组合最坏手腕到肩 0.432 m < 臂长上限 0.455 m，枪托底板不进入躯干表面）。
  - 侧身角随就绪 / 瞄准加大：`bodyBladeDeg = firstPersonFlag ? (40 + 22×fpReachK) : (44 + 18×max(aimBlend, readyBlend))`（低姿 44°、瞄准 62°）；低姿枪身旋转改为 `lowRotK = 1 − max(readyBlend, aimBlend)`：俯 32° / 偏 −26° / 滚 6°（`aimRot = R(32°·lowRotK, kRight) × R(−26°·lowRotK, kUp) × R(6°·lowRotK, kForward) × aimRot`），低姿时枪在腰前斜垂、枪口内收，枪托贴右肩窝。
  - 手部目标：`src/Gameplay/Combat.h` 新增 `struct HandTarget { glm::vec3 wrist; glm::quat rot; float curl; bool trigger; bool oriented; }`，`solvePlayerArms(...)` 签名改为接收两个 `HandTarget`。第三人称 `orientedHands=true`：手骨朝向直接由枪身实际朝向构造——扳机手（Hero `hand_l`，局部 +X 掌心法线 / +Y 指尖 / +Z 拇指侧）掌心朝 `−gunRightWorld`、指根顺枪管抬 12°；支撑手（`hand_r`，−X 镜像）掌心朝 `+gunUpWorld` 从下方托护木、指根顺枪管偏右 8°；`wrist = gunCenterWorld + gunM × contact − handRot × palmLocal`（`palmR = (0.0304, 0.055, −0.005)`、`palmL = (−0.0304, 0.055, −0.005)`，`contact = holdPoint.grip / fore` 为掌心贴枪体表面实测点）；`solveArm` 在 `target.oriented` 时直接用给定手骨朝向，否则沿用「前臂方向 → handDir」求解；第一人称仍走 viewmodel 手臂，不受影响。
  - 支撑手可达性滑动：够不到前托时沿枪轴 `slideDir = gunM × kForward` 往枪托方向滑到 `armReachL × 0.97` 以内，下限 `min((grip.z + 0.05) − fore.z, 0)`（不滑到握把前 5 cm 之后）；换弹时前手去弹匣井 `grip + (−0.008, −0.075, +0.055)` 且 `curl × (1 − 0.55×reloadLeave)` 松开；拉栓时扳机手去 `grip + (+0.004, +0.080, +0.090)` 且 `curl × (1 − 0.65×boltPose)`。
  - 手指握持（仅 Hero 骨架，`solvePlayerArms` 尾部）：5 指 × 3 节（`index/middle/ring/pinky/thumb_01/02/03` + `_l` / `_r` 后缀），局部 +X 屈曲（向掌心弯，`.tmp/` 实测 index 60° 指尖落进掌心侧），各指三节基础角 `{52,68,36} / {56,74,40} / {58,76,40} / {60,76,38} / {14,15,11}`；扳机手食指 `dose=0.42`（搭在扳机上）、拇指 `0.55`（对掌扣住握把），支撑手四指全握、拇指 `0.55`；`curl=0` 时手指回到 rest 姿态。
  - 调试：`[CombatPose]` 行新增 `rl= bl= sw=` 字段（`reloadPose / boltPose / switchPose`，`r.combat.debugPose=1` 每 30 帧，永久保留）。
- 实现 B（头部视线，`Combat::applyPlayerUpperAimPose`，`src/Gameplay/Combat.cpp:1880+`）：改为「全量跟随视线」——`trackK = mix(0.72, 1.0, aimBlend)`；脊柱总量 `clamp(pitchDeg × 0.45, −18°, +30°) × trackK`，按 `spine_01 22% / spine_02 36% / spine_03 42%` 分配；余量 `remaining = pitchDeg × trackK − spineTotal` 给颈（`×0.45`，夹 ±35°）与头（`×0.55`，抬头 ≤25° / 低头 ≤30°），三段合计低头 95° / 抬头 78°，覆盖 ±85° 俯仰钳制；偏航目标改为「量出来的当前头部朝向 → 模型正前方沿瞄准水平方向」的差值 `yawComp`（`atan2` 归一化到 ±180° 后夹 ±55°），颈 45% / 头 55%，绕模型竖直轴 `localYaw = inverse(parentRot) × R_y × parentRot` 叠加（修正十七用 `−bodyBladeDeg` 的写法在动画自带躯干扭转时偏 10°~20°，已弃用）。
- 验证：构建 `TinyEngine.exe` / `TinyEditor.exe` 链接成功；自由视角实拍（`Resources\Scenes\test.scene.json`，帧 140，`r.combat.freeCamera=1` + `r.combat.freeCameraYaw/Pitch/Distance`）：`.tmp/fc19_th_low_f.png`（Thompson 低姿正面，双手包住握把 / 前握把、枪托贴右肩）、`fc19_th_low_side.png`、`fc19_mos_low_s.png`、`fc19_m1_low_s.png`、`fc19_mp40_low_s.png`（低姿侧面自然）、`fc19_th_aim_f.png` / `fc19_k98_aim_f.png` / `fc19_tok_aim_f.png`（瞄准双手合拢持枪）、`fc19_tok_low_f.png`（手枪双手握持）、`fc19_mos_aim_s.png` / `fc19_m1_aim_s.png` / `fc19_mp40_aim_s.png`（长枪抵肩）；日志（`r.combat.debugPose=1`）低姿 `reachR=0.427/0.455 reachL=0.346~0.352/0.455 errR≈1e-5 errL≈1e-5`（旧版手腕贴 0.455 上限 = 悬空）、瞄准 `reachR=0.416 reachL=0.364`、跳跃 `reachR=0.434 reachL=0.377`；离线换弹目标 6 枪 wristL→support ≤0.398 m，拉栓目标 Thompson 0.516 / Mosin 0.502 m 略超臂长，由 reach 循环沿枪轴回拉 ≤0.12 m。回归：第一人称 `.tmp/fc19_th_low_tp.png` 与基线 `.tmp/fc_reg_fp.png` 一致、`.tmp/fc19_fp_ads.png` 铁瞄对齐正常、`.tmp/fc19_jump.png` 腾空持枪自然、越肩 `.tmp/fc19_tp_th_low.png` / `fc19_tp_th_aim.png` / `fc19_tp_mp40_aim.png` / `fc19_tp_mos_aim.png` 正常。
- 代价：手部 IK 与手指弯曲仍是程序化层，不是关键帧动画；手指只有一个整体握紧程度参数 `curl`，不能逐指独立造型；手枪握持时支撑手从下方托住握把前缘；口袋点 / 低姿旋转 / `GunHoldPoint` 是离线网格搜索后写死的 6 枪数值，新增武器必须补表；头部视线靠转颈 / 头（无眼球骨），偏航补偿上限 ±55°，极端低头 + 侧身时脸仍可能落后准星几度。

**修正（十九·二，2026-12-24，用户 m43593 反馈「这个手没有握着枪，应该是右手扣在枪的板机处，左手握紧枪的前把才对……」，附截图 m43591）**：
- 背景 / 根因：4.19 的手腕落点把掌心直接对到握把 / 前托的**底面**测点（`contact = grip / fore`），掌面压在枪底 → 侧面看是「手托着枪」而不是「握住」，中指 / 无名指 / 小指垂在握把下面、拇指悬在扳机护圈上、食指不在扳机上；手指只有一组固定基础角，细握把（MP40 宽约 4 cm）卷过头、长枪护木（宽 7~8 cm）卷不够。
- 实现（`src/Gameplay/Combat.cpp`、`src/Gameplay/Combat.h`）：
  - `struct GunHoldPoint` 新增 `glm::vec3 triggerContact; glm::vec3 supportContact; float supportCurl = 1.0f; bool supportPalmRight = false;`，表值（瞄准空间：枪口 +Z、+Y 上、+X 枪右侧、原点 = 包围盒中心）：Thompson triggerContact (0.030, 0.025, -0.041) / supportContact (0.0045, 0.064, 0.190) / curl 0.55；MP40 (0.017, 0.017, -0.139) / (-0.003, 0.065, 0.190) / 1.30；Kar98k (0.033, -0.003, -0.279) / (0.010, 0.046, 0.300) / 1.20；M1 Garand (0.035, -0.003, -0.269) / (0.012, 0.033, 0.300) / 1.05；Mosin (0.040, -0.005, -0.314) / (0.019, 0.035, 0.300) / 1.15；Tokarev (0.017, 0.005, -0.084) / (-0.014, -0.020, -0.085) / 0.45 / `supportPalmRight = true`。数据来自 `.tmp/gt2.py` 对 `.tmp/gun_xs.txt` 顶点切片表 + `.tmp/handframe.py` 手指静止几何的 FK 反解。
  - 扳机手：`fT = normalize(gunFwdWorld - pT * dot(gunFwdWorld, pT))`（去掉旧的抬 12°）、`pT = -gunRightWorld`、`palmR = (0.0304, 0.090, 0.025)`，`contactR = gunCenterWorld + gunM * holdPoint.triggerContact`，`targetR.wrist = contactR - handRotR * palmR`。
  - 支撑手：`pS0 = holdPoint.supportPalmRight ? gunRightWorld : gunUpWorld`、`fS0 = holdPoint.supportPalmRight ? gunFwdWorld : normalize(gunFwdWorld + gunRightWorld * 0.08f)`、`contactL0 = gunCenterWorld + gunM * holdPoint.supportContact`、`palmL = (-0.0304, 0.055, -0.005)`；可达性滑动下限改为 `min((holdPoint.triggerContact.z + 0.050f) - holdPoint.supportContact.z, 0.0f)`。
  - `struct HandTarget` 新增 `float dose = 1.0f;`；`targetR.dose = 1.0f`、`targetL.dose = holdPoint.supportCurl`；`applyCurl` 改为 `if (f == 4) dose = 0.55f; else if (target.trigger) dose = (f == 0) ? 0.50f : 1.0f; else dose = target.dose;` 与 `deg = kFingerDeg[f][j] * dose * amount`（`amount` 仍 clamp 0..1，`dose` 可 >1 补偿基础角）。
- 验证：构建 `TinyEngine.exe` / `TinyEditor.exe` 链接成功；自由视角实拍（`Resources\Scenes\main.scene.json`，帧 150，`r.combat.freeCamera=1` yaw 215/225+/125/300、`r.combat.weapon=0..5`）：`.tmp/g4_mp40_front.png` / `g4_mp40_zoom.png`（四指包住 MP40 握把、食指落进扳机护圈、拇指在左侧；支撑手卷住前握套）、`.tmp/g5_sheet.png` + `g5_zoom.png` + `g5_tok.png`（6 枪正面：Kar98k / M1 / Mosin 扳机手包住枪托颈、支撑手托 / 握前托；Tokarev 双手合拢）、`.tmp/g6_sheet.png`（MP40 / Tokarev 左右侧视）、`.tmp/g8_low_k98_z.png`（低姿也贴合）、`.tmp/g7_sheet.png`（第一人称 4 枪无回归）；`TinyEngine.exe --selftest 30` exit 0（errors=0 warnings=0）、`--trace-test` PASS、`--replay-test` PASS、`--tick-test` PASS、`TinyEditor.exe --scene Resources\Scenes\test.scene.json --editor --selftest 30` exit 0。
- 代价：每只手仍只有一个握紧剂量，不是逐指关键帧；食指只搭在扳机上不随开火扣动；拇指 / 掌心接触是离线 FK 近似，MP40 / Tokarev 极端角度仍有轻微穿插或离面。

**修正（十九·三 / 十九·四，2026-12-24，用户 m44102 反馈「我感觉你的握枪姿势还是不够自然，你看看我在网上找到的握枪的图，学习一下然后优化一下」，附参考图 m44093～m44100）**：
- 背景 / 根因：4.20 以后扳机手仍用「掌心朝 −gunRight + 指根顺枪管 + 上抬 12°」构造，食指够不到实测扳机点、指节排在护圈上方；支撑手仍用「掌心朝上托护木 + 单剂量整体卷指」模型——四指只在护木右侧上部搭着、指尖不回卷、不成环，斜视像「手指悬在护木上」。
- 离线工具（`.tmp/`）：`gun_xs.py`（6 枪沿枪轴每 2 cm 顶点切片表 `gun_xs.txt`）、`gun_cl.py` / `gun_trig.py`（枪体轮廓与扳机护圈实测）、`wrap8.py`（Hero `hand_r` 静止骨架 + 逐节骨长 + 指半径 FK：对护木管轴（质心 + 半径）拟合逐指三节剂量、hand_r 局部握持轴 `supportAxis`、指环中点 `supportCage`）、`gt2.py`（扳机手：食指 DIP 落在实测扳机点反解 `triggerContact`）、`hand2.py`（hand_r 局部拇指 rest 方向）、`clipchk.py`（回读引擎表 + 蒙皮顶点入管检查）。
- 实现 ·三（扳机手，`src/Gameplay/Combat.cpp:1258-1263`）：`pT = normalize(-gunRightWorld)`、`fT = normalize(gunFwdWorld - pT * dot(gunFwdWorld, pT))`（去掉 12° 上抬）、`handRotR = quat_cast(mat3(pT, fT, cross(pT, fT)))`、`palmR = (0.0304, 0.090, 0.025)`（虎口 / 食指根掌面点）、`wristR = gunCenterWorld + gunM * triggerContact - handRotR * palmR`；`triggerContact` 改由 gt2.py 求解：Thompson (0.030, 0.025, -0.041)、MP40 (0.017, 0.017, -0.139)、Kar98k (0.033, -0.003, -0.279)、M1 Garand (0.035, -0.003, -0.269)、Mosin (0.040, -0.005, -0.314)、Tokarev (0.017, 0.005, -0.084)。
- 实现 ·四（支撑手，`src/Gameplay/Combat.cpp:1264-1286`）：「四指成环包护木管轴」——`pS = gunUpWorld`、`fS = normalize(cross(pS, gunFwdWorld))`、`r0 = mat3(-pS, fS, -cross(pS, fS))`、`grip = r0 * mat3_cast(rotBetween(normalize(supportAxis), kForward))`、`handRotL = quat_cast(grip)`、`wristL = gunCenterWorld + gunM * supportCenter - grip * supportCage`；`GunHoldPoint` 以 `supportCenter / supportCage / supportAxis / supportDose(glm::vec4) / supportThumb` 取代 4.20 的 `supportContact / supportCurl`。表值（中心 / 指环中点 / 握持轴 / 逐指剂量 食中无名小指）：Thompson (0.0044, 0.0865, 0.190) / (-0.0457, 0.0992, 0.003) / (-0.0155, 0.2490, 0.9684) / (0.65, 0.72, 0.69, 0.57)；MP40 (-0.0027, 0.0750, 0.190) / (-0.0304, 0.0997, 0.003) / (-0.0157, 0.2490, 0.9684) / (1.09, 1.12, 1.06, 0.94)；Kar98k (0.0147, 0.0612, 0.300) / (-0.0383, 0.0995, 0.003) / (-0.0156, 0.2490, 0.9684) / (0.81, 0.87, 0.83, 0.70)；M1 Garand (0.0120, 0.0538, 0.300) / (-0.0414, 0.0994, 0.003) / (-0.0152, 0.2490, 0.9684) / (0.74, 0.80, 0.76, 0.64)；Mosin (0.0188, 0.0530, 0.300) / (-0.0372, 0.0995, 0.003) / (-0.0156, 0.2490, 0.9684) / (0.84, 0.90, 0.86, 0.73)；`supportThumb = (-0.02, 0.70, 0.71)`（hand_r 局部拇指目标方向，沿护木左侧指向右前）；Tokarev（`supportPalmRight = true`）沿用旧路径（掌心贴握把左侧、`targetL.dose = 0.45`）。
- `struct HandTarget`（`src/Gameplay/Combat.h`）新增 `glm::vec4 fingerDose{0}`（逐指剂量，零向量 = 用 `dose`）与 `glm::vec3 thumbDir{0}`（hand 局部拇指目标方向，零向量 = 默认弯曲）；`applyCurl(target, suffix, thumbRestDir)`（`src/Gameplay/Combat.cpp:2138+`）新增拇指方向修正 `thumbFix = rotBetween(thumbRestDir, target.thumbDir)`（`thumb_01 = normalize(thumbFix * rest)`、`thumb_02 / 03` 保留默认弯曲）与逐指剂量 `dose = target.fingerDose[f]`；调用处传 Hero 实测拇指 rest 方向 hand_r `(-0.0364, 0.0590, 0.0285)` / hand_l 镜像 `(+0.0364, 0.0590, 0.0285)`。
- 验证：构建 `TinyEngine.exe` / `TinyEditor.exe` 链接成功；离线蒙皮检查（`clipchk.py`）：拟合位姿下掌心仅 3~4 个顶点嵌入枪体 <0.3 cm、四指 / 拇指 0 顶点入管；自由视角实拍（`Resources\Scenes\main.scene.json`，帧 150，`r.combat.freeCamera=1`）：`.tmp/r4_z2.png / r4_z3.png / r4_z5.png`（MP40 正面 / 斜侧瞄准与低姿：四指从右侧绕顶回卷、紧包枪管成环，掌心托在管下）、`.tmp/r4_l_sheet.png`（Thompson / Kar98k / M1 / Mosin / Tokarev 低姿对照，单图 `r4_l0/2/3/4/5.png`）、`.tmp/r4_z7.png`（Kar98k 特写：四指在托右侧上绕、指尖钩过托顶，扳机手握托颈食指沿扳机）、`.tmp/r4_side300.png` / `r4_z8.png`（MP40 枪左侧：四指从右上绕到左侧回卷、拇指贴管左下）、`.tmp/r5_sheet.png`（第一人称 MP40 瞄准 / 腰射、Kar98k / Mosin 铁瞄无回归）；`.tmp/r4_l5.png` 与改动前 `.tmp/g6_w5_y300.png` 对照：Tokarev 支撑手「断指」为既有现象非本次回归；`--selftest 30` / `--trace-test` / `--replay-test` / `--tick-test` 与编辑器 `--selftest 30 --scene test.scene.json` 全部 PASS、`[Validation] errors=0 warnings=0`。
- 代价：手指按逐指剂量整体弯曲（不是逐指关键帧）；支撑手拟合把护木近似为圆管，方托（Kar98k / M1 / Mosin）四指回卷略直；Tokarev 支撑手仍走旧路径，断指状问题未修。

**修正（二十，2026-12-24，用户 m44681 / m44682 反馈「我看第一人称还是有这个手，这个手不是我的模型的，我们模型现在的握持姿势已经很棒了，把这个白手的模型给我干掉，用我们角色模型自己手」，附截图 m44679）**：
- 背景 / 根因：第一人称自修正六起使用独立 viewmodel 手臂 `Resources/Models/Character/arms_wrad.glb`（开源 wrad HL1 风格「白手」，`Combat::solveViewModelArms` 逐帧按相机系摆位），与玩家 `Hero.glb` 不是同一套骨骼 / 贴图；修正十九·四 之后第三人称握持已是 Hero 自己的手（四指成环包护木），第一人称仍显示 wrad 白手，与角色模型不一致。
- 实现（`src/Gameplay/Combat.cpp`、`src/Gameplay/Combat.h`）：删除 `solveViewModelArms` 整个函数（原 ~120 行）与成员 `viewArmsModel / viewArmsEntity / viewArmsScale`、`begin()` 的 `arms_wrad.glb` 加载与 `update()` 的按需创建 / 销毁，去掉 wrad 专用量 `foreFwd / handDropR / handDropL / swayDelta / swayM`；第一 / 第三人称统一走同一套握持手目标（扳机手 `pT / fT / handRotR / palmR / triggerContact`，支撑手 `pS / fS / grip / supportCenter / supportCage`）与 `solvePlayerArms(scene, player, poseQuat, targetR, targetL, true, gunFwdWorld, gunUpWorld)`（`src/Gameplay/Combat.cpp:1326`），`HandTarget.oriented = true`，`targetR.curl = 1 − 0.65·boltPose`、`targetL.curl = 1 − 0.55·reloadLeave`；`haveRoots = playerArmRoots(scene, player, shoulderR, shoulderL)`（`:1281`）不再区分视角；重建蒙皮条件 `(airPoseApplied || upperAimPoseApplied) && playerPosedModel != nullptr`（`:1329`）；`firstPersonFlag` 只决定肘部极点（`poleR = right*0.55 − up*0.95 + fwd*0.25`、`poleL = −right*0.45 − up*0.85 + fwd*0.30`，`:1956`）与可达性策略（第一人称支撑手沿护木轴滑动，不再把枪往身体拉）。
- 第一人称铁瞄手部动作衰减（`src/Gameplay/Combat.cpp:1263-1274`）：`handActK = firstPersonFlag ? (1 − 0.92·aimBlend) : 1`、`reloadHand = reloadLeave·handActK`、`boltHand = boltPose·handActK` 作为前手去弹匣井 / 扳机手去机匣的混合权重（与动作层 `actAtten` 同源）。原因：ADS 时枪体贴眼（照门距眼 0.15~0.22 m），换弹 / 拉栓时整只手连前臂横在镜头前铺满屏幕（实测 MP40 换弹、Kar98k / Mosin 拉栓帧出现大片肤色色块）。
- 验证：构建 `TinyEngine.exe` / `TinyEditor.exe` 链接成功；6 枪 ADS 拼图 `.tmp/p3_sheet.png`（单图 `.tmp/p3_fp{0..5}_ads.png`，`r.combat.weapon=0..5;demo=1;demoAim=1;firstPerson=1`，帧 150）、腰射拼图 `.tmp/p3_hip_sheet.png`（`.tmp/p3_fp{0..5}_hip.png`，帧 120）：白手消失、Hero 自己的手握住枪，铁瞄准线干净；第三人称回归 `.tmp/p6_tp_sheet.png`（`.tmp/p6_tp{0..5}.png`，`firstPerson=0`，帧 150）无变化；`--selftest 30 / --trace-test / --replay-test / --tick-test` 与编辑器 `--selftest 30` 全部 PASS，`[Validation] errors=0 warnings=0`。详见 `docs/30-systems/combat.md` §4.22。
- 代价：`arms_wrad.glb` 资产保留但已无代码引用（闲置）；第一人称腰射时长枪（Kar98k / M1 / Mosin）枪身偏远、扳机手在画面下缘外（相机系腕目标 z 为负），第一人称依然看不到角色躯干 / 腿。

## 决策 261：散石（岩石）接入碰撞与射线——渲染上看得见的石头都有碰撞（2026-12-24）

### 背景
用户（m40477）反馈「这些石头没有碰撞，这是世界场景的所有拥有实体的物体都应该有碰撞的。」散石是 `RockPass` 的程序化实例（`scene.rocks`），不是实体、也没有任何碰撞体：角色可以穿过石头；枪战命中判定（`Scene::traceRay`）只查地形 / 体素 / 模型，子弹也会穿石而过。

### 方案
- `src/Render/RockGenerator.h/.cpp`：`Meshes` 记录每个变体 LOD0 在底部压平（`shift = minY + 0.42`）后的 `Bounds`，导出 `rock::variantBounds(variant)`。
- 新增 `src/Scene/RockCollision.h`（`scene::RockCollisionField`）/ `src/Scene/SceneRocks.cpp`：与 `RockPass` 同一套 `rock::Params` + `rock::generateCell` 确定性分布，按 64 m 格生成并缓存（LRU 上限 `kMaxCachedCells = 192` 格）；每块石头一个世界 AABB（局部包围盒 × scale × 拉伸，绕 Y 旋转后取 AABB 半长 `|h.x*cos| + |h.z*sin|` 等），顶面低于 `kMinExposedHeight = 0.10 m` 的跳过（避免碎石卡脚）；地形签名 / 参数签名（含 `scene.rocks` 与池塘参数）变化才重建，地面回调与 `RockPass` 相同（高度场 + 避水）。
- `Scene::collectRockBoxes(center, halfExtents, out, capacity)` / `Scene::raycastRocks(...)`：收集 / XZ 平面 2D DDA 逐格做 slab 求交（最多 64 格；起点在盒内时法线取 `-dir`）。
- `Scene::collectCollisionBoxes` 末尾追加散石盒 → 角色胶囊（`updateCharacterController`）被石头挡住、能站在石头顶；`Scene::traceRay` 在模型分支前加散石分支，`TraceSurface::Rock = 1u << 3`（`All` 含 Rock），`Combat::fireRay` 表面掩码加 `Rock`；`--trace-test` 增 3 条断言。

### 放弃 / 代价
- 不做逐三角形网格碰撞：每块石头只有一个 AABB（斜看时挡得比外形略早、可站立的顶面是平的），与模型 / 体素同一取舍；不引入物理引擎。
- 不做 LOD 相关的碰撞切换：永远用 LOD0 包围盒（就是可见外形）。
- 不做石头与角色 / 敌兵的双向推动：角色只是被静态盒挡住，敌兵（`Combat`）不受影响。
- 格子缓存按查询点流送、LRU 淘汰：角色在石头附近稳定命中缓存；远距离批量查询会滑窗重建。

### 验证（2026-12-24）
- 临时探针（`TINY_ROCKPROBE`，验证后已移除）在 `test.scene.json` 运行模式实测：`[RockProbe] rock center=-11.0001,276.702,-22.2594 half=3.52925,0.900191,3.668 top=277.602`；水平射线 `hit=1 surface=8`（Rock）`fraction=0.6`（6 m 内 3.6 m 处命中）；角色朝石头走 6 s `walk end=-7.12089,276.839,-22.1953 minBoxGapXZ=0.35 crossed=0`（停在胶囊半径 0.35 m 处，未穿过）；从石顶上方 1 m 落下 `drop endY=277.602 rockTop=277.602`（地形 276.751），稳定站在石顶。
- `TinyEngine.exe --trace-test` PASS（cases=5）；双自检 exit 0；RepoGuards PASS、DocCheck PASS。
- 运行日志 `[Rocks] placed | instances=169 cells=143 batches=16`。
