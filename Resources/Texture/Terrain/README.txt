地形八层材质贴图（terrain set 2 用其中的 albedo/normal，height+roughness 在 CPU 侧打包成一张）

文件（32 张，共 35.55 MB）
  albedo_<layer>.png     1024x1024  RGB   sRGB
  normal_<layer>.png     1024x1024  RGB   线性（DirectX 法线）
  height_<layer>.png      512x512   L     线性
  roughness_<layer>.png   512x512   L     线性
  <layer> 顺序固定（= bind 顺序，决策 240）：sand / grass / rock / snow / dirt / forest / gravel / drygrass

素材来源（全部 CC0，https://ambientcg.com）
  sand     = Ground054
  grass    = Grass004
  rock     = Rock058
  snow     = Snow010A
  dirt     = Ground048
  forest   = Ground020
  gravel   = Gravel041
  drygrass = Grass004 的 albedo 重新染成枯黄（height/normal/roughness 复用 Grass004；详见 tools/PrepareTerrainTextures.py 的 _drygrass）
  取各素材的 1K-JPG 包 https://ambientcg.com/get?file=<Asset>_1K-JPG.zip ，解压出：
    <Asset>_1K-JPG_Color.jpg        -> albedo_<layer>.png    （缩到 1024）
    <Asset>_1K-JPG_NormalDX.jpg     -> normal_<layer>.png    （缩到 1024）
    <Asset>_1K-JPG_Displacement.jpg -> height_<layer>.png    （缩到 512）
    <Asset>_1K-JPG_Roughness.jpg    -> roughness_<layer>.png （缩到 512）

重新生成（与仓库里的 PNG 字节一致）
  python tools/PrepareTerrainTextures.py --source <解压目录>
  <解压目录>/<Asset>/<Asset>_1K-JPG_*.jpg

为什么这么处理
  * height 归一到 mean 0.5 / std 0.22：各层位移图的绝对电平不同（沙 mean 0.65、草 mean 0.34），
    原样用会让沙在每个交界处靠扫描偏置压过草。归一化后只比"谁高"。
  * roughness 重映射到目标 mean/std（沙 0.86/0.04、草 0.80/0.06、岩 0.72/0.10、雪 0.55/0.06、
    泥土 0.86/0.05、森林 0.82/0.07、砾石 0.78/0.08、枯草 0.88/0.05）：
    扫描自带的粗糙度有偏置（Grass004 平均 0.26 = 湿草地的镜面感），放到 30 m 山坡上就是塑料感。
  * 用 NormalDX 而不是 NormalGL：shader 把法线贴图的 G 当 +V（stb_image 行序自上而下，+V 朝图像
    下方），切线空间 Y 取 -d(height)/dV —— 是 DirectX 约定，换成 GL 会把每块起伏的光照打反。
  * 新增四层（dirt/forest/gravel/drygrass）只从草地区域按湿度/坡度/海拔切权重（shader 内
    climateMoist/climateMid/climateFine），不参与沙/岩/雪的判定。

缺任意一张 PNG 时 TerrainMaterial 整套回退程序化纹理（TerrainTextureGenerator，8 层 × 256²），
所以删文件不会崩，只是退回纯程序化观感。细节见 docs/30-systems/terrain-materials.md。
