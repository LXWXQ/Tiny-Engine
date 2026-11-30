# meshlet_split — P6-1 离线切分工具

把三角网格切成 ≤64 顶点 / ≤124 三角形的簇，再按 LOD 误差聚成层级，输出 `clusters.idx` v1。
自包含 C++17，仅用标准库；只读 `src/Render/Meshlet.h` 里的常量与 `MeshletClusterPacked` 布局，
不 include 也不复制 `src/Render/MeshletPacking.cpp`（那是 P6-2 / W-2 的实现）。

## 构建

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\meshlet\build.ps1
# 产物: build\meshlet\meshlet_split.exe（build/ 已在 .gitignore 内，不入库）
```

脚本会在同一个 cmd 会话里先 `call vcvars64.bat` 再调 cl.exe（仓库自带 tools\build.ps1 不引导 MSVC，
直接 cl 会死在 D:\work\vulkan\Include\vulkan\vk_platform.h(62): fatal error C1083: 打不开 "stddef.h"）。

## 用法

```
meshlet_split --input <obj> --output <idx> [--max-vertices 64] [--max-triangles 124]
              [--lod-levels 3] [--verify]
```

输入用例（`Resources/**` 只读，不修改）：

| 用例 | 规模 | 用途 |
| --- | --- | --- |
| `Resources\Models\teapot.obj` | 599 v / 1056 三角面 | 基线用例 |
| `Resources\Models\sphere.obj` | 4225 v / 4096 四边形 | 规模用例（fan 三角化后 8192 面，焊点后 8128，丢弃 64 个极点退化面） |

```powershell
build\meshlet\meshlet_split.exe --input Resources\Models\teapot.obj ^
    --output build\meshlet\teapot.idx --max-vertices 64 --max-triangles 124 --lod-levels 3 --verify
```

`--verify` 写完后重新读回文件逐字段校验，打印每簇统计（顶点/三角/层级/误差）与边界共享计数，
全部通过时末行是 `[meshlet-split] PASS`（退出码 0）；任何一条不过打 `[meshlet-split] FAIL: ...` 并以非 0 退出。

## 文件布局（v1，小端）

```
[0]  magic = 0x4C43534D ("MSCL")     [4]  version = 1
[8]  clusterCount                     [12] vertexCount
[16] indexCount                       [20] lodCount
[24] sourceTriangles                  [28] fileFlags = 0
随后 clusterCount * 48B  MeshletClusterPacked（逐字照 src/Render/Meshlet.h）
随后 vertexCount  * 12B float3 全局顶点表
随后 indexCount   * 1B  u8 全局索引数组
文件大小 == 32 + 48*clusterCount + 12*vertexCount + 1*indexCount
```

字段填充约定：

- `index` 是簇局部 u8 索引，解析为 `globalVertex[cluster.vertexOffset + index]`；
  全局顶点表 = 各簇顶点切片按 cluster 顺序首尾相接（同一位置在不同簇各存一份，逐位相同）。
  瓶颈是 8 位索引，只有簇局部编号才装得下 64 顶点。
- `indexBits` 取该簇实际所需的最小位宽（vertexCount-1 < 2^bits，1..8）。
- `positionOffset` 写 encodePositionOffset(0) == 0：v1 不做位置网格量化，顶点表存原始 float32。
- `reserved[3] = 0`、`fileFlags = 0`；`sourceTriangles` = 焊点并剔除退化面后的三角形数。
- `boundsCenter/boundsRadius` 是该簇顶点切片的 AABB 中心与到中心的最大距离。
- `lodError` 是世界单位误差上界，叶簇为 0，非叶簇 = max(子簇最大误差, 本层折叠边长)。

## 层级约定（v1 字段里没有父子指针，靠可复现的分组约定）

- 簇按 level-major 排列：level 0 在最前，同层内按生成顺序。
- level L+1 的第 i 簇拥有 level L 的 [4*i, min(4*i+4, N_L)) 这些子簇，N_{L+1} = ceil(N_L/4)。
- 链在「某层只剩 1 簇」或「达到 --lod-levels」时停止；lodCount = 实际层数，必须 ≥2。
- flags：level 0 置 kClusterFlagLeaf，其余层置 kClusterFlagHasParent（顶层是链的根，
  按验收条款「非叶置 kClusterFlagHasParent」同样打这个标记）。
- 父簇的三角形集合 = 子簇并集经确定性半边折叠简化后的结果；--verify 会重算并逐三角形比对。

## 确定性

同一输入连跑两次，输出文件字节完全相同：

- 焊点、邻接、边界前沿、边队列全部用有序容器（std::map / std::set / std::multiset），不依赖 unordered_* 的迭代序；
- 所有并列比较都有全序打破平手（三角形按索引升序、边按 (len2, a, b)、折叠保留较小顶点 id）；
- 写文件前每簇顶点按位置位模式排序（canonicalizeCluster），父层从规范化后的子层构建；
- 不读时间戳、不用随机数；--verify 会重建两遍并和磁盘字节逐字节比对。

## 验收映射

| 条款 | 断言位置 |
| --- | --- |
| 1 每簇 ≤64 顶点 / ≤124 三角 | verifyAll 每簇 vertexCount / triangleCount 检查 |
| 2 边界共享、位置逐位相同 | level 0 三角形位置集合 == 焊点输入三角形集合；跨簇位置按位统计共享数 |
| 3 无退化三角形 | 每三角形三索引互异且 area2 > 0 |
| 4 indexBits ≤8 且 max index < 2^bits | 每簇 indexBits 范围 + 实际最大索引 |
| 5 层级自洽 | 层带连续、层大小 4:1、lodError 单调不减、父簇重算并比三角形集合 |
| 6 确定性 | 两次重建字节一致且与磁盘文件一致 |
| 7 头字段自洽 | magic/version/count 求和/文件大小公式/切片首尾相接/reserved=0 |
| 8 PASS 条件 | verifyAll 返回 true 才打印 [meshlet-split] PASS |
