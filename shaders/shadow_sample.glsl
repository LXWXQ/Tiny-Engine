// P7-3 接触硬化软阴影（决策 208）。
//
// 传统 PCSS 在「深度图」上找平均遮挡深度再换算半影，好处是接触处自然变硬。
// 这份实现把它搬到虚拟阴影图（VSM）的页内：页是独立瓦片，核必须夹在页内，
// 否则会采到图集里根本不相邻的另一页（P4-6 的教训）。
//
// 半影宽度的推导链条（全部用页内已有数据，不引入新的 GPU 资源）：
//   1. 5x5 blocker 搜索，得到平均遮挡深度 avgBlocker；
//   2. 世界深度差 worldGap = (depthRef - avgBlocker) * depthRange；
//   3. 纹素半影 = worldGap / texelWorld * 0.5，夹到 [1, maxPenumbra]。
// depthRange 与 texelWorld 都由调用方从该级矩阵反解，所以四级 clipmap 共用一份代码。
//
// 接触点（worldGap ≈ 0）退化成 1 纹素：阴影边缘与几何接触处一样锐利；
// 遮挡物离开得越远半影越宽，直到 maxPenumbra 封顶。这就是「接触硬化」的定义。

// Vogel 盘上的 12 个采样点，按 seed 旋转，避免固定花纹（阴影边缘出现规则条纹）。
float ContactHardeningShadow(sampler2D atlas, vec2 atlasUV, vec2 texel, vec2 pageMin, vec2 pageMax,
                             float depthRef, float depthRange, float texelWorld,
                             float maxPenumbraTexels, float seed) {
    const float searchStep = max(maxPenumbraTexels, 1.0) * 0.5;

    float blockerSum = 0.0;
    float blockerCount = 0.0;
    for (int y = -2; y <= 2; ++y) {
        for (int x = -2; x <= 2; ++x) {
            vec2 tap = clamp(atlasUV + vec2(x, y) * texel * searchStep, pageMin, pageMax);
            float stored = texture(atlas, tap).r;
            if (depthRef > stored) {
                blockerSum += stored;
                blockerCount += 1.0;
            }
        }
    }
    if (blockerCount < 0.5)
        return 1.0;   // 这一片没有遮挡物：完全受光

    const float avgBlocker = blockerSum / blockerCount;
    const float worldGap = max(depthRef - avgBlocker, 0.0) * depthRange;
    // 0.15 是「半影换算率」的工程折中：完全按物理算的话，1 米深度差在 VSM 的 1 厘米纹素上
    // 会摊到 100 纹素以上，12 抽根本盖不住；这里压到约 15 纹素，视觉上仍随距离连续变软。
    const float penumbra = clamp(worldGap / max(texelWorld, 1e-6) * 0.15, 1.0, maxPenumbraTexels);

    float lit = 0.0;
    const float goldenAngle = 2.39996323;
    for (int i = 0; i < 12; ++i) {
        const float r = sqrt((float(i) + 0.5) / 12.0) * penumbra;
        const float a = float(i) * goldenAngle + seed;
        vec2 tap = clamp(atlasUV + vec2(cos(a), sin(a)) * r * texel, pageMin, pageMax);
        float stored = texture(atlas, tap).r;
        lit += depthRef <= stored ? 1.0 : 0.0;
    }
    return lit / 12.0;
}
