#include "Scene/SceneComponents.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace scene
{
namespace
{

template <typename T>
PropertyDescriptor boolProperty(std::string name, std::string label, bool T::*member,
                               std::string tooltip)
{
    PropertyDescriptor property = makeProperty<T>(
        std::move(name), std::move(label), PropertyType::Bool,
        [member](const T& component) { return PropertyValue::fromBool(component.*member); },
        [member](T& component, const PropertyValue& value)
        {
            component.*member = value.asBool();
        });
    return withTooltip(std::move(property), std::move(tooltip));
}

template <typename T>
PropertyDescriptor floatProperty(std::string name, std::string label, float T::*member,
                                 float minimum, float maximum, float dragSpeed,
                                 std::string tooltip)
{
    PropertyDescriptor property = makeProperty<T>(
        std::move(name), std::move(label), PropertyType::Float,
        [member](const T& component) { return PropertyValue::fromFloat(component.*member); },
        [member](T& component, const PropertyValue& value)
        {
            component.*member = value.asFloat();
        });
    property = withRange(std::move(property), minimum, maximum, dragSpeed);
    return withTooltip(std::move(property), std::move(tooltip));
}

template <typename T>
PropertyDescriptor vec3Property(std::string name, std::string label, glm::vec3 T::*member,
                                std::string tooltip)
{
    PropertyDescriptor property = makeProperty<T>(
        std::move(name), std::move(label), PropertyType::Vec3,
        [member](const T& component) { return PropertyValue::fromVec3(component.*member); },
        [member](T& component, const PropertyValue& value)
        {
            component.*member = value.asVec3();
        });
    return withTooltip(std::move(property), std::move(tooltip));
}

template <typename T>
PropertyDescriptor colorProperty(std::string name, std::string label, glm::vec4 T::*member,
                                 std::string tooltip)
{
    PropertyDescriptor property = makeProperty<T>(
        std::move(name), std::move(label), PropertyType::Color,
        [member](const T& component) { return PropertyValue::fromColor(component.*member); },
        [member](T& component, const PropertyValue& value)
        {
            component.*member = value.asColor();
        });
    return withTooltip(std::move(property), std::move(tooltip));
}

template <typename T>
PropertyDescriptor intProperty(std::string name, std::string label, int T::*member,
                               int minimum, int maximum, std::string tooltip)
{
    PropertyDescriptor property = makeProperty<T>(
        std::move(name), std::move(label), PropertyType::Int,
        [member](const T& component) { return PropertyValue::fromInt(component.*member); },
        [member, minimum, maximum](T& component, const PropertyValue& value)
        {
            component.*member = std::clamp(value.asInt(), minimum, maximum);
        });
    property = withRange(std::move(property), static_cast<float>(minimum),
                         static_cast<float>(maximum), 1.0f);
    return withTooltip(std::move(property), std::move(tooltip));
}

// SSAO 核大小必须是 4..64 的偶数，否则采样循环里会出现 0 长度或半采样。
template <typename T>
PropertyDescriptor kernelProperty(std::string name, std::string label, int T::*member)
{
    PropertyDescriptor property = makeProperty<T>(
        std::move(name), std::move(label), PropertyType::Int,
        [member](const T& component) { return PropertyValue::fromInt(component.*member); },
        [member](T& component, const PropertyValue& value)
        {
            int kernel = std::clamp(value.asInt(), 4, 64);
            if ((kernel % 2) != 0)
                ++kernel;
            component.*member = kernel;
        });
    property = withRange(std::move(property), 4.0f, 64.0f, 1.0f);
    return withTooltip(std::move(property),
                       "采样核大小（4..64 偶数）。越大越平滑，开销也越高");
}

ComponentOptions sceneScopeOptions()
{
    ComponentOptions options;
    options.scope = ComponentScope::Scene;
    return options;
}

} // namespace

void registerSceneComponents(ComponentRegistry& registry)
{
    const ComponentOptions sceneOptions = sceneScopeOptions();

    registry.add(makeComponentDescriptor<SceneEnvironmentComponent>(
        "scene.environment", "场景环境", "场景环境",
        {
            boolProperty<SceneEnvironmentComponent>("enabled", "启用", &SceneEnvironmentComponent::enabled,
                                                   "关闭后曝光与方向光回到引擎默认值"),
            floatProperty<SceneEnvironmentComponent>("exposure", "曝光", &SceneEnvironmentComponent::exposure,
                                                    0.1f, 6.0f, 0.01f,
                                                    "整体亮度。Bloom 在曝光之后，调这里不会让辉光跟着跳"),
            floatProperty<SceneEnvironmentComponent>("renderScale", "渲染分辨率", &SceneEnvironmentComponent::renderScale,
                                                    0.5f, 1.0f, 0.005f,
                                                    "动态分辨率：0.5 = 一半像素渲染再上采样，掉帧时先降这个"),
            vec3Property<SceneEnvironmentComponent>("lightDirection", "方向光方向", &SceneEnvironmentComponent::lightDirection,
                                                    "写回渲染器前会归一化；全零会被忽略"),
            colorProperty<SceneEnvironmentComponent>("lightColor", "方向光颜色", &SceneEnvironmentComponent::lightColor,
                                                     "太阳/主光颜色。Alpha 不使用，强度在下一项"),
            floatProperty<SceneEnvironmentComponent>("lightIntensity", "方向光强度", &SceneEnvironmentComponent::lightIntensity,
                                                     0.0f, 4.0f, 0.01f, "主光强度；0 等于只剩环境光"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneShadowsComponent>(
        "scene.shadows", "阴影", "光照",
        {
            boolProperty<SceneShadowsComponent>("enabled", "启用", &SceneShadowsComponent::enabled,
                                                "关闭后场景不再投射方向光阴影"),
            floatProperty<SceneShadowsComponent>("distance", "阴影距离", &SceneShadowsComponent::distance,
                                                 20.0f, 200.0f, 1.0f,
                                                 "方向光阴影的覆盖半径。越大覆盖越远，单像素精度越低"),
            floatProperty<SceneShadowsComponent>("strength", "阴影强度", &SceneShadowsComponent::strength,
                                                 0.0f, 1.0f, 0.01f,
                                                 "0 = 无阴影，1 = 全黑；默认留一点环境光避免贴纸感"),
            withEnumOptions(
                intProperty<SceneShadowsComponent>("filterMode", "阴影滤波",
                    &SceneShadowsComponent::filterMode, 0, 1,
                    "PCF：固定 5x5 核，开销低、边缘较硬\nPCSS：先找遮挡物再按距离扩大核，接触处硬、远处软"),
                {"PCF", "PCSS (软阴影)"}),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneBloomComponent>(
        "scene.bloom", "Bloom 辉光", "后处理",
        {
            boolProperty<SceneBloomComponent>("enabled", "启用", &SceneBloomComponent::enabled,
                                              "高亮区域溢出的柔光；关闭后亮部边缘更硬"),
            floatProperty<SceneBloomComponent>("threshold", "阈值", &SceneBloomComponent::threshold,
                                               0.0f, 8.0f, 0.05f, "高于该亮度的像素参与辉光"),
            floatProperty<SceneBloomComponent>("knee", "膝部", &SceneBloomComponent::knee,
                                               0.0f, 1.0f, 0.01f, "阈值附近的柔化范围，避免硬切"),
            floatProperty<SceneBloomComponent>("intensity", "强度", &SceneBloomComponent::intensity,
                                               0.0f, 2.0f, 0.005f, "辉光叠加量"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneSsaoComponent>(
        "scene.ssao", "SSAO 环境遮蔽", "后处理",
        {
            boolProperty<SceneSsaoComponent>("enabled", "启用", &SceneSsaoComponent::enabled,
                                             "屏幕空间环境遮蔽：缝隙/接触处变暗"),
            floatProperty<SceneSsaoComponent>("radius", "半径", &SceneSsaoComponent::radius,
                                              0.05f, 2.0f, 0.01f, "世界空间采样半径"),
            floatProperty<SceneSsaoComponent>("bias", "偏移", &SceneSsaoComponent::bias,
                                              0.0f, 0.2f, 0.001f, "深度比较偏移，太小会出现自遮蔽噪点"),
            kernelProperty<SceneSsaoComponent>("kernelSize", "采样核", &SceneSsaoComponent::kernelSize),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneSsrComponent>(
        "scene.ssr", "SSR 屏幕空间反射", "后处理",
        {
            boolProperty<SceneSsrComponent>("enabled", "启用", &SceneSsrComponent::enabled,
                                            "近场屏幕内反射；屏幕外仍交给平面反射/环境图"),
            floatProperty<SceneSsrComponent>("maxDistance", "最大距离", &SceneSsrComponent::maxDistance,
                                             50.0f, 500.0f, 1.0f, "超过该距离的反射不再计算"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneMotionBlurComponent>(
        "scene.motionBlur", "运动模糊", "后处理",
        {
            boolProperty<SceneMotionBlurComponent>("enabled", "启用", &SceneMotionBlurComponent::enabled,
                                                   "按相机/物体速度做屏幕空间拖影"),
            floatProperty<SceneMotionBlurComponent>("strength", "强度", &SceneMotionBlurComponent::strength,
                                                    0.0f, 3.0f, 0.01f, "拖影长度倍数"),
            floatProperty<SceneMotionBlurComponent>("maxRadius", "最大半径", &SceneMotionBlurComponent::maxRadius,
                                                    0.0f, 0.2f, 0.001f, "屏幕空间拖影上限，避免快速转身糊成一片"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneTaaComponent>(
        "scene.taa", "TAA 时域抗锯齿", "后处理",
        {
            boolProperty<SceneTaaComponent>("enabled", "启用", &SceneTaaComponent::enabled,
                                            "亚像素抖动 + 历史帧混合；远处几何边缘和树叶闪烁主要靠它"),
            floatProperty<SceneTaaComponent>("blend", "历史混合", &SceneTaaComponent::blend,
                                             0.0f, 0.98f, 0.005f, "历史帧权重；越高越稳，运动时可能拖影"),
            floatProperty<SceneTaaComponent>("jitterScale", "抖动缩放", &SceneTaaComponent::jitterScale,
                                             0.0f, 1.5f, 0.005f, "亚像素抖动幅度；0 等于关闭时域累积"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneWaterComponent>(
        "scene.water", "水面", "水体",
        {
            boolProperty<SceneWaterComponent>("enabled", "启用", &SceneWaterComponent::enabled,
                                              "Lighting 之后的透明通道；只有地形/体素存在时才绘制"),
            floatProperty<SceneWaterComponent>("level", "海平面高度", &SceneWaterComponent::level,
                                               -10.0f, 20.0f, 0.05f,
                                               "世界 Y。地形默认 0~25m，2m 会在低洼处形成湖泊"),
            floatProperty<SceneWaterComponent>("waveStrength", "波浪强度", &SceneWaterComponent::waveStrength,
                                               0.0f, 2.0f, 0.01f, "0 = 静止镜面"),
            floatProperty<SceneWaterComponent>("waveSpeed", "波浪速度", &SceneWaterComponent::waveSpeed,
                                               0.0f, 2.0f, 0.01f, "波浪动画速度"),
            boolProperty<SceneWaterComponent>("planarReflection", "平面反射", &SceneWaterComponent::planarReflection,
                                              "半分辨率镜像反射，远水能映出对岸；关闭后只用环境贴图"),
            boolProperty<SceneWaterComponent>("underwater", "水下效果", &SceneWaterComponent::underwater,
                                              "相机低于水平面时整帧偏青 + 折射扰动；关掉只是不做水下后处理"),
            floatProperty<SceneWaterComponent>("bendScale", "折射扰动", &SceneWaterComponent::bendScale,
                                               0.0f, 3.0f, 0.05f, "水下时的屏幕扰动幅度；0 = 不扰动"),
            floatProperty<SceneWaterComponent>("causticStrength", "焦散强度", &SceneWaterComponent::causticStrength,
                                               0.0f, 2.0f, 0.05f, "水下物体上的焦散条纹；0 = 关"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneFogComponent>(
        "scene.fog", "距离雾", "后处理",
        {
            boolProperty<SceneFogComponent>("enabled", "启用", &SceneFogComponent::enabled,
                                            "远处地形/水面/玻璃向地平线颜色淡出"),
            floatProperty<SceneFogComponent>("start", "起始距离", &SceneFogComponent::start,
                                             0.0f, 500.0f, 1.0f, "雾开始出现的距离；近处保持完全清晰"),
            floatProperty<SceneFogComponent>("density", "密度", &SceneFogComponent::density,
                                             0.0f, 0.003f, 0.00001f,
                                             "1/m。0.00045 约 1km 处 34%、4km 处 83%；0 等于关闭"),
            floatProperty<SceneFogComponent>("heightFalloff", "高度衰减", &SceneFogComponent::heightFalloff,
                                             0.0f, 1.0f, 0.005f,
                                             "1/m。低处浓、高处淡（以世界 y=0 为参考面）；0 = 均匀雾，即旧画面"),
            floatProperty<SceneFogComponent>("anisotropy", "各向异性", &SceneFogComponent::anisotropy,
                                             -0.95f, 0.95f, 0.01f,
                                             "HG 相函数 g。>0 朝太阳时雾更亮（地平线太阳附近泛白），0 = 各向同性"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneCloudsComponent>(
        "scene.clouds", "体积云", "大气",
        {
            boolProperty<SceneCloudsComponent>("enabled", "启用", &SceneCloudsComponent::enabled,
                                               "在 Lighting 之后、透明通道之前混入 HDR 的云层"),
            floatProperty<SceneCloudsComponent>("coverage", "云量", &SceneCloudsComponent::coverage,
                                                0.0f, 1.0f, 0.005f,
                                                "天空被云覆盖的比例。0.45 约一半天空有云，1 接近全阴"),
            floatProperty<SceneCloudsComponent>("density", "密度", &SceneCloudsComponent::density,
                                                0.0f, 3.0f, 0.01f,
                                                "消光强度。越大云越厚、越不透光；0 等于没有云"),
            floatProperty<SceneCloudsComponent>("baseHeight", "云底高度", &SceneCloudsComponent::baseHeight,
                                                10.0f, 800.0f, 1.0f,
                                                "云层底部的世界高度（米）。相机需要在这个高度以下才能看到云顶"),
            floatProperty<SceneCloudsComponent>("thickness", "云层厚度", &SceneCloudsComponent::thickness,
                                                5.0f, 500.0f, 1.0f,
                                                "云底到云顶的距离（米）。越厚越容易形成高耸的积云"),
            floatProperty<SceneCloudsComponent>("speed", "风速", &SceneCloudsComponent::speed,
                                                0.0f, 40.0f, 0.1f,
                                                "云层水平漂移速度（米/秒）。只改变采样偏移，不影响几何"),
            floatProperty<SceneCloudsComponent>("absorption", "光吸收", &SceneCloudsComponent::absorption,
                                                0.0f, 3.0f, 0.01f,
                                                "云对阳光的自吸收。越大背光面越暗，0 表示云层不产生自阴影"),
            floatProperty<SceneCloudsComponent>("ambient", "环境光", &SceneCloudsComponent::ambient,
                                                0.0f, 1.0f, 0.01f,
                                                "云层内部的天空散射光。过大会让云失去体积感"),
            intProperty<SceneCloudsComponent>("steps", "步进次数", &SceneCloudsComponent::steps,
                                              8, 128,
                                              "每像素最多步进次数。越大细节越好，开销也越高；48 是默认平衡点"),
            colorProperty<SceneCloudsComponent>("color", "云色", &SceneCloudsComponent::color,
                                                "云体散射的色调；偏向暖白可模拟夕阳，偏蓝可模拟阴天"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneSunComponent>(
        "scene.sun", "太阳光晕", "大气",
        {
            boolProperty<SceneSunComponent>("enabled", "启用", &SceneSunComponent::enabled,
                                           "在 TAA 之后、Bloom 之前叠加太阳盘与镜头光晕"),
            floatProperty<SceneSunComponent>("intensity", "太阳强度", &SceneSunComponent::intensity,
                                             0.0f, 60.0f, 0.1f,
                                             "太阳盘与光晕的整体亮度；会先被色调映射压到 LDR"),
            floatProperty<SceneSunComponent>("angularRadius", "角半径", &SceneSunComponent::angularRadius,
                                             0.05f, 8.0f, 0.01f,
                                             "太阳盘的角半径（度）。真实太阳约 0.27°，0.8° 更接近镜头里的观感"),
            floatProperty<SceneSunComponent>("glow", "日冕强度", &SceneSunComponent::glow,
                                             0.0f, 3.0f, 0.01f,
                                             "盘外柔和光晕的强度。0 只剩硬边日盘"),
            floatProperty<SceneSunComponent>("flareIntensity", "光晕强度", &SceneSunComponent::flareIntensity,
                                             0.0f, 4.0f, 0.01f,
                                             "鬼影和水平光条的整体强度；0 关闭镜头光晕"),
            intProperty<SceneSunComponent>("flareGhosts", "鬼影数量", &SceneSunComponent::flareGhosts,
                                           0, 8,
                                           "沿屏幕中心-太阳连线镜像的鬼影个数，0..8；越多越像广角镜头"),
            boolProperty<SceneSunComponent>("occlusion", "几何遮挡", &SceneSunComponent::occlusion,
                                            "开启后山体/建筑挡住太阳时，日盘与光晕一起淡出"),
            colorProperty<SceneSunComponent>("color", "太阳颜色", &SceneSunComponent::color,
                                             "日盘与光晕的色调；偏暖白适合日出/日落，纯白适合正午"),
        },
        sceneOptions));

    // A20 天气系统：一份场景一份天气。粒子走 ParticlePass 的 billboard 管线，
    // 湿地反射与闪电补光由 lighting.frag 读 push 常量里的 weather 项。
    registry.add(makeComponentDescriptor<SceneWeatherComponent>(
        "scene.weather", "天气", "大气",
        {
            boolProperty<SceneWeatherComponent>("enabled", "启用", &SceneWeatherComponent::enabled,
                                                "关闭后保持晴天：不降水、地面不湿润、不闪电"),
            intProperty<SceneWeatherComponent>("type", "类型（0 雨 / 1 雪）", &SceneWeatherComponent::type,
                                               0, 1,
                                               "雨是落得快的细点，雪是慢一些、带摆动的大颗粒"),
            floatProperty<SceneWeatherComponent>("intensity", "降水强度", &SceneWeatherComponent::intensity,
                                                 0.0f, 2.0f, 0.01f,
                                                 "粒子数量缩放。0.3 是小雨/小雪，1.0 是默认，2.0 是暴雨"),
            floatProperty<SceneWeatherComponent>("windSpeed", "风速", &SceneWeatherComponent::windSpeed,
                                                 0.0f, 30.0f, 0.1f,
                                                 "水平风速（米/秒）：雨雪会沿风向斜着落"),
            floatProperty<SceneWeatherComponent>("wetness", "地面积水", &SceneWeatherComponent::wetness,
                                                 0.0f, 1.0f, 0.01f,
                                                 "湿地反射强度：0 是干地，1 是完全湿透（地面粗糙度压到约 1/4）"),
            floatProperty<SceneWeatherComponent>("lightningRate", "闪电频率", &SceneWeatherComponent::lightningRate,
                                                 0.0f, 2.0f, 0.01f,
                                                 "每秒闪电次数。0 表示不闪；0.2 大约每五秒一次"),
            floatProperty<SceneWeatherComponent>("lightningStrength", "闪电强度", &SceneWeatherComponent::lightningStrength,
                                                 0.0f, 4.0f, 0.01f,
                                                 "闪电补光的亮度倍数，直接加到环境光项上"),
            colorProperty<SceneWeatherComponent>("rainColor", "雨色", &SceneWeatherComponent::rainColor,
                                                 "雨滴颗粒的颜色；偏冷白更接近真实雨幕"),
            colorProperty<SceneWeatherComponent>("snowColor", "雪色", &SceneWeatherComponent::snowColor,
                                                 "雪花颗粒的颜色"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneVegetationComponent>(
        "scene.vegetation", "植被", "地形",
        {
            boolProperty<SceneVegetationComponent>("enabled", "启用", &SceneVegetationComponent::enabled,
                                                   "在地形上程序化生成草簇与低模树，并写入 G-Buffer"),
            floatProperty<SceneVegetationComponent>("grassDensity", "草密度", &SceneVegetationComponent::grassDensity,
                                                    0.0f, 3.0f, 0.05f,
                                                    "每平方米草簇数。0.8 约等于每 1.1m 一簇；0 关闭草"),
            floatProperty<SceneVegetationComponent>("grassDistance", "草距离", &SceneVegetationComponent::grassDistance,
                                                    10.0f, 80.0f, 1.0f,
                                                    "草围绕相机的生成半径（米）。越小越省，但远处会露出裸地"),
            floatProperty<SceneVegetationComponent>("grassMaxDistance", "草最大绘制距离", &SceneVegetationComponent::grassMaxDistance,
                                                    0.0f, 120.0f, 1.0f,
                                                    "草实际渲染的最大半径（米）：超出不绘制，外缘抖动淡出。0 = 跟随草距离"),
            floatProperty<SceneVegetationComponent>("grassHeight", "草高度", &SceneVegetationComponent::grassHeight,
                                                    0.05f, 2.0f, 0.01f,
                                                    "草簇的世界高度（米）"),
            floatProperty<SceneVegetationComponent>("treeDensity", "树密度", &SceneVegetationComponent::treeDensity,
                                                    0.0f, 8.0f, 0.1f,
                                                    "每 1000 平方米树数。1.2 在 120m 半径内约 50 棵；0 关闭树"),
            floatProperty<SceneVegetationComponent>("treeDistance", "树距离", &SceneVegetationComponent::treeDistance,
                                                    20.0f, 200.0f, 5.0f,
                                                    "树围绕相机的生成半径（米）。远处的树会逐渐稀疏"),
            floatProperty<SceneVegetationComponent>("treeBillboardDistance", "3D 树半径（广告牌距离）", &SceneVegetationComponent::treeBillboardDistance,
                                                    0.0f, 200.0f, 5.0f,
                                                    "该半径内用 3D 树网格（含阴影）；更远的树改用朝向相机的广告牌 impostor。0 = 跟随树距离"),
            floatProperty<SceneVegetationComponent>("treeHeight", "树高度", &SceneVegetationComponent::treeHeight,
                                                    1.0f, 20.0f, 0.1f,
                                                    "树的世界高度（米）"),
            floatProperty<SceneVegetationComponent>("windStrength", "风力", &SceneVegetationComponent::windStrength,
                                                    0.0f, 2.0f, 0.01f,
                                                    "草叶与树冠的摆动幅度；0 完全静止"),
            intProperty<SceneVegetationComponent>("seed", "随机种子", &SceneVegetationComponent::seed,
                                                  0, 999999,
                                                  "改变草的分布与每簇的形态，不影响地形"),
            colorProperty<SceneVegetationComponent>("grassColor", "草色", &SceneVegetationComponent::grassColor,
                                                    "草叶基色；根部会自动压暗"),
            colorProperty<SceneVegetationComponent>("treeColor", "树冠颜色", &SceneVegetationComponent::treeColor,
                                                    "树冠的基色；树冠内部会根据法线产生明暗"),
            colorProperty<SceneVegetationComponent>("trunkColor", "树干颜色", &SceneVegetationComponent::trunkColor,
                                                    "树干与枝条的基色"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneRocksComponent>(
        "scene.rocks", "散布岩石", "地形",
        {
            boolProperty<SceneRocksComponent>("enabled", "启用", &SceneRocksComponent::enabled,
                                              "在地形上确定性散布岩石并写入 G-Buffer（贴图 ambientCG CC0）"),
            floatProperty<SceneRocksComponent>("density", "密度", &SceneRocksComponent::density,
                                               0.0f, 8.0f, 0.05f,
                                               "每 1000 平方米岩石数；1.0 约等于每 31m 一块"),
            floatProperty<SceneRocksComponent>("drawDistance", "可见距离", &SceneRocksComponent::drawDistance,
                                               40.0f, 900.0f, 5.0f,
                                               "岩石围绕相机的绘制半径（米）"),
            floatProperty<SceneRocksComponent>("minScale", "最小半径", &SceneRocksComponent::minScale,
                                               0.1f, 4.0f, 0.01f, "小石头半径（米）"),
            floatProperty<SceneRocksComponent>("maxScale", "最大半径", &SceneRocksComponent::maxScale,
                                               0.2f, 8.0f, 0.02f, "大巨石半径（米）"),
            intProperty<SceneRocksComponent>("seed", "随机种子", &SceneRocksComponent::seed,
                                             0, 999999, "改变岩石的位置、大小与朝向"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<ScenePondsComponent>(
        "scene.ponds", "池塘与湖泊", "水体",
        {
            boolProperty<ScenePondsComponent>("enabled", "启用", &ScenePondsComponent::enabled,
                                              "在地形自然闭合洼地里注入水体，颜色与海面分开配置"),
            intProperty<ScenePondsComponent>("count", "数量", &ScenePondsComponent::count,
                                             0, 192, "最多生成的池塘/小湖数量；实际数量受地形洼地限制"),
            floatProperty<ScenePondsComponent>("minRadius", "最小半径", &ScenePondsComponent::minRadius,
                                               4.0f, 80.0f, 0.5f, "小池塘的水面半径（米）"),
            floatProperty<ScenePondsComponent>("maxRadius", "最大半径", &ScenePondsComponent::maxRadius,
                                               8.0f, 200.0f, 1.0f, "小湖的水面半径（米）"),
            floatProperty<ScenePondsComponent>("maxDepth", "最大水深", &ScenePondsComponent::maxDepth,
                                               0.5f, 30.0f, 0.1f, "注水上限（相对洼地底部的最大水深，米）"),
            floatProperty<ScenePondsComponent>("rippleStrength", "波纹强度", &ScenePondsComponent::rippleStrength,
                                               0.0f, 3.0f, 0.01f, "水面微扰强度；0 = 镜面静水"),
            intProperty<ScenePondsComponent>("seed", "随机种子", &ScenePondsComponent::seed,
                                             0, 999999, "改变池塘的挑选顺序与目标半径"),
            colorProperty<ScenePondsComponent>("shallowColor", "浅水色", &ScenePondsComponent::shallowColor,
                                               "浅水区（<1m）透出底床的颜色"),
            colorProperty<ScenePondsComponent>("deepColor", "深水色", &ScenePondsComponent::deepColor,
                                               "深水区吸收后的水体颜色"),
        },
        sceneOptions));

    // ---- 以下是「以前只能靠 r.* CVar 开关/调参」的屏幕空间与大气效果 ----
    registry.add(makeComponentDescriptor<SceneGodRaysComponent>(
        "scene.godrays", "体积光 / 神光", "大气",
        {
            boolProperty<SceneGodRaysComponent>("enabled", "启用", &SceneGodRaysComponent::enabled,
                                                "太阳在画面内时沿屏幕径向叠加的体积光；关闭后画面不再被加亮"),
            floatProperty<SceneGodRaysComponent>("intensity", "强度", &SceneGodRaysComponent::intensity,
                                                 0.0f, 4.0f, 0.01f, "神光叠加亮度；0 等于关闭"),
            floatProperty<SceneGodRaysComponent>("density", "密度", &SceneGodRaysComponent::density,
                                                 0.0f, 2.0f, 0.01f, "每步天空采样的权重倍率"),
            floatProperty<SceneGodRaysComponent>("decay", "衰减", &SceneGodRaysComponent::decay,
                                                 0.5f, 1.0f, 0.005f, "每步能量的传递衰减；越小越快暗下去"),
            floatProperty<SceneGodRaysComponent>("weight", "权重", &SceneGodRaysComponent::weight,
                                                 0.0f, 0.5f, 0.005f, "每步采样的基础权重"),
            floatProperty<SceneGodRaysComponent>("threshold", "阈值", &SceneGodRaysComponent::threshold,
                                                 0.0f, 4.0f, 0.01f, "累计能量低于该值时不输出"),
            floatProperty<SceneGodRaysComponent>("maxDistance", "最大距离", &SceneGodRaysComponent::maxDistance,
                                                 10.0f, 2000.0f, 10.0f, "超过该世界距离的遮挡不参与遮挡判定"),
            intProperty<SceneGodRaysComponent>("samples", "采样步数", &SceneGodRaysComponent::samples,
                                               4, 64, "每像素径向步数；越大越平滑，开销线性上升"),
            floatProperty<SceneGodRaysComponent>("falloff", "径向衰减", &SceneGodRaysComponent::falloff,
                                                 0.0f, 12.0f, 0.1f, "离太阳越远衰减越快；4.0 是不让整屏泛白的折中"),
            colorProperty<SceneGodRaysComponent>("color", "光色", &SceneGodRaysComponent::color,
                                                 "神光的色调；偏暖白接近真实太阳光"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneSsgiComponent>(
        "scene.ssgi", "SSGI 屏幕空间全局光照", "后处理",
        {
            boolProperty<SceneSsgiComponent>("enabled", "启用", &SceneSsgiComponent::enabled,
                                             "用屏幕空间近似间接光/色彩溢出；关闭后退回纯 IBL 环境光"),
            floatProperty<SceneSsgiComponent>("strength", "强度", &SceneSsgiComponent::strength,
                                              0.0f, 1.0f, 0.01f, "间接光叠加量"),
            floatProperty<SceneSsgiComponent>("radius", "半径", &SceneSsgiComponent::radius,
                                              0.05f, 4.0f, 0.01f, "世界空间采样半径（米）"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneGtaoComponent>(
        "scene.gtao", "GTAO 环境遮蔽", "后处理",
        {
            boolProperty<SceneGtaoComponent>("enabled", "启用", &SceneGtaoComponent::enabled,
                                             "高质量屏幕空间遮蔽（多点方向采样）；关闭后用接触阴影/无遮蔽"),
            intProperty<SceneGtaoComponent>("directions", "方向数", &SceneGtaoComponent::directions,
                                            2, 16, "水平切片数；越大越平滑"),
            intProperty<SceneGtaoComponent>("steps", "步数", &SceneGtaoComponent::steps,
                                            2, 32, "每个方向的步进采样次数"),
            floatProperty<SceneGtaoComponent>("strength", "强度", &SceneGtaoComponent::strength,
                                              0.0f, 1.0f, 0.01f, "遮蔽强度；0 等于关闭"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneContactComponent>(
        "scene.contact", "接触阴影", "后处理",
        {
            boolProperty<SceneContactComponent>("enabled", "启用", &SceneContactComponent::enabled,
                                                "物体与地面接触处的短距离遮蔽，补 SSAO 抓不到的小尺度缝隙"),
            floatProperty<SceneContactComponent>("radius", "半径", &SceneContactComponent::radius,
                                                 0.02f, 4.0f, 0.01f, "采样半径（米）"),
            floatProperty<SceneContactComponent>("strength", "强度", &SceneContactComponent::strength,
                                                 0.0f, 1.0f, 0.01f, "遮蔽强度"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneNprComponent>(
        "scene.npr", "NPR 卡通渲染", "后处理",
        {
            boolProperty<SceneNprComponent>("enabled", "启用", &SceneNprComponent::enabled,
                                            "把光照量化成色阶并可选加描边"),
            withEnumOptions(
                intProperty<SceneNprComponent>("mode", "模式", &SceneNprComponent::mode, 0, 1,
                                               "0 = 关闭（正常 PBR）\n1 = 色阶 + 描边"),
                {"关", "卡通"}),
            intProperty<SceneNprComponent>("bands", "色阶数", &SceneNprComponent::bands,
                                           2, 8, "光照量化成几档；档数越少越硬"),
            floatProperty<SceneNprComponent>("outline", "描边强度", &SceneNprComponent::outline,
                                             0.0f, 1.0f, 0.01f, "轮廓线强度；0 无描边"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneGradeComponent>(
        "scene.grade", "调色", "后处理",
        {
            boolProperty<SceneGradeComponent>("enabled", "启用", &SceneGradeComponent::enabled,
                                              "色调映射 + 饱和/对比/gamma/白平衡；关闭后保持默认色调映射参数"),
            withEnumOptions(
                intProperty<SceneGradeComponent>("tonemap", "色调映射", &SceneGradeComponent::tonemap, 0, 3,
                                                 "0=ACES 1=AgX 2=Reinhard 3=Linear"),
                {"ACES", "AgX", "Reinhard", "Linear"}),
            floatProperty<SceneGradeComponent>("saturation", "饱和度", &SceneGradeComponent::saturation,
                                               0.0f, 2.0f, 0.01f, "1 = 原始饱和度"),
            floatProperty<SceneGradeComponent>("contrast", "对比度", &SceneGradeComponent::contrast,
                                               0.5f, 2.0f, 0.01f, "1 = 原始对比度"),
            floatProperty<SceneGradeComponent>("gamma", "输出 gamma", &SceneGradeComponent::gamma,
                                               1.0f, 3.0f, 0.01f, "2.2 是 sRGB 标准"),
            boolProperty<SceneGradeComponent>("whiteBalance", "白平衡", &SceneGradeComponent::whiteBalance,
                                              "按色温/色调偏色修正"),
            floatProperty<SceneGradeComponent>("temperature", "色温", &SceneGradeComponent::temperature,
                                               2000.0f, 12000.0f, 50.0f, "开尔文；6500 = 中性"),
            floatProperty<SceneGradeComponent>("tint", "色调", &SceneGradeComponent::tint,
                                               -1.0f, 1.0f, 0.01f, "绿(-) ↔ 洋红(+)，0 = 中性"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneLensComponent>(
        "scene.lens", "镜头", "后处理",
        {
            boolProperty<SceneLensComponent>("enabled", "启用", &SceneLensComponent::enabled,
                                             "暗角 / 色散 / 镜头脏迹；默认全 0（无效果）"),
            floatProperty<SceneLensComponent>("vignette", "暗角", &SceneLensComponent::vignette,
                                              0.0f, 1.0f, 0.01f, "四角压暗强度"),
            floatProperty<SceneLensComponent>("chroma", "色散", &SceneLensComponent::chroma,
                                              0.0f, 0.04f, 0.001f, "边缘 RGB 分离量（uv 单位）"),
            floatProperty<SceneLensComponent>("dirt", "脏迹", &SceneLensComponent::dirt,
                                              0.0f, 1.0f, 0.01f, "镜头污渍对高光的散射"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneDofComponent>(
        "scene.dof", "景深", "后处理",
        {
            boolProperty<SceneDofComponent>("enabled", "启用", &SceneDofComponent::enabled,
                                            "按深度把焦外像素做圆形弥散（TAA 之后、Present 里做）"),
            floatProperty<SceneDofComponent>("focusDistance", "对焦距离", &SceneDofComponent::focusDistance,
                                             0.05f, 10000.0f, 0.5f, "相机到清晰平面的距离（米）"),
            floatProperty<SceneDofComponent>("aperture", "孔径", &SceneDofComponent::aperture,
                                             0.0f, 20.0f, 0.05f, "同一深度差下弥散圆的倍率"),
            floatProperty<SceneDofComponent>("maxCoc", "最大弥散圆", &SceneDofComponent::maxCoc,
                                             0.0f, 200.0f, 0.5f, "弥散圆最大半径（像素）"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneDistortComponent>(
        "scene.distort", "屏幕扭曲", "后处理",
        {
            boolProperty<SceneDistortComponent>("enabled", "启用", &SceneDistortComponent::enabled,
                                                "以某点为圆心的屏幕空间波动扭曲（热浪/水波）"),
            floatProperty<SceneDistortComponent>("centerX", "中心 X", &SceneDistortComponent::centerX,
                                                 0.0f, 1.0f, 0.005f, "归一化屏幕坐标"),
            floatProperty<SceneDistortComponent>("centerY", "中心 Y", &SceneDistortComponent::centerY,
                                                 0.0f, 1.0f, 0.005f, "归一化屏幕坐标"),
            floatProperty<SceneDistortComponent>("radius", "半径", &SceneDistortComponent::radius,
                                                 0.0f, 2.0f, 0.01f, "归一化半径；1 = 半屏高"),
            floatProperty<SceneDistortComponent>("falloff", "边缘软化", &SceneDistortComponent::falloff,
                                                 0.0f, 0.99f, 0.01f, "0 = 硬边"),
            floatProperty<SceneDistortComponent>("strength", "强度", &SceneDistortComponent::strength,
                                                 0.0f, 0.2f, 0.001f, "峰值位移（uv 单位）；0.01 ≈ 1080p 下 10 px"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneAtmosphereComponent>(
        "scene.atmosphere", "大气散射", "大气",
        {
            boolProperty<SceneAtmosphereComponent>("enabled", "启用", &SceneAtmosphereComponent::enabled,
                                                   "Lighting 里的天空/地平线大气散射；关闭后天空为纯环境色"),
            floatProperty<SceneAtmosphereComponent>("multiscatter", "多次散射", &SceneAtmosphereComponent::multiscatter,
                                                    0.0f, 4.0f, 0.01f, "多次散射近似倍率"),
            floatProperty<SceneAtmosphereComponent>("sunScale", "太阳缩放", &SceneAtmosphereComponent::sunScale,
                                                    0.0f, 100.0f, 0.1f, "太阳散射项的整体缩放"),
        },
        sceneOptions));

    registry.add(makeComponentDescriptor<SceneSkyComponent>(
        "scene.sky", "天空球", "大气",
        {
            boolProperty<SceneSkyComponent>("enabled", "启用", &SceneSkyComponent::enabled,
                                            "天空盒着色的总开关；关闭后天空球不再绘制"),
            boolProperty<SceneSkyComponent>("sphere", "程序化天空球", &SceneSkyComponent::sphere,
                                            "开 = 程序化天空球管线，关 = 模型天空盒管线"),
            floatProperty<SceneSkyComponent>("intensity", "亮度", &SceneSkyComponent::intensity,
                                             0.0f, 8.0f, 0.01f, "天空整体亮度倍率"),
            floatProperty<SceneSkyComponent>("rotation", "旋转", &SceneSkyComponent::rotation,
                                             -180.0f, 180.0f, 0.5f, "天空绕竖直轴旋转角度（度）"),
            floatProperty<SceneSkyComponent>("saturation", "饱和度", &SceneSkyComponent::saturation,
                                             0.0f, 2.0f, 0.01f, "天空色彩饱和度"),
            floatProperty<SceneSkyComponent>("halo", "日晕强度", &SceneSkyComponent::halo,
                                             0.0f, 8.0f, 0.01f, "太阳周围光晕的强度"),
            floatProperty<SceneSkyComponent>("haloExponent", "日晕衰减", &SceneSkyComponent::haloExponent,
                                             0.05f, 4.0f, 0.01f, "光晕随角度衰减的指数"),
            floatProperty<SceneSkyComponent>("disk", "日盘强度", &SceneSkyComponent::disk,
                                             0.0f, 64.0f, 0.1f, "太阳盘亮度"),
            floatProperty<SceneSkyComponent>("horizon", "地平线渐变", &SceneSkyComponent::horizon,
                                             0.0f, 1.0f, 0.01f, "地平线附近的亮带强度"),
        },
        sceneOptions));
}

void clearSceneComponents(entt::registry& registry, entt::entity settingsEntity)
{
    if (!registry.valid(settingsEntity))
        return;
    registry.remove<SceneEnvironmentComponent>(settingsEntity);
    registry.remove<SceneShadowsComponent>(settingsEntity);
    registry.remove<SceneBloomComponent>(settingsEntity);
    registry.remove<SceneSsaoComponent>(settingsEntity);
    registry.remove<SceneSsrComponent>(settingsEntity);
    registry.remove<SceneMotionBlurComponent>(settingsEntity);
    registry.remove<SceneTaaComponent>(settingsEntity);
    registry.remove<SceneWaterComponent>(settingsEntity);
    registry.remove<SceneFogComponent>(settingsEntity);
    registry.remove<SceneCloudsComponent>(settingsEntity);
    registry.remove<SceneSunComponent>(settingsEntity);
    registry.remove<SceneVegetationComponent>(settingsEntity);
    registry.remove<SceneRocksComponent>(settingsEntity);
    registry.remove<ScenePondsComponent>(settingsEntity);
    registry.remove<SceneWeatherComponent>(settingsEntity);
    registry.remove<SceneGodRaysComponent>(settingsEntity);
    registry.remove<SceneSsgiComponent>(settingsEntity);
    registry.remove<SceneGtaoComponent>(settingsEntity);
    registry.remove<SceneContactComponent>(settingsEntity);
    registry.remove<SceneNprComponent>(settingsEntity);
    registry.remove<SceneGradeComponent>(settingsEntity);
    registry.remove<SceneLensComponent>(settingsEntity);
    registry.remove<SceneDofComponent>(settingsEntity);
    registry.remove<SceneDistortComponent>(settingsEntity);
    registry.remove<SceneAtmosphereComponent>(settingsEntity);
    registry.remove<SceneSkyComponent>(settingsEntity);
}

void resetSceneComponentsFromSettings(entt::registry& registry, entt::entity settingsEntity,
                                      const EngineSettings& settings)
{
    if (!registry.valid(settingsEntity))
        return;
    clearSceneComponents(registry, settingsEntity);

    SceneEnvironmentComponent environment;
    environment.exposure = settings.exposure;
    environment.renderScale = settings.renderScale;
    environment.lightDirection = glm::vec3(settings.directionalLightDir);
    environment.lightColor = glm::vec4(glm::vec3(settings.directionalLightColor), 1.0f);
    environment.lightIntensity = settings.directionalLightColor.w;
    registry.emplace<SceneEnvironmentComponent>(settingsEntity, environment);

    SceneShadowsComponent shadows;
    shadows.enabled = settings.shadowEnabled;
    shadows.distance = settings.shadowDistance;
    shadows.strength = settings.shadowStrength;
    shadows.filterMode = std::clamp(settings.shadowFilterMode, 0, 1);
    registry.emplace<SceneShadowsComponent>(settingsEntity, shadows);

    SceneBloomComponent bloom;
    bloom.enabled = settings.bloomEnabled;
    bloom.threshold = settings.bloomThreshold;
    bloom.knee = settings.bloomKnee;
    bloom.intensity = settings.bloomIntensity;
    registry.emplace<SceneBloomComponent>(settingsEntity, bloom);

    SceneSsaoComponent ssao;
    ssao.enabled = settings.ssaoEnabled;
    ssao.radius = settings.ssaoRadius;
    ssao.bias = settings.ssaoBias;
    ssao.kernelSize = settings.ssaoKernelSize;
    registry.emplace<SceneSsaoComponent>(settingsEntity, ssao);

    SceneSsrComponent ssr;
    ssr.enabled = settings.ssrEnabled;
    ssr.maxDistance = settings.ssrMaxDistance;
    registry.emplace<SceneSsrComponent>(settingsEntity, ssr);

    SceneMotionBlurComponent motionBlur;
    motionBlur.enabled = settings.motionBlurEnabled;
    motionBlur.strength = settings.motionBlurStrength;
    motionBlur.maxRadius = settings.motionBlurMaxRadius;
    registry.emplace<SceneMotionBlurComponent>(settingsEntity, motionBlur);

    SceneTaaComponent taa;
    taa.enabled = settings.taaEnabled;
    taa.blend = settings.taaBlend;
    taa.jitterScale = settings.taaJitterScale;
    registry.emplace<SceneTaaComponent>(settingsEntity, taa);

    SceneWaterComponent water;
    water.enabled = settings.waterEnabled;
    water.level = settings.waterLevel;
    water.waveStrength = settings.waterWaveStrength;
    water.waveSpeed = settings.waterWaveSpeed;
    water.planarReflection = settings.waterPlanarReflection;
    water.underwater = settings.waterUnderwaterMode != 0;
    water.bendScale = settings.waterBendScale;
    water.causticStrength = settings.waterCausticStrength;
    registry.emplace<SceneWaterComponent>(settingsEntity, water);

    SceneFogComponent fog;
    fog.enabled = settings.fogEnabled;
    fog.start = settings.fogStart;
    fog.density = settings.fogDensity;
    fog.heightFalloff = settings.fogHeightFalloff;
    fog.anisotropy = settings.fogAnisotropy;
    registry.emplace<SceneFogComponent>(settingsEntity, fog);

    SceneCloudsComponent clouds;
    clouds.enabled = settings.cloudEnabled;
    clouds.coverage = settings.cloudCoverage;
    clouds.density = settings.cloudDensity;
    clouds.baseHeight = settings.cloudBaseHeight;
    clouds.thickness = settings.cloudThickness;
    clouds.speed = settings.cloudSpeed;
    clouds.absorption = settings.cloudAbsorption;
    clouds.ambient = settings.cloudAmbient;
    clouds.steps = settings.cloudSteps;
    clouds.color = settings.cloudColor;
    registry.emplace<SceneCloudsComponent>(settingsEntity, clouds);

    SceneSunComponent sun;
    sun.enabled = settings.sunEnabled;
    sun.intensity = settings.sunIntensity;
    sun.angularRadius = settings.sunAngularRadius;
    sun.glow = settings.sunGlow;
    sun.flareIntensity = settings.sunFlareIntensity;
    sun.flareGhosts = settings.sunFlareGhosts;
    sun.occlusion = settings.sunOcclusion;
    sun.color = settings.sunColor;
    registry.emplace<SceneSunComponent>(settingsEntity, sun);

    SceneVegetationComponent vegetation;
    vegetation.enabled = settings.vegetationEnabled;
    vegetation.grassDensity = settings.vegetationGrassDensity;
    vegetation.grassDistance = settings.vegetationGrassDistance;
    vegetation.grassMaxDistance = settings.vegetationGrassMaxDistance;
    vegetation.grassHeight = settings.vegetationGrassHeight;
    vegetation.treeDensity = settings.vegetationTreeDensity;
    vegetation.treeDistance = settings.vegetationTreeDistance;
    vegetation.treeBillboardDistance = settings.vegetationTreeBillboardDistance;
    vegetation.treeHeight = settings.vegetationTreeHeight;
    vegetation.windStrength = settings.vegetationWindStrength;
    vegetation.seed = settings.vegetationSeed;
    vegetation.grassColor = settings.vegetationGrassColor;
    vegetation.treeColor = settings.vegetationTreeColor;
    vegetation.trunkColor = settings.vegetationTrunkColor;
    registry.emplace<SceneVegetationComponent>(settingsEntity, vegetation);
    SceneRocksComponent rocks;
    rocks.enabled = settings.rocksEnabled;
    rocks.density = settings.rocksDensity;
    rocks.drawDistance = settings.rocksDrawDistance;
    rocks.minScale = settings.rocksMinScale;
    rocks.maxScale = settings.rocksMaxScale;
    rocks.seed = settings.rocksSeed;
    registry.emplace<SceneRocksComponent>(settingsEntity, rocks);

    ScenePondsComponent ponds;
    ponds.enabled = settings.pondsEnabled;
    ponds.count = settings.pondsCount;
    ponds.minRadius = settings.pondsMinRadius;
    ponds.maxRadius = settings.pondsMaxRadius;
    ponds.maxDepth = settings.pondsMaxDepth;
    ponds.rippleStrength = settings.pondsRippleStrength;
    ponds.seed = settings.pondsSeed;
    ponds.shallowColor = settings.pondsShallowColor;
    ponds.deepColor = settings.pondsDeepColor;
    registry.emplace<ScenePondsComponent>(settingsEntity, ponds);
    SceneWeatherComponent weather;
    weather.enabled = settings.weatherEnabled;
    weather.type = settings.weatherType;
    weather.intensity = settings.weatherIntensity;
    weather.windSpeed = settings.weatherWindSpeed;
    weather.wetness = settings.weatherWetness;
    weather.lightningRate = settings.weatherLightningRate;
    weather.lightningStrength = settings.weatherLightningStrength;
    weather.rainColor = settings.weatherRainColor;
    weather.snowColor = settings.weatherSnowColor;
    registry.emplace<SceneWeatherComponent>(settingsEntity, weather);

    SceneGodRaysComponent godRays;
    godRays.enabled = settings.godRaysEnabled;
    godRays.intensity = settings.godRaysIntensity;
    godRays.density = settings.godRaysDensity;
    godRays.decay = settings.godRaysDecay;
    godRays.weight = settings.godRaysWeight;
    godRays.threshold = settings.godRaysThreshold;
    godRays.maxDistance = 400.0f;
    godRays.samples = settings.godRaysSamples;
    godRays.falloff = settings.godRaysFalloff;
    godRays.color = settings.godRaysColor;
    registry.emplace<SceneGodRaysComponent>(settingsEntity, godRays);

    SceneSsgiComponent ssgi;
    ssgi.enabled = settings.ssgiEnabled;
    ssgi.strength = settings.ssgiStrength;
    ssgi.radius = settings.ssgiRadius;
    registry.emplace<SceneSsgiComponent>(settingsEntity, ssgi);

    SceneGtaoComponent gtao;
    gtao.enabled = settings.gtaoEnabled;
    gtao.directions = settings.gtaoDirections;
    gtao.steps = settings.gtaoSteps;
    gtao.strength = settings.gtaoStrength;
    registry.emplace<SceneGtaoComponent>(settingsEntity, gtao);

    SceneContactComponent contact;
    contact.enabled = settings.contactEnabled;
    contact.radius = settings.contactRadius;
    contact.strength = settings.contactStrength;
    registry.emplace<SceneContactComponent>(settingsEntity, contact);

    SceneNprComponent npr;
    npr.enabled = settings.nprEnabled;
    npr.mode = settings.nprMode;
    npr.bands = settings.nprBands;
    npr.outline = settings.nprOutline;
    registry.emplace<SceneNprComponent>(settingsEntity, npr);

    SceneGradeComponent grade;
    grade.enabled = settings.gradeEnabled;
    grade.tonemap = settings.gradeTonemap;
    grade.saturation = settings.gradeSaturation;
    grade.contrast = settings.gradeContrast;
    grade.gamma = settings.gradeGamma;
    grade.whiteBalance = settings.gradeWhiteBalance;
    grade.temperature = settings.gradeTemp;
    grade.tint = settings.gradeTint;
    registry.emplace<SceneGradeComponent>(settingsEntity, grade);

    SceneLensComponent lens;
    lens.enabled = settings.lensEnabled;
    lens.vignette = settings.lensVignette;
    lens.chroma = settings.lensChroma;
    lens.dirt = settings.lensDirt;
    registry.emplace<SceneLensComponent>(settingsEntity, lens);

    SceneDofComponent dof;
    dof.enabled = settings.dofEnabled;
    dof.focusDistance = settings.dofFocusDistance;
    dof.aperture = settings.dofAperture;
    dof.maxCoc = settings.dofMaxCoc;
    registry.emplace<SceneDofComponent>(settingsEntity, dof);

    SceneDistortComponent distort;
    distort.enabled = settings.distortEnabled;
    distort.centerX = settings.distortCenterX;
    distort.centerY = settings.distortCenterY;
    distort.radius = settings.distortRadius;
    distort.falloff = settings.distortFalloff;
    distort.strength = settings.distortStrength;
    registry.emplace<SceneDistortComponent>(settingsEntity, distort);

    SceneAtmosphereComponent atmosphere;
    atmosphere.enabled = settings.atmosphereEnabled;
    atmosphere.multiscatter = settings.atmosphereMultiscatter;
    atmosphere.sunScale = settings.atmosphereSunScale;
    registry.emplace<SceneAtmosphereComponent>(settingsEntity, atmosphere);

    SceneSkyComponent sky;
    sky.enabled = settings.skyEnabled;
    sky.sphere = settings.skySphere;
    sky.intensity = settings.skyIntensity;
    sky.rotation = settings.skyRotation;
    sky.saturation = settings.skySaturation;
    sky.halo = settings.skyHalo;
    sky.haloExponent = settings.skyHaloExponent;
    sky.disk = settings.skyDisk;
    sky.horizon = settings.skyHorizon;
    registry.emplace<SceneSkyComponent>(settingsEntity, sky);
}

void syncSceneSettings(entt::registry& registry, entt::entity settingsEntity,
                       EngineSettings& settings)
{
    if (!registry.valid(settingsEntity))
        return;

    const EngineSettings defaults;

    // 先把本函数拥有的字段全部恢复默认，再让“存在的组件”覆盖。
    // 这样移除组件不是留下脏值，而是确定性地关闭对应功能。
    settings.exposure = defaults.exposure;
    settings.ambientScale = defaults.ambientScale;
    settings.renderScale = defaults.renderScale;
    settings.directionalLightDir = defaults.directionalLightDir;
    settings.directionalLightColor = defaults.directionalLightColor;

    settings.shadowEnabled = false;
    settings.shadowDistance = defaults.shadowDistance;
    settings.shadowStrength = defaults.shadowStrength;
    settings.shadowFilterMode = defaults.shadowFilterMode;

    settings.bloomEnabled = false;
    settings.bloomThreshold = defaults.bloomThreshold;
    settings.bloomKnee = defaults.bloomKnee;
    settings.bloomIntensity = defaults.bloomIntensity;

    settings.ssaoEnabled = false;
    settings.ssaoRadius = defaults.ssaoRadius;
    settings.ssaoBias = defaults.ssaoBias;
    settings.ssaoKernelSize = defaults.ssaoKernelSize;

    settings.ssrEnabled = false;
    settings.ssrMaxDistance = defaults.ssrMaxDistance;

    settings.motionBlurEnabled = false;
    settings.motionBlurStrength = defaults.motionBlurStrength;
    settings.motionBlurMaxRadius = defaults.motionBlurMaxRadius;

    settings.taaEnabled = false;
    settings.taaBlend = defaults.taaBlend;
    settings.taaJitterScale = defaults.taaJitterScale;

    // 新增的 11 组「后处理/大气」组件（scene.godrays/ssgi/gtao/contact/npr/grade/lens/
    // dof/distort/atmosphere/sky）：默认值 = CVar 默认值，所以旧场景（没有这些组件）
    // 与组件化之前逐像素一致。
    settings.godRaysEnabled = defaults.godRaysEnabled;
    settings.godRaysIntensity = defaults.godRaysIntensity;
    settings.godRaysDensity = defaults.godRaysDensity;
    settings.godRaysDecay = defaults.godRaysDecay;
    settings.godRaysWeight = defaults.godRaysWeight;
    settings.godRaysThreshold = defaults.godRaysThreshold;
    settings.godRaysFalloff = defaults.godRaysFalloff;
    settings.godRaysSamples = defaults.godRaysSamples;
    settings.godRaysColor = defaults.godRaysColor;

    settings.ssgiEnabled = defaults.ssgiEnabled;
    settings.ssgiStrength = defaults.ssgiStrength;
    settings.ssgiRadius = defaults.ssgiRadius;

    settings.gtaoEnabled = defaults.gtaoEnabled;
    settings.gtaoDirections = defaults.gtaoDirections;
    settings.gtaoSteps = defaults.gtaoSteps;
    settings.gtaoStrength = defaults.gtaoStrength;

    settings.contactEnabled = defaults.contactEnabled;
    settings.contactRadius = defaults.contactRadius;
    settings.contactStrength = defaults.contactStrength;

    settings.nprEnabled = defaults.nprEnabled;
    settings.nprMode = defaults.nprMode;
    settings.nprBands = defaults.nprBands;
    settings.nprOutline = defaults.nprOutline;

    settings.gradeEnabled = defaults.gradeEnabled;
    settings.gradeTonemap = defaults.gradeTonemap;
    settings.gradeSaturation = defaults.gradeSaturation;
    settings.gradeContrast = defaults.gradeContrast;
    settings.gradeGamma = defaults.gradeGamma;
    settings.gradeWhiteBalance = defaults.gradeWhiteBalance;
    settings.gradeTemp = defaults.gradeTemp;
    settings.gradeTint = defaults.gradeTint;

    settings.lensEnabled = defaults.lensEnabled;
    settings.lensVignette = defaults.lensVignette;
    settings.lensChroma = defaults.lensChroma;
    settings.lensDirt = defaults.lensDirt;

    settings.dofEnabled = defaults.dofEnabled;
    settings.dofFocusDistance = defaults.dofFocusDistance;
    settings.dofAperture = defaults.dofAperture;
    settings.dofMaxCoc = defaults.dofMaxCoc;

    settings.distortEnabled = defaults.distortEnabled;
    settings.distortCenterX = defaults.distortCenterX;
    settings.distortCenterY = defaults.distortCenterY;
    settings.distortRadius = defaults.distortRadius;
    settings.distortFalloff = defaults.distortFalloff;
    settings.distortStrength = defaults.distortStrength;

    settings.atmosphereEnabled = defaults.atmosphereEnabled;
    settings.atmosphereMultiscatter = defaults.atmosphereMultiscatter;
    settings.atmosphereSunScale = defaults.atmosphereSunScale;

    settings.skyEnabled = defaults.skyEnabled;
    settings.skySphere = defaults.skySphere;
    settings.skyIntensity = defaults.skyIntensity;
    settings.skyRotation = defaults.skyRotation;
    settings.skySaturation = defaults.skySaturation;
    settings.skyHalo = defaults.skyHalo;
    settings.skyHaloExponent = defaults.skyHaloExponent;
    settings.skyDisk = defaults.skyDisk;
    settings.skyHorizon = defaults.skyHorizon;
    settings.waterEnabled = false;
    settings.waterLevel = defaults.waterLevel;
    settings.waterWaveStrength = defaults.waterWaveStrength;
    settings.waterWaveSpeed = defaults.waterWaveSpeed;
    settings.waterPlanarReflection = defaults.waterPlanarReflection;
    settings.waterUnderwaterMode = -1;
    settings.waterBendScale = defaults.waterBendScale;
    settings.waterCausticStrength = defaults.waterCausticStrength;

    settings.fogEnabled = false;
    settings.fogStart = defaults.fogStart;
    settings.fogDensity = defaults.fogDensity;
    settings.fogHeightFalloff = defaults.fogHeightFalloff;
    settings.fogAnisotropy = defaults.fogAnisotropy;

    settings.cloudEnabled = defaults.cloudEnabled;
    settings.cloudCoverage = defaults.cloudCoverage;
    settings.cloudDensity = defaults.cloudDensity;
    settings.cloudBaseHeight = defaults.cloudBaseHeight;
    settings.cloudThickness = defaults.cloudThickness;
    settings.cloudSpeed = defaults.cloudSpeed;
    settings.cloudAbsorption = defaults.cloudAbsorption;
    settings.cloudAmbient = defaults.cloudAmbient;
    settings.cloudSteps = defaults.cloudSteps;
    settings.cloudColor = defaults.cloudColor;

    settings.sunEnabled = defaults.sunEnabled;
    settings.sunIntensity = defaults.sunIntensity;
    settings.sunAngularRadius = defaults.sunAngularRadius;
    settings.sunGlow = defaults.sunGlow;
    settings.sunFlareIntensity = defaults.sunFlareIntensity;
    settings.sunFlareGhosts = defaults.sunFlareGhosts;
    settings.sunOcclusion = defaults.sunOcclusion;
    settings.sunColor = defaults.sunColor;

    settings.vegetationEnabled = defaults.vegetationEnabled;
    settings.vegetationGrassDensity = defaults.vegetationGrassDensity;
    settings.vegetationGrassDistance = defaults.vegetationGrassDistance;
    settings.vegetationGrassMaxDistance = defaults.vegetationGrassMaxDistance;
    settings.vegetationGrassHeight = defaults.vegetationGrassHeight;
    settings.vegetationTreeDensity = defaults.vegetationTreeDensity;
    settings.vegetationTreeDistance = defaults.vegetationTreeDistance;
    settings.vegetationTreeBillboardDistance = defaults.vegetationTreeBillboardDistance;
    settings.vegetationTreeHeight = defaults.vegetationTreeHeight;
    settings.vegetationWindStrength = defaults.vegetationWindStrength;
    settings.vegetationSeed = defaults.vegetationSeed;
    settings.vegetationGrassColor = defaults.vegetationGrassColor;
    settings.vegetationTreeColor = defaults.vegetationTreeColor;
    settings.vegetationTrunkColor = defaults.vegetationTrunkColor;
    settings.rocksEnabled = defaults.rocksEnabled;
    settings.rocksDensity = defaults.rocksDensity;
    settings.rocksDrawDistance = defaults.rocksDrawDistance;
    settings.rocksMinScale = defaults.rocksMinScale;
    settings.rocksMaxScale = defaults.rocksMaxScale;
    settings.rocksSeed = defaults.rocksSeed;
    settings.pondsEnabled = defaults.pondsEnabled;
    settings.pondsCount = defaults.pondsCount;
    settings.pondsMinRadius = defaults.pondsMinRadius;
    settings.pondsMaxRadius = defaults.pondsMaxRadius;
    settings.pondsMaxDepth = defaults.pondsMaxDepth;
    settings.pondsRippleStrength = defaults.pondsRippleStrength;
    settings.pondsSeed = defaults.pondsSeed;
    settings.pondsShallowColor = defaults.pondsShallowColor;
    settings.pondsDeepColor = defaults.pondsDeepColor;
    settings.weatherEnabled = defaults.weatherEnabled;
    settings.weatherType = defaults.weatherType;
    settings.weatherIntensity = defaults.weatherIntensity;
    settings.weatherWindSpeed = defaults.weatherWindSpeed;
    settings.weatherWetness = defaults.weatherWetness;
    settings.weatherLightningRate = defaults.weatherLightningRate;
    settings.weatherLightningStrength = defaults.weatherLightningStrength;
    settings.weatherRainColor = defaults.weatherRainColor;
    settings.weatherSnowColor = defaults.weatherSnowColor;


    if (const auto* environment = registry.try_get<SceneEnvironmentComponent>(settingsEntity);
        environment != nullptr && environment->enabled)
    {
        settings.exposure = environment->exposure;
        settings.renderScale = environment->renderScale;
        glm::vec3 direction = environment->lightDirection;
        const float length = glm::length(direction);
        if (length > 1e-4f)
            direction /= length;
        else
            direction = glm::vec3(defaults.directionalLightDir);
        settings.directionalLightDir = glm::vec4(direction, 0.0f);
        settings.directionalLightColor = glm::vec4(
            environment->lightColor.r, environment->lightColor.g,
            environment->lightColor.b, environment->lightIntensity);
    }

    if (const auto* shadows = registry.try_get<SceneShadowsComponent>(settingsEntity);
        shadows != nullptr && shadows->enabled)
    {
        settings.shadowEnabled = true;
        settings.shadowDistance = shadows->distance;
        settings.shadowStrength = shadows->strength;
        settings.shadowFilterMode = std::clamp(shadows->filterMode, 0, 1);
    }

    if (const auto* bloom = registry.try_get<SceneBloomComponent>(settingsEntity);
        bloom != nullptr && bloom->enabled)
    {
        settings.bloomEnabled = true;
        settings.bloomThreshold = bloom->threshold;
        settings.bloomKnee = bloom->knee;
        settings.bloomIntensity = bloom->intensity;
    }

    if (const auto* ssao = registry.try_get<SceneSsaoComponent>(settingsEntity);
        ssao != nullptr && ssao->enabled)
    {
        settings.ssaoEnabled = true;
        settings.ssaoRadius = ssao->radius;
        settings.ssaoBias = ssao->bias;
        settings.ssaoKernelSize = ssao->kernelSize;
    }

    if (const auto* ssr = registry.try_get<SceneSsrComponent>(settingsEntity);
        ssr != nullptr && ssr->enabled)
    {
        settings.ssrEnabled = true;
        settings.ssrMaxDistance = ssr->maxDistance;
    }

    if (const auto* motionBlur = registry.try_get<SceneMotionBlurComponent>(settingsEntity);
        motionBlur != nullptr && motionBlur->enabled)
    {
        settings.motionBlurEnabled = true;
        settings.motionBlurStrength = motionBlur->strength;
        settings.motionBlurMaxRadius = motionBlur->maxRadius;
    }

    if (const auto* taa = registry.try_get<SceneTaaComponent>(settingsEntity);
        taa != nullptr && taa->enabled)
    {
        settings.taaEnabled = true;
        settings.taaBlend = taa->blend;
        settings.taaJitterScale = taa->jitterScale;
    }

    if (const auto* water = registry.try_get<SceneWaterComponent>(settingsEntity);
        water != nullptr && water->enabled)
    {
        settings.waterEnabled = true;
        settings.waterLevel = water->level;
        settings.waterWaveStrength = water->waveStrength;
        settings.waterWaveSpeed = water->waveSpeed;
        settings.waterPlanarReflection = water->planarReflection;
    settings.waterUnderwaterMode = water->underwater ? -1 : 0;
    settings.waterBendScale = water->bendScale;
    settings.waterCausticStrength = water->causticStrength;
    }

    if (const auto* fog = registry.try_get<SceneFogComponent>(settingsEntity);
        fog != nullptr && fog->enabled)
    {
        settings.fogEnabled = true;
        settings.fogStart = fog->start;
        settings.fogDensity = fog->density;
        settings.fogHeightFalloff = fog->heightFalloff;
        settings.fogAnisotropy = fog->anisotropy;
    }

    if (const auto* clouds = registry.try_get<SceneCloudsComponent>(settingsEntity);
        clouds != nullptr && clouds->enabled)
    {
        settings.cloudEnabled = true;
        settings.cloudCoverage = clouds->coverage;
        settings.cloudDensity = clouds->density;
        settings.cloudBaseHeight = clouds->baseHeight;
        settings.cloudThickness = clouds->thickness;
        settings.cloudSpeed = clouds->speed;
        settings.cloudAbsorption = clouds->absorption;
        settings.cloudAmbient = clouds->ambient;
        settings.cloudSteps = clouds->steps;
        settings.cloudColor = clouds->color;
    }

    if (const auto* sun = registry.try_get<SceneSunComponent>(settingsEntity);
        sun != nullptr && sun->enabled)
    {
        settings.sunEnabled = true;
        settings.sunIntensity = sun->intensity;
        settings.sunAngularRadius = sun->angularRadius;
        settings.sunGlow = sun->glow;
        settings.sunFlareIntensity = sun->flareIntensity;
        settings.sunFlareGhosts = sun->flareGhosts;
        settings.sunOcclusion = sun->occlusion;
        settings.sunColor = sun->color;
    }

    if (const auto* vegetation = registry.try_get<SceneVegetationComponent>(settingsEntity);
        vegetation != nullptr && vegetation->enabled)
    {
        settings.vegetationEnabled = true;
        settings.vegetationGrassDensity = vegetation->grassDensity;
        settings.vegetationGrassDistance = vegetation->grassDistance;
        settings.vegetationGrassMaxDistance = vegetation->grassMaxDistance;
        settings.vegetationGrassHeight = vegetation->grassHeight;
        settings.vegetationTreeDensity = vegetation->treeDensity;
        settings.vegetationTreeDistance = vegetation->treeDistance;
        settings.vegetationTreeBillboardDistance = vegetation->treeBillboardDistance;
        settings.vegetationTreeHeight = vegetation->treeHeight;
        settings.vegetationWindStrength = vegetation->windStrength;
        settings.vegetationSeed = vegetation->seed;
        settings.vegetationGrassColor = vegetation->grassColor;
        settings.vegetationTreeColor = vegetation->treeColor;
        settings.vegetationTrunkColor = vegetation->trunkColor;
    }
    if (const auto* rocks = registry.try_get<SceneRocksComponent>(settingsEntity);
        rocks != nullptr && rocks->enabled)
    {
        settings.rocksEnabled = true;
        settings.rocksDensity = rocks->density;
        settings.rocksDrawDistance = rocks->drawDistance;
        settings.rocksMinScale = rocks->minScale;
        settings.rocksMaxScale = rocks->maxScale;
        settings.rocksSeed = rocks->seed;
    }
    if (const auto* ponds = registry.try_get<ScenePondsComponent>(settingsEntity);
        ponds != nullptr && ponds->enabled)
    {
        settings.pondsEnabled = true;
        settings.pondsCount = ponds->count;
        settings.pondsMinRadius = ponds->minRadius;
        settings.pondsMaxRadius = ponds->maxRadius;
        settings.pondsMaxDepth = ponds->maxDepth;
        settings.pondsRippleStrength = ponds->rippleStrength;
        settings.pondsSeed = ponds->seed;
        settings.pondsShallowColor = ponds->shallowColor;
        settings.pondsDeepColor = ponds->deepColor;
    }

    if (const auto* weather = registry.try_get<SceneWeatherComponent>(settingsEntity);
        weather != nullptr && weather->enabled && weather->intensity > 0.0f)
    {
        settings.weatherEnabled = true;
        settings.weatherType = weather->type;
        settings.weatherIntensity = weather->intensity;
        settings.weatherWindSpeed = weather->windSpeed;
        settings.weatherWetness = weather->wetness;
        settings.weatherLightningRate = weather->lightningRate;
        settings.weatherLightningStrength = weather->lightningStrength;
        settings.weatherRainColor = weather->rainColor;
        settings.weatherSnowColor = weather->snowColor;
    }

    if (const auto* godRays = registry.try_get<SceneGodRaysComponent>(settingsEntity);
        godRays != nullptr && godRays->enabled)
    {
        settings.godRaysEnabled = true;
        settings.godRaysIntensity = godRays->intensity;
        settings.godRaysDensity = godRays->density;
        settings.godRaysDecay = godRays->decay;
        settings.godRaysWeight = godRays->weight;
        settings.godRaysThreshold = godRays->threshold;
        settings.godRaysFalloff = godRays->falloff;
        settings.godRaysSamples = godRays->samples;
        settings.godRaysColor = godRays->color;
    }
    if (const auto* ssgi = registry.try_get<SceneSsgiComponent>(settingsEntity);
        ssgi != nullptr && ssgi->enabled)
    {
        settings.ssgiEnabled = true;
        settings.ssgiStrength = ssgi->strength;
        settings.ssgiRadius = ssgi->radius;
    }
    if (const auto* gtao = registry.try_get<SceneGtaoComponent>(settingsEntity);
        gtao != nullptr && gtao->enabled)
    {
        settings.gtaoEnabled = true;
        settings.gtaoDirections = gtao->directions;
        settings.gtaoSteps = gtao->steps;
        settings.gtaoStrength = gtao->strength;
    }
    if (const auto* contact = registry.try_get<SceneContactComponent>(settingsEntity);
        contact != nullptr && contact->enabled)
    {
        settings.contactEnabled = true;
        settings.contactRadius = contact->radius;
        settings.contactStrength = contact->strength;
    }
    if (const auto* npr = registry.try_get<SceneNprComponent>(settingsEntity);
        npr != nullptr && npr->enabled)
    {
        settings.nprEnabled = npr->mode != 0;
        settings.nprMode = npr->mode;
        settings.nprBands = npr->bands;
        settings.nprOutline = npr->outline;
    }
    if (const auto* grade = registry.try_get<SceneGradeComponent>(settingsEntity);
        grade != nullptr && grade->enabled)
    {
        settings.gradeEnabled = true;
        settings.gradeTonemap = grade->tonemap;
        settings.gradeSaturation = grade->saturation;
        settings.gradeContrast = grade->contrast;
        settings.gradeGamma = grade->gamma;
        settings.gradeWhiteBalance = grade->whiteBalance;
        settings.gradeTemp = grade->temperature;
        settings.gradeTint = grade->tint;
    }
    if (const auto* lens = registry.try_get<SceneLensComponent>(settingsEntity);
        lens != nullptr && lens->enabled)
    {
        settings.lensEnabled = true;
        settings.lensVignette = lens->vignette;
        settings.lensChroma = lens->chroma;
        settings.lensDirt = lens->dirt;
    }
    if (const auto* dof = registry.try_get<SceneDofComponent>(settingsEntity);
        dof != nullptr && dof->enabled)
    {
        settings.dofEnabled = true;
        settings.dofFocusDistance = dof->focusDistance;
        settings.dofAperture = dof->aperture;
        settings.dofMaxCoc = dof->maxCoc;
    }
    if (const auto* distort = registry.try_get<SceneDistortComponent>(settingsEntity);
        distort != nullptr && distort->enabled)
    {
        settings.distortEnabled = true;
        settings.distortCenterX = distort->centerX;
        settings.distortCenterY = distort->centerY;
        settings.distortRadius = distort->radius;
        settings.distortFalloff = distort->falloff;
        settings.distortStrength = distort->strength;
    }
    if (const auto* atmosphere = registry.try_get<SceneAtmosphereComponent>(settingsEntity);
        atmosphere != nullptr && atmosphere->enabled)
    {
        settings.atmosphereEnabled = true;
        settings.atmosphereMultiscatter = atmosphere->multiscatter;
        settings.atmosphereSunScale = atmosphere->sunScale;
    }
    if (const auto* sky = registry.try_get<SceneSkyComponent>(settingsEntity);
        sky != nullptr && sky->enabled)
    {
        settings.skyEnabled = true;
        settings.skySphere = sky->sphere;
        settings.skyIntensity = sky->intensity;
        settings.skyRotation = sky->rotation;
        settings.skySaturation = sky->saturation;
        settings.skyHalo = sky->halo;
        settings.skyHaloExponent = sky->haloExponent;
        settings.skyDisk = sky->disk;
        settings.skyHorizon = sky->horizon;
    }
    // 决策 170：上面每段只在 enabled == true 时才改 settings，enabled == false 时什么都不做 ——
    // 于是场景文件里「关掉水面/云/雾/太阳/阴影」会被 engine.json 的默认值覆盖，只有 --set 才管用
    // （用户实测：scene.water.enabled=false 后水面照样在画）。这里补上显式的关闭分支。
    if (const auto* shadows = registry.try_get<SceneShadowsComponent>(settingsEntity); shadows != nullptr && !shadows->enabled)
        settings.shadowEnabled = false;
    if (const auto* bloom = registry.try_get<SceneBloomComponent>(settingsEntity); bloom != nullptr && !bloom->enabled)
        settings.bloomEnabled = false;
    if (const auto* ssao = registry.try_get<SceneSsaoComponent>(settingsEntity); ssao != nullptr && !ssao->enabled)
        settings.ssaoEnabled = false;
    if (const auto* ssr = registry.try_get<SceneSsrComponent>(settingsEntity); ssr != nullptr && !ssr->enabled)
        settings.ssrEnabled = false;
    if (const auto* motionBlur = registry.try_get<SceneMotionBlurComponent>(settingsEntity); motionBlur != nullptr && !motionBlur->enabled)
        settings.motionBlurEnabled = false;
    if (const auto* taa = registry.try_get<SceneTaaComponent>(settingsEntity); taa != nullptr && !taa->enabled)
        settings.taaEnabled = false;
    if (const auto* water = registry.try_get<SceneWaterComponent>(settingsEntity); water != nullptr && !water->enabled)
        settings.waterEnabled = false;
    if (const auto* fog = registry.try_get<SceneFogComponent>(settingsEntity); fog != nullptr && !fog->enabled)
        settings.fogEnabled = false;
    if (const auto* clouds = registry.try_get<SceneCloudsComponent>(settingsEntity); clouds != nullptr && !clouds->enabled)
        settings.cloudEnabled = false;
    if (const auto* sun = registry.try_get<SceneSunComponent>(settingsEntity); sun != nullptr && !sun->enabled)
        settings.sunEnabled = false;
    if (const auto* vegetation = registry.try_get<SceneVegetationComponent>(settingsEntity); vegetation != nullptr && !vegetation->enabled)
        settings.vegetationEnabled = false;
    if (const auto* rocks = registry.try_get<SceneRocksComponent>(settingsEntity); rocks != nullptr && !rocks->enabled)
        settings.rocksEnabled = false;
    if (const auto* ponds = registry.try_get<ScenePondsComponent>(settingsEntity); ponds != nullptr && !ponds->enabled)
        settings.pondsEnabled = false;
    if (const auto* godRays = registry.try_get<SceneGodRaysComponent>(settingsEntity); godRays != nullptr && !godRays->enabled)
        settings.godRaysEnabled = false;
    if (const auto* ssgi = registry.try_get<SceneSsgiComponent>(settingsEntity); ssgi != nullptr && !ssgi->enabled)
        settings.ssgiEnabled = false;
    if (const auto* gtao = registry.try_get<SceneGtaoComponent>(settingsEntity); gtao != nullptr && !gtao->enabled)
        settings.gtaoEnabled = false;
    if (const auto* contact = registry.try_get<SceneContactComponent>(settingsEntity); contact != nullptr && !contact->enabled)
        settings.contactEnabled = false;
    if (const auto* npr = registry.try_get<SceneNprComponent>(settingsEntity); npr != nullptr && !npr->enabled)
        settings.nprEnabled = false;
    if (const auto* grade = registry.try_get<SceneGradeComponent>(settingsEntity); grade != nullptr && !grade->enabled)
        settings.gradeEnabled = false;
    if (const auto* lens = registry.try_get<SceneLensComponent>(settingsEntity); lens != nullptr && !lens->enabled)
        settings.lensEnabled = false;
    if (const auto* dof = registry.try_get<SceneDofComponent>(settingsEntity); dof != nullptr && !dof->enabled)
        settings.dofEnabled = false;
    if (const auto* distort = registry.try_get<SceneDistortComponent>(settingsEntity); distort != nullptr && !distort->enabled)
        settings.distortEnabled = false;
    if (const auto* atmosphere = registry.try_get<SceneAtmosphereComponent>(settingsEntity); atmosphere != nullptr && !atmosphere->enabled)
        settings.atmosphereEnabled = false;
    if (const auto* sky = registry.try_get<SceneSkyComponent>(settingsEntity); sky != nullptr && !sky->enabled)
        settings.skyEnabled = false;}

} // namespace scene
