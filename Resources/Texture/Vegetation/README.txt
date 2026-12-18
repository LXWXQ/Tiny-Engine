植被贴图（CC0 素材，ambientCG）

文件（4 张，共 2.24 MB）
  leaf_atlas.png     1024x1024  RGBA  sRGB   2x2 阔叶叶簇图集（每格 512，UV 原点左上、v 向下）
  needle_atlas.png   1024x1024  RGBA  sRGB   2x2 针叶枝图集（枝根在格底 v=0、枝梢在格顶 v=1）
  bark_albedo.png     512x512   RGB   sRGB   平铺树皮（树干 UV：u 沿周向 x2，v = 高度 x5）
  grass_atlas.png    1024x1024  RGBA  sRGB   2x2 草簇图集（每格 3–5 根草叶，叶根在格底、叶尖向上）

素材来源（全部 CC0，https://ambientcg.com）
  leaf_atlas    = LeafSet009（6 片单叶裁出后按角度/镜像拼成 4 格变体）
  needle_atlas  = LeafSet019（3 根针叶枝 + 1 根镜像）
  bark_albedo   = Bark012（缩到 512）
  grass_atlas   = Foliage001（9 根单叶按列投影切开，4 格各拼 3–5 根成扇面草簇）
  取各素材的 1K-JPG 包 https://ambientcg.com/get?file=<Asset>_1K-JPG.zip ，解压出：
    <Asset>_1K-JPG_Color.jpg    -> 图集/树皮 RGB
    <Asset>_1K-JPG_Opacity.jpg  -> 图集 alpha（叶片 / 针叶枝 / 草叶）

重新生成（与仓库里的 PNG 字节一致）
  python tools/PrepareVegetationTextures.py --source <压缩包目录或解压目录>
  <source> 里放 LeafSet009_1K-JPG.zip / LeafSet019_1K-JPG.zip / Bark012_1K-JPG.zip / Foliage001_1K-JPG.zip（或已解压目录）

为什么这么处理
  * 颜色外扩：把 RGB 往透明区外扩最多 48 像素（用相邻已填充像素均值），防止 mip / 双线性采样
    把背景色吸到叶片边缘形成黑边。
  * 裁到 alpha 包围盒（阈值 90，留 4 px 边距）再放进 512 单格：各素材在 1K 图里占位大小不一，
    不裁会让叶片在格子里过小、UV 覆盖浪费。
  * 图集 2x2 而不是单张：VegetationGenerator 用每簇/每枝哈希选格子并随机翻转 U/V
    （atlasCellOrigin），四张变体足够打散重复感；针叶枝只占格宽中间 38%（kNeedleAtlasStrip）。
  * 用 Opacity JPG 当 alpha 而不是 PNG 包：1K-JPG 包体积最小；shader 端再按 0.32（阔叶）/
    0.30（针叶）阈值二值化，JPG 边缘噪声无影响。

贴图缺失（任意一张加载失败）时 VegetationPass 回退 1x1 白贴图 + push.textureParams.x = 0，
shader 走原程序化裁形分支，不会崩。细节见 docs/30-systems/vegetation.md。
