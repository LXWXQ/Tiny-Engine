---
id: RTR4-KB/MAP-task
title: RTR4 渲染知识库 · 任务映射
type: reference
scope: 空（外部参考：RTR4 中文版）
read-when: 带着具体渲染效果/优化需求，找该读哪些节文件时
size: ~205 行
updated: 2026-12-02
---

# 任务 → 文件 映射

> 路径相对 `RTR4-KB/`。每条给出 1–3 个文件，按顺序读即可覆盖该任务的实现所需。
> 标 ★ 的是该任务的主文件，其余为补充。

## A. 引擎骨架与管线

| 任务 | 读 |
|---|---|
| 设计渲染器分层（应用/几何/光栅/像素） | ★`02-pipeline/02.1-渲染管线的架构.md`、`02-pipeline/02.3-几何处理阶段.md`、`02-pipeline/02.5-像素处理阶段.md` |
| 判断当前帧卡在哪个阶段 | ★`18-optimization/18.2-定位性能瓶颈.md`、`02-pipeline/02.6-回顾整个管线.md` |
| 建性能度量体系（GPU timer、帧捕获） | ★`18-optimization/18.3-性能测量.md`、`18-optimization/18.1-分析和调试工具.md` |
| 逐项优化清单（batch/状态/overdraw/带宽） | ★`18-optimization/18.4-优化.md` |
| 多线程渲染（渲染线程 / 命令缓冲） | ★`18-optimization/18.5-多处理.md` |
| 着色器阶段选型（VS/GS/CS/细分） | ★`03-gpu/03.3-可编程着色器阶段.md`、`03-gpu/03.6-曲面细分阶段.md`、`03-gpu/03.10-计算着色器.md` |
| 用 compute 做后处理 / GPU 端数据 | ★`03-gpu/03.10-计算着色器.md` |
| 理解 warp/wavefront 与占用率 | ★`03-gpu/03.1-数据并行结构.md`、`23-hardware/23.3-延迟和占用率.md` |

## B. 变换与几何

| 任务 | 读 |
|---|---|
| 统一矩阵约定（行/列主序、左乘右乘） | ★`04-transforms/04.1-基本变换.md`、`01-intro/01.2-符号和定义.md` |
| 相机/视图矩阵与投影矩阵 | ★`04-transforms/04.7-投影.md` |
| 修 z-fighting / 深度精度 | ★`04-transforms/04.7-投影.md`、`23-hardware/23.7-深度剔除、测试和缓冲.md` |
| 骨骼蒙皮（顶点混合） | ★`04-transforms/04.4-顶点混合.md` |
| 四元数插值与朝向 | ★`04-transforms/04.3-四元数.md` |
| 顶点动画 / 形变动画 | `04-transforms/04.5-变形.md`、`04-transforms/04.6-几何缓存回放.md` |
| 正交/透视、斜投影、镜像相机 | `04-transforms/04.2-特殊的矩阵变换和操作.md` |

## C. 着色与材质（PBR）

| 任务 | 读 |
|---|---|
| 写一个正确的 PBR 材质 shader | ★`09-pbr/09.8-表面反射的BRDF模型.md`、`09-pbr/09.7-微表面理论.md`、`09-pbr/09.5-菲涅尔反射.md` |
| 选 NDF（GGX vs Beckmann vs Blinn-Phong） | ★`09-pbr/09.8-表面反射的BRDF模型.md` |
| 处理能量守恒 / kD 与 kS 分配 | ★`09-pbr/09.3-TheBRDF.md`、`09-pbr/09.7-微表面理论.md` |
| 各向异性材质（拉丝金属、头发高光） | `09-pbr/09.8-表面反射的BRDF模型.md`、`14-volumetric/14.7-毛发和皮毛.md` |
| 布料（天鹅绒/丝绸） | ★`09-pbr/09.10-布料的BRDF模型.md` |
| 皮肤 / 蜡 / 大理石（SSS） | ★`09-pbr/09.9-次表面散射的BRDF模型.md`、`14-volumetric/14.6-次表面散射.md` |
| 清漆/涂层/湿润表面（分层材质） | ★`09-pbr/09.12-分层材质.md` |
| 混合材质（泥土+金属、遮罩混合） | `09-pbr/09.13-混合和过滤材质.md` |
| 光的物理量与单位换算 | ★`09-pbr/09.1-光的物理学.md`、`08-light-color/08.1-光量.md` |
| 基础光照模型（Lambert/Blinn-Phong）入门 | ★`05-shading-basics/05.1-着色模型.md`、`05-shading-basics/05.3-实现着色模型.md` |
| 点光/聚光/平行光与衰减 | ★`05-shading-basics/05.2-光源.md` |

## D. 纹理与采样

| 任务 | 读 |
|---|---|
| 纹理坐标/wrap/filter/mip 全链路 | ★`06-texturing/06.1-纹理管线.md`、`06-texturing/06.2-图像纹理.md` |
| 修摩尔纹 / 远处纹理闪烁 | ★`06-texturing/06.2-图像纹理.md`（mip 与各向异性）、`23-hardware/23.8-纹理化.md` |
| 法线贴图与切线空间 | ★`06-texturing/06.7-凹凸映射.md` |
| 视差/陡峭视差/POM 做砖墙凹凸 | ★`06-texturing/06.8-视差映射.md` |
| 程序化噪声纹理（云、木纹、地形） | ★`06-texturing/06.3-程序化纹理.md` |
| 纹理压缩格式与 sRGB 标记 | `06-texturing/06.2-图像纹理.md`、`05-shading-basics/05.6-显示编码.md` |
| 纹理数组/图集/材质映射 | `06-texturing/06.5-材质映射.md` |
| 流水/uv 滚动动画 | `06-texturing/06.4-纹理动画.md` |
| 用纹理当光源（面光近似） | `06-texturing/06.9-纹理光源.md` |

## E. 阴影

| 任务 | 读 |
|---|---|
| 从零实现阴影贴图 | ★`07-shadows/07.4-阴影贴图.md` |
| 消除阴影痤疮 / peter-panning | ★`07-shadows/07.4-阴影贴图.md`（bias 与法线偏移） |
| 硬边锯齿（shadow map 走样） | `07-shadows/07.4-阴影贴图.md`、`07-shadows/07.5-PCF.md` |
| 软阴影（接触硬化） | ★`07-shadows/07.6-PCSS.md`、`07-shadows/07.5-PCF.md` |
| 更便宜的软阴影（VSM/ESM） | ★`07-shadows/07.7-过滤阴影贴图.md` |
| 大场景阴影（级联 CSM） | ★`07-shadows/07.4-阴影贴图.md` |
| 点光源阴影（cube map） | `07-shadows/07.4-阴影贴图.md`、`07-shadows/07.10-其他应用.md` |
| 阴影体（stencil）方案 | ★`07-shadows/07.3-阴影体算法.md` |
| 平面投影阴影（地面贴片） | `07-shadows/07.1-平面阴影.md`、`07-shadows/07.2-曲面上的阴影.md` |
| 体积光/光柱与阴影的配合 | `07-shadows/07.8-体积阴影技术.md`、`14-volumetric/14.3-通用的体渲染.md` |
| 透明物体的阴影 | `07-shadows/07.9-不规则z-buffer.md` |

## F. 光照、IBL 与全局光照

| 任务 | 读 |
|---|---|
| 面光源（软高光、LTC） | ★`10-local-illum/10.1-面光源.md` |
| 环境贴图（cube/等距柱状）与采样 | ★`10-local-illum/10.4-环境映射.md` |
| IBL 镜面反射（split-sum、预滤波 mip） | ★`10-local-illum/10.5-基于图像的高光照明.md` |
| 漫反射环境光（irradiance map / SH） | ★`10-local-illum/10.6-irradiance环境映射.md`、`10-local-illum/10.3-球面函数和半球函数.md` |
| 用 SH 存探针/光照（L2 九系数） | ★`10-local-illum/10.3-球面函数和半球函数.md` |
| IBL 结果不对（过亮/漏光/接缝） | `10-local-illum/10.7-误差来源.md` |
| AO 理论与烘焙 | ★`11-global-illum/11.3-环境光遮蔽.md` |
| 屏幕空间 AO（SSAO/HBAO/GTAO） | ★`11-global-illum/11.3-环境光遮蔽.md` |
| 方向性遮蔽（DO、圆锥追踪） | `11-global-illum/11.4-定向遮蔽.md` |
| 漫反射 GI（LPV / VXGI / SSGI） | ★`11-global-illum/11.5-漫反射全局光照.md` |
| 反射：探针 / 平面反射 / SSR | ★`11-global-illum/11.6-镜面全局光照.md` |
| 渲染方程与路径追踪基础 | ★`11-global-illum/11.1-渲染方程.md`、`11-global-illum/11.2-通用全局光照.md` |
| 统一 GI 方案（离线与运行时合并） | `11-global-illum/11.7-统一方法.md` |

## G. 后处理与图像空间

| 任务 | 读 |
|---|---|
| bloom / 泛光 / 镜头光晕 | ★`12-image-space/12.3-镜头光晕和泛光.md` |
| 景深（bokeh、半分辨率） | ★`12-image-space/12.4-景深.md` |
| 运动模糊（相机/物体） | ★`12-image-space/12.5-运动模糊.md` |
| 时间复用（重投影、历史缓冲） | ★`12-image-space/12.2-重投影技术.md` |
| 基础图像滤波（模糊/降采样/双边） | ★`12-image-space/12.1-图像处理.md` |
| 色调映射与 HDR 显示 | ★`08-light-color/08.2-从场景到屏幕.md` |
| gamma / sRGB / 线性空间正确性 | ★`05-shading-basics/05.6-显示编码.md`、`08-light-color/08.2-从场景到屏幕.md` |
| 抗锯齿方案选型（MSAA/TAA/FXAA） | ★`05-shading-basics/05.4-锯齿和抗锯齿.md` |
| 透明混合与排序 | ★`05-shading-basics/05.5-透明度，Alpha，合成.md` |

## H. 体积、大气、特殊材质

| 任务 | 读 |
|---|---|
| 雾 / 高度雾 | ★`14-volumetric/14.2-特殊的体渲染.md` |
| 体积云（噪声+光照+阴影） | ★`14-volumetric/14.4-天空渲染.md`、`14-volumetric/14.1-光线散射理论.md` |
| 天空与大气散射（Rayleigh/Mie、LUT） | ★`14-volumetric/14.4-天空渲染.md` |
| 散射系数/相函数/透射率推导 | ★`14-volumetric/14.1-光线散射理论.md` |
| 玻璃/水/折射与 OIT | ★`14-volumetric/14.5-半透明表面.md` |
| 毛发/毛发着色（Kajiya-Kay、Marschner） | ★`14-volumetric/14.7-毛发和皮毛.md` |
| 体积渲染统一框架 | `14-volumetric/14.3-通用的体渲染.md`、`14-volumetric/14.8-统一方法.md` |

## I. 性能：剔除、LOD、大场景

| 任务 | 读 |
|---|---|
| 空间数据结构选型（BVH/八叉树/网格） | ★`19-acceleration/19.1-空间数据结构.md` |
| 视锥体剔除 | ★`19-acceleration/19.4-视锥体剔除.md`、`22-intersection/22.14-视锥体相交测试.md` |
| 遮挡剔除（硬件查询 / HZB / 软件光栅） | ★`19-acceleration/19.7-遮挡剔除.md` |
| 小三角形/背面剔除 | `19-acceleration/19.3-背面剔除.md`、`19-acceleration/19.6-细节剔除和小三角形剔除.md` |
| 剔除系统组织（多级流水） | `19-acceleration/19.8-剔除系统.md`、`19-acceleration/19.2-剔除技术.md` |
| LOD 与 popping 抑制 | ★`19-acceleration/19.9-LOD.md` |
| 开放世界/大型场景渲染 | ★`19-acceleration/19.10-渲染大型场景.md` |
| 室内场景门户（portal）剔除 | `19-acceleration/19.5-入口剔除.md` |

## J. 着色架构（延迟/分块/聚类）

| 任务 | 读 |
|---|---|
| 延迟着色与 G-buffer 设计 | ★`20-efficient-shading/20.1-延迟着色.md` |
| 多光源场景选分块还是聚类 | ★`20-efficient-shading/20.3-分块着色（TiledShading）.md`、`20-efficient-shading/20.4-聚类着色（ClusteredShading）.md` |
| 贴花（子弹孔、血迹、投影） | ★`20-efficient-shading/20.2-贴花渲染.md` |
| 延迟纹理 / visibility buffer | ★`20-efficient-shading/20.5-延迟纹理.md` |
| 对象空间/纹理空间着色（皮肤、布料细节） | `20-efficient-shading/20.6-对象空间和纹理空间着色.md` |

## K. 硬件与算账

| 任务 | 读 |
|---|---|
| 估算带宽/填充率预算 | ★`23-hardware/23.4-内存架构和总线.md`、`23-hardware/23.6-颜色缓冲.md` |
| 判断 IMR 与 TBDR 的差异后果 | ★`23-hardware/23.9-架构.md` |
| 移动端/主机优化（tile 架构） | `23-hardware/23.9-架构.md`、`23-hardware/23.10-案例分析.md` |
| early-Z / Hi-Z 失效排查 | ★`23-hardware/23.7-深度剔除、测试和缓冲.md` |
| 光栅化规则（像素中心、保守光栅） | `23-hardware/23.1-光栅化.md` |
| 纹理缓存/压缩硬件行为 | `23-hardware/23.5-缓存和压缩.md`、`23-hardware/23.8-纹理化.md` |

## L. 光线追踪

| 任务 | 读 |
|---|---|
| RT 管线接入（与光栅混合） | ★`26-raytracing/26.1-光线追踪基础.md`、`26-raytracing/26.2-光线追踪着色器.md` |
| 建 BLAS/TLAS 与更新代价 | ★`26-raytracing/26.3-顶层和底层加速结构.md` |
| RT 性能差（发散、warp 利用率低） | ★`26-raytracing/26.4-一致性.md` |
| 降噪（SVGF/时间累积/鬼影） | ★`26-raytracing/26.5-降噪.md` |
| RT 阴影/反射/AO 的具体做法 | `26-raytracing/26.2-光线追踪着色器.md`、`26-raytracing/26.1-光线追踪基础.md` |
| RT 纹理 LOD 与 ray cone | `26-raytracing/26.6-纹理过滤.md` |
| RT 硬件架构理解 | `23-hardware/23.11-光线追踪架构.md` |

## M. 几何与内容管线

| 任务 | 读 |
|---|---|
| 网格简化 / 生成 LOD | ★`16-polygonal/16.5-简化.md` |
| 顶点格式与量化压缩 | ★`16-polygonal/16.6-压缩和精度.md`、`16-polygonal/16.4-三角形扇，三角形带和三角形网格.md` |
| 网格清理/焊接/三角化 | `16-polygonal/16.3-整合.md`、`16-polygonal/16.2-曲面细分和三角形划分.md` |
| 曲面细分（Catmull-Clark / PN / GPU tessellation） | ★`17-curves/17.5-细分表面.md`、`17-curves/17.6-高效曲面细分.md` |
| Bezier/NURBS 曲线曲面 | `17-curves/17.1-参数化曲线.md`、`17-curves/17.2-参数化曲面.md` |
| 隐式曲面 / metaball | `17-curves/17.3-隐式表面.md` |

## N. 特效与其它

| 任务 | 读 |
|---|---|
| 粒子系统（排序、软粒子、GPU 粒子） | ★`13-beyond-polygons/13.8-粒子系统.md` |
| 公告牌/朝向相机 | ★`13-beyond-polygons/13.6-广告牌技术.md` |
| 天空盒 | `13-beyond-polygons/13.3-天空盒.md` |
| 体素化 / SVO / 体素 GI | ★`13-beyond-polygons/13.10-体素.md` |
| 点云/点精灵渲染 | `13-beyond-polygons/13.9-点渲染.md` |
| 位移贴图与 PN 三角形 | `13-beyond-polygons/13.7-位移技术.md` |
| 卡通渲染与描边 | ★`15-npr/15.1-卡通着色.md`、`15-npr/15.2-轮廓渲染.md` |
| UI 文字（SDF） | `15-npr/15.5-文本渲染.md` |
| 拾取/射线拾取 | ★`22-intersection/22.1-GPU加速的拾取.md`、`22-intersection/22.8-射线-三角形相交.md` |
| 射线与包围体/三角形相交 | `22-intersection/22.6-射线-球体相交.md`、`22-intersection/22.7-射线-Box相交.md`、`22-intersection/22.8-射线-三角形相交.md` |
| 包围体选型（AABB/OBB/球/k-DOP） | ★`22-intersection/22.3-创建包围体.md`、`22-intersection/22.5-经验法则.md` |
| 视锥体与 Box 相交测试 | `22-intersection/22.14-视锥体相交测试.md`、`22-intersection/22.10-平面-Box相交.md` |
| 物理碰撞（宽/窄阶段、连续 CD） | ★`25-collision/25.1-宽阶段碰撞检测.md`、`25-collision/25.3-窄阶段碰撞检测.md`、`25-collision/25.8-连续碰撞检测.md` |
| VR/AR 渲染（双目、畸变、注视点） | ★`21-vr-ar/21.4-渲染技术.md`、`21-vr-ar/21.2-物理元素.md` |
