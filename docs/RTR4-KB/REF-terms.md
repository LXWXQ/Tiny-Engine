---
id: RTR4-KB/REF-terms
title: RTR4 渲染知识库 · 术语对照
type: reference
scope: 空（外部参考：RTR4 中文版）
read-when: 看英文资料、命名 API/日志、对齐概念时
size: ~226 行
updated: 2026-12-02
---

# 中英术语对照 + 易混辨析

> 用途：看英文资料/论文时对齐概念；给 API、注释、日志命名时统一用词。
> 括号内为该词主要出现的小节编号。

## 管线与硬件
| 中文 | English | 备注 |
|---|---|---|
| 渲染管线 | rendering pipeline | 2.1 |
| 应用阶段 / 几何处理 / 光栅化 / 像素处理 | application / geometry / rasterizer / pixel processing | 2.2–2.5 |
| 图元装配 | primitive assembly | 2.4 |
| 三角形设置 / 遍历 | triangle setup / traversal | 23.1 |
| 早期深度测试 | early-Z | 23.7 |
| 合并阶段 | merger / output merger | 3.9 |
| 统一着色器 | unified shader | 3.3 |
| 波前 / 波 | wavefront / wave / warp | NVIDIA 用 warp，AMD 用 wavefront，32/64 线程 |
| 占用率 | occupancy | 23.3 |
| 立即模式渲染 | immediate mode rendering (IMR) | 23.9 |
| 分块渲染 | tile-based rendering (TBDR) | 23.9 |
| 命令缓冲 | command buffer | 18.5 |
| 顶点/索引缓冲 | vertex/index buffer | 3.5 |
| 实例化 | instancing | 3.5 / 19.10 |
| 保守光栅化 | conservative rasterization | 23.1 |
| 光栅化顺序视图 | rasterizer order view (ROV) | 3.9 |
| 多采样 / 超采样 | MSAA / SSAA | 5.4 |
| 时间抗锯齿 | TAA | 5.4 |
| 解析（多样本合并） | resolve | 3.9 / 5.4 |

## 几何与变换
| 中文 | English | 备注 |
|---|---|---|
| 齐次坐标 | homogeneous coordinates | 4.1 |
| 仿射变换 | affine transform | 4.1 |
| 正交 / 透视投影 | orthographic / perspective projection | 4.7 |
| 视锥体 | view frustum | 19.4 / 22.14 |
| 四元数 | quaternion | 4.3 |
| 欧拉角 | Euler angles | 4.2 |
| 顶点混合 / 蒙皮 | vertex blending / skinning | 4.4 |
| 形变动画 | morphing | 3.5 / 4.5 |
| 几何缓存回放 | geometry cache playback | 4.6 |
| 切线空间 | tangent space | 6.7 |
| 副切线 | bitangent | 6.7 |
| 包围体层级 | bounding volume hierarchy (BVH) | 19.1 |
| 有向包围盒 | oriented bounding box (OBB) | 22.3 |
| 离散有向多面体 | k-DOP | 22.3 |
| 曲面细分 | tessellation | 17.6 |
| 细分曲面 | subdivision surface | 17.5 |

## 着色与材质
| 中文 | English | 备注 |
|---|---|---|
| 双向反射分布函数 | BRDF | 9.3 |
| 双向散射分布函数 | BSDF | 9.3 / 14.7 |
| 渲染方程 | rendering equation | 11.1 |
| 基于物理的着色 | physically based shading (PBS) | 9 |
| 微表面理论 | microfacet theory | 9.7 |
| 法线分布函数 | normal distribution function (NDF) | 9.7 / 9.8 |
| 几何项 / 遮蔽-阴影函数 | geometry term / masking-shadowing | 9.7 |
| 菲涅尔反射 | Fresnel reflectance | 9.5 |
| 掠射角 | grazing angle | 9.5 |
| 反照率 | albedo | 9 |
| 漫反射 | diffuse / Lambertian | 9.3 |
| 镜面反射 | specular | 9.5 |
| 粗糙度 / 金属度 | roughness / metalness | 9.8 |
| 能量守恒 | energy conservation | 9.3 |
| 各向异性 | anisotropic | 9.8 |
| 次表面散射 | subsurface scattering (SSS) | 9.9 / 14.6 |
| 布料光泽 | sheen / cloth BRDF | 9.10 |
| 清漆层 | clearcoat | 9.12 |
| 分层材质 | layered material | 9.12 |
| 折射率 | index of refraction (IOR) | 9.5 |
| 高光波瓣 | specular lobe | 9.8 |
| 漫反射波瓣 | diffuse lobe | 9.3 |

## 光照与全局光照
| 中文 | English | 备注 |
|---|---|---|
| 辐射亮度 | radiance | 8.1 |
| 辐照度 | irradiance | 8.1 |
| 辐射通量 | radiant flux | 8.1 |
| 立体角 | solid angle | 8.1 |
| 半球积分 | hemispherical integration | 9.3 / 10.3 |
| 面光源 | area light | 10.1 |
| 线光源 / 管状光 | tube light / line light | 10.1 |
| 代表点法 | representative point | 10.1 |
| 线性变换余弦 | linearly transformed cosine (LTC) | 10.1 |
| 基于图像的光照 | image-based lighting (IBL) | 10.5 |
| 环境贴图 | environment map | 10.4 |
| 辐照度贴图 | irradiance map | 10.6 |
| 预滤波环境贴图 | prefiltered environment map | 10.5 |
| 分裂求和近似 | split-sum approximation | 10.5 |
| 球谐函数 | spherical harmonics (SH) | 10.3 |
| 全局光照 | global illumination (GI) | 11 |
| 环境光遮蔽 | ambient occlusion (AO) | 11.3 |
| 屏幕空间环境光遮蔽 | SSAO | 11.3 |
| 定向遮蔽 | directional occlusion (DO) | 11.4 |
| 预计算辐射传输 | precomputed radiance transfer (PRT) | 11.5 |
| 光照传播体积 | light propagation volumes (LPV) | 11.5 |
| 体素全局光照 | voxel GI (VXGI) | 11.5 |
| 屏幕空间反射 | screen space reflection (SSR) | 11.6 |
| 反射探针 | reflection probe | 11.6 |
| 平面反射 | planar reflection | 11.6 |
| 路径追踪 | path tracing | 11.2 |
| 辐射度 | radiosity | 11.2 |

## 阴影
| 中文 | English | 备注 |
|---|---|---|
| 阴影贴图 | shadow map | 7.4 |
| 阴影体 | shadow volume | 7.3 |
| 深度偏移 | depth bias / polygon offset | 7.4 / 7.5 |
| 法线偏移 | normal offset | 7.4 |
| 阴影痤疮 | shadow acne | 7.4 |
| 彼得潘现象 | peter-panning | 7.4 |
| 百分比渐近过滤 | percentage-closer filtering (PCF) | 7.5 |
| 百分比渐近软阴影 | PCSS | 7.6 |
| 方差阴影贴图 | variance shadow map (VSM) | 7.7 |
| 指数阴影贴图 | exponential shadow map (ESM) | 7.7 |
| 级联阴影贴图 | cascaded shadow map (CSM) | 7.4 |
| 半影 | penumbra | 7.6 |
| 本影 | umbra | 5.2 / 7.6 |
| 接触硬化 | contact hardening | 7.6 |

## 纹理与图像
| 中文 | English | 备注 |
|---|---|---|
| 纹理坐标 | UV / texture coordinates | 6.1 |
| 寻址模式 | wrap mode | 6.1 |
| 纹理过滤 | texture filtering | 6.2 |
| 三线性过滤 | trilinear filtering | 6.2 |
| 各向异性过滤 | anisotropic filtering | 6.2 |
| 多级渐远纹理 | mipmap | 6.2 |
| 法线贴图 | normal map | 6.7 |
| 凹凸映射 | bump mapping | 6.7 |
| 视差映射 | parallax mapping | 6.8 |
| 高度图 | height map | 6.8 |
| 纹理图集 | texture atlas | 6.5 / 20.5 |
| 纹理数组 | texture array | 6.2 / 6.5 |
| 程序化纹理 | procedural texture | 6.3 |
| 泛光 | bloom | 12.3 |
| 镜头光晕 | lens flare | 12.3 |
| 景深 | depth of field (DoF) | 12.4 |
| 散景 | bokeh | 12.4 |
| 运动模糊 | motion blur | 12.5 |
| 重投影 | reprojection | 12.2 |
| 鬼影 | ghosting | 12.5 |
| 色调映射 | tone mapping | 8.2 |
| 预乘 alpha | premultiplied alpha | 5.5 |

## 体积与特殊材质
| 中文 | English | 备注 |
|---|---|---|
| 吸收 / 外散射 / 内散射系数 | absorption / out-scattering / in-scattering | 14.1 |
| 相位函数 | phase function | 14.1 |
| 光学深度 | optical depth | 14.1 |
| 透光率（也作透射率） | transmittance | 14.1 / 7.8 |
| Beer-Lambert 定律 | Beer-Lambert law | 14.1 |
| 光线步进 | ray marching | 14.3 |
| 光线投射 | ray casting | 11.1 / 13.10 |
| 高度雾 | height fog | 14.2 |
| 瑞利 / 米氏散射 | Rayleigh / Mie scattering | 14.4 |
| 空中透视 | aerial perspective | 14.4 |
| 顺序无关透明 | order-independent transparency (OIT) | 14.5 / 5.5 |
| 深度剥离 | depth peeling | 14.5 |
| 毛发着色 | hair shading (Kajiya-Kay / Marschner) | 14.7 |

## 性能与架构
| 中文 | English | 备注 |
|---|---|---|
| 绘制调用 | draw call | 18.4 |
| 批次 | batch | 18.4 |
| 过度绘制 | overdraw | 18.4 |
| 填充率 | fill rate | 23.7 / 18.4 |
| 带宽 | bandwidth | 23.4 |
| 视锥体剔除 | frustum culling | 19.4 |
| 遮挡剔除 | occlusion culling | 19.7 |
| 背面剔除 | backface culling | 19.3 |
| 入口剔除 | portal culling | 19.5 |
| 细节层次 | level of detail (LOD) | 19.9 |
| 层次 Z 缓冲 | hierarchical Z (Hi-Z) / HZB | 19.7 |
| 延迟着色 | deferred shading | 20.1 |
| G 缓冲 | G-buffer | 20.1 |
| 贴花 | decal | 20.2 |
| 分块着色 | tiled shading | 20.3 |
| 聚类着色 | clustered shading | 20.4 |
| 延迟纹理 | deferred texturing | 20.5 |
| 可见性缓冲 | visibility buffer | 20.5 |
| 前向着色 | forward shading | 20.1 |

## 光线追踪
| 中文 | English | 备注 |
|---|---|---|
| 底层加速结构 | bottom-level acceleration structure (BLAS) | 26.3 |
| 顶层加速结构 | top-level acceleration structure (TLAS) | 26.3 |
| 任意命中着色器 | any-hit shader | 26.2 |
| 最近命中着色器 | closest-hit shader | 26.2 |
| 未命中着色器 | miss shader | 26.2 |
| 相交着色器 | intersection shader | 26.2 |
| 一致性 | coherence | 26.4 |
| 降噪 | denoising | 26.5 |
| 时间累积 | temporal accumulation | 26.5 |
| 光线锥 | ray cone | 26.6 |
| 重排序 | ray reordering / sorting | 26.4 |

## 易混辨析（最常被搞错的 10 组）

1. **辐照度 `E` vs 辐射亮度 `L`**：`E` 是"落到单位面积的总功率"，`L` 是"某方向单位立体角单位投影面积的功率"。渲染方程积分的是 `L`，乘 `(n·l)` 才变成 `E`。混用必然导致差 π 或差余弦。
2. **BRDF vs BSDF**：BRDF 只含反射（`f_r`，单位 `sr⁻¹`）；BSDF = BRDF + BTDF（含透射）。玻璃/皮肤用 BSDF。
3. **PCF vs PCSS vs VSM**：PCF 是固定核多次比较（核越大越软但固定，不随距离变化）；PCSS 先找遮挡体平均深度再算核大小（有接触硬化，但 blocker search 贵）；VSM/ESM 用矩/指数近似让硬件过滤生效（可 mipmap 化，但有漏光）。
4. **MSAA vs SSAA vs TAA**：MSAA 只对几何边缘多点采样、着色仍每像素一次；SSAA 全画面超采样（贵）；TAA 用历史帧抖动累积（覆盖面广但有鬼影/拖影）。
5. **各向异性过滤 vs 各向异性 BRDF**：前者是纹理采样沿视线投影方向拉长（消除掠射糊），后者是材质微观结构有方向（拉丝金属），两者无关。
6. **延迟着色 vs 延迟纹理**：前者延迟的是**着色**（G-buffer 存材质参数）；后者延迟的是**纹理采样**（G-buffer 存 UV+材质 ID，着色时再取纹理），用于省带宽和材质多样性。
7. **视锥体剔除 vs 遮挡剔除**：前者只测"在不在视野内"，后者测"被不被挡住"，后者需要深度信息（HZB/查询），更贵但收益更大。
8. **预乘 alpha vs 直通 alpha**：预乘存 `(r·a, g·a, b·a, a)`，插值和合成正确；直通 alpha 在 mipmap/双线性时会出黑边。
9. **线性空间 vs sRGB**：所有光照/滤波必须在解码后的线性值上做；对 sRGB 纹理直接插值 = 变暗错误。
10. **IBL vs GI**：IBL 是"用环境贴图当作远处光照"（只处理入射，不含场景内互相反射）；GI 含多次反弹。SSR 属于"屏幕空间内的 GI 近似"。
