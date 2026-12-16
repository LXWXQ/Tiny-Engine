#pragma once

#include <cstdint>
#include <cmath>
#include <limits>
#include <string>

namespace terrain
{

enum class TerrainSurfaceStyle : uint32_t
{
    Natural = 0,
    Arid = 1,
    Alpine = 2,
    Lush = 3
};

inline const char* terrainSurfaceStyleLabel(uint32_t style)
{
    switch (style)
    {
    case 1: return "Arid";
    case 2: return "Alpine";
    case 3: return "Lush";
    default: return "Natural";
    }
}

// Pure, serializable terrain parameters. This type deliberately has no
// dependency on Vulkan, EnTT or the editor so it can be unit-tested and later
// reused by an asynchronous/chunked generator.
struct TerrainConfig
{
    static constexpr uint32_t kMinResolution = 2;
    // 1025 同时覆盖 8192 m 大世界的近景细节（格距 ~8 m）。
    static constexpr uint32_t kMaxResolution = 1025;

    uint32_t seed = 12345;

    uint32_t resolutionX = 257;
    uint32_t resolutionZ = 257;

    float sizeX = 100.0f;
    float sizeZ = 100.0f;

    // World-space center of the noise sampling domain. Mesh vertices remain
    // local XZ around zero; streaming chunk entities set this to their world
    // center so independently generated neighbors share one continuous field.
    // F2-h：绝对噪声锚点用 double。噪声本身仍是 float（CPU/GPU 必须逐位一致），
    // 所以这里只保证「锚点累加不丢精度」，采样精度上限见 docs/30-systems/terrain.md。
    double sampleOriginX = 0.0;
    double sampleOriginZ = 0.0;

    float baseHeight = 0.0f;
    float heightScale = 25.0f;

    float noiseFrequency = 0.01f;
    uint32_t octaveCount = 6;

    float persistence = 0.5f;
    float lacunarity = 2.0f;

    float ridgeWeight = 0.0f;
    float detailWeight = 0.25f;
    float edgeFalloff = 0.0f;

    // Stage 6 shape controls. Defaults preserve the MVP height function.
    float heightCurve = 1.0f;
    float islandWeight = 0.0f;
    float islandRadius = 0.8f;
    float ridgeSharpness = 1.0f;
    float detailFrequency = 2.37f;

    // Fragment-shader texture-layer normal/macro strength.
    float materialDetailStrength = 0.65f;

    float uvTiling = 1.0f;

    // Single terrain stretches vertex-color ramp to its local min/max. Streamed
    // chunks must use the same absolute [0,1] ramp or adjacent chunks get
    // different tints.
    bool localColorRange = true;

    // Diagnostic/A-B switch. Stitched LOD boundaries work without skirts, but
    // skirts remain enabled by default as a conservative fallback.
    bool skirtsEnabled = true;

    // Stage 7 chunk foundation. One Model owns chunkGridX*chunkGridZ contiguous
    // index ranges; each range gets its own local AABB for frustum culling.
    uint32_t chunkGridX = 2;
    uint32_t chunkGridZ = 2;

    // Stage 7 LOD: prebuild 1..3 index ranges per chunk. Distance scale only
    // changes runtime LOD selection and does not require a mesh rebuild.
    uint32_t lodLevelCount = 3;
    float lodDistanceScale = 1.0f;

    // Shader-only material variant. Changing it never requires mesh rebuild.
    TerrainSurfaceStyle surfaceStyle = TerrainSurfaceStyle::Natural;

    // B-08: bounded terrain material-set index (0..3). Set 0 is the default
    // external/procedural set; sets 1..3 are loaded on demand by TerrainMaterial.
    static constexpr uint32_t kMaxMaterialSets = 4;
    uint32_t materialSetIndex = 0;

    bool validate(std::string& errorMessage) const
    {
        errorMessage.clear();

        return validateResolution(errorMessage)
            && validateExtent(errorMessage)
            && validateNoise(errorMessage)
            && validateShape(errorMessage)
            && validateMaterial(errorMessage)
            && validateStreaming(errorMessage)
            && validateCounts(errorMessage);
    }

private:
    // Checkers are grouped by the thing a caller would have to fix, so a
    // failure names a field and nothing else. Error strings are asserted by
    // terrain self-tests, so the wording stays byte-identical.
    static bool reject(const char* message, std::string& errorMessage)
    {
        errorMessage = message;
        return false;
    }

    // Inclusive on both ends. NaN fails both comparisons, so a separate
    // isfinite() branch is not needed.
    static bool requireRange(std::string& errorMessage, const char* message,
                             double value, double low, double high)
    {
        if (!(value >= low) ||
            !(value <= high))
        {
            return reject(message, errorMessage);
        }
        return true;
    }

    // Exclusive on the low end: sizeX/sizeZ must be strictly positive.
    static bool requireAbove(std::string& errorMessage, const char* message,
                             double value, double lowExclusive, double highInclusive)
    {
        if (!(value > lowExclusive) ||
            !(value <= highInclusive))
        {
            return reject(message, errorMessage);
        }
        return true;
    }

    bool validateResolution(std::string& errorMessage) const
    {
        return requireRange(errorMessage, "resolutionX must be in [2, 1025]",
                            resolutionX, kMinResolution, kMaxResolution)
            && requireRange(errorMessage, "resolutionZ must be in [2, 1025]",
                            resolutionZ, kMinResolution, kMaxResolution);
    }

    bool validateExtent(std::string& errorMessage) const
    {
        return requireAbove(errorMessage, "sizeX must be finite and in (0, 16384]",
                            sizeX, 0.0f, 16384.0f)
            && requireAbove(errorMessage, "sizeZ must be finite and in (0, 16384]",
                            sizeZ, 0.0f, 16384.0f)
            && requireRange(errorMessage, "sampleOriginX/Z must be finite and in [-1e12, 1e12]",
                            sampleOriginX, -1.0e12f, 1.0e12f)
            && requireRange(errorMessage, "sampleOriginX/Z must be finite and in [-1e12, 1e12]",
                            sampleOriginZ, -1.0e12f, 1.0e12f)
            && requireRange(errorMessage, "baseHeight must be finite and in [-10000, 10000]",
                            baseHeight, -10000.0f, 10000.0f)
            && requireRange(errorMessage, "heightScale must be finite and in [0, 1000]",
                            heightScale, 0.0f, 1000.0f);
    }

    bool validateNoise(std::string& errorMessage) const
    {
        return requireRange(errorMessage, "noiseFrequency must be finite and in [0.0001, 10]",
                            noiseFrequency, 0.0001f, 10.0f)
            && requireRange(errorMessage, "octaveCount must be in [1, 8]",
                            octaveCount, 1, 8)
            && requireRange(errorMessage, "persistence must be finite and in [0.05, 0.95]",
                            persistence, 0.05f, 0.95f)
            && requireRange(errorMessage, "lacunarity must be finite and in [1.1, 4.0]",
                            lacunarity, 1.1f, 4.0f);
    }

    bool validateShape(std::string& errorMessage) const
    {
        return requireRange(errorMessage, "ridgeWeight must be finite and in [0, 1]",
                            ridgeWeight, 0.0f, 1.0f)
            && requireRange(errorMessage, "detailWeight must be finite and in [0, 1]",
                            detailWeight, 0.0f, 1.0f)
            && requireRange(errorMessage, "edgeFalloff must be finite and in [0, 1]",
                            edgeFalloff, 0.0f, 1.0f)
            && requireRange(errorMessage, "heightCurve must be finite and in [0.25, 4]",
                            heightCurve, 0.25f, 4.0f)
            && requireRange(errorMessage, "islandWeight must be finite and in [0, 1]",
                            islandWeight, 0.0f, 1.0f)
            && requireRange(errorMessage, "islandRadius must be finite and in [0.1, 1]",
                            islandRadius, 0.1f, 1.0f)
            && requireRange(errorMessage, "ridgeSharpness must be finite and in [0.25, 4]",
                            ridgeSharpness, 0.25f, 4.0f)
            && requireRange(errorMessage, "detailFrequency must be finite and in [1, 8]",
                            detailFrequency, 1.0f, 8.0f);
    }

    bool validateMaterial(std::string& errorMessage) const
    {
        return requireRange(errorMessage, "materialDetailStrength must be finite and in [0, 1]",
                            materialDetailStrength, 0.0f, 1.0f)
            && requireRange(errorMessage, "uvTiling must be finite and in [0.01, 100]",
                            uvTiling, 0.01f, 100.0f)
            && requireRange(errorMessage, "surfaceStyle must be in [0, 3]",
                            static_cast<uint32_t>(surfaceStyle), 0u, 3u)
            && requireRange(errorMessage, "materialSetIndex must be in [0, 3]",
                            materialSetIndex, 0u, kMaxMaterialSets - 1u);
    }

    bool validateStreaming(std::string& errorMessage) const
    {
        return requireRange(errorMessage, "chunkGridX/Z must be in [1, 4]", chunkGridX, 1u, 4u)
            && requireRange(errorMessage, "chunkGridX/Z must be in [1, 4]", chunkGridZ, 1u, 4u)
            && requireRange(errorMessage, "lodLevelCount must be in [1, 3]",
                            lodLevelCount, 1u, 3u)
            && requireRange(errorMessage, "lodDistanceScale must be finite and in [0.25, 4]",
                            lodDistanceScale, 0.25f, 4.0f);
    }

    // Keep the checks explicit even though the resolution cap already makes
    // the current limits safe. If the cap changes, vertex/index counts and
    // the 32-bit index buffer must remain representable.
    bool validateCounts(std::string& errorMessage) const
    {
        const size_t vertexCount = static_cast<size_t>(resolutionX) * resolutionZ;
        const size_t quadCount = static_cast<size_t>(resolutionX - 1u) *
                                 static_cast<size_t>(resolutionZ - 1u);
        if (quadCount > (std::numeric_limits<size_t>::max() / 6u))
            return reject("terrain index count overflows size_t", errorMessage);
        const size_t indexCount = quadCount * 6u;
        const size_t maxCount = static_cast<size_t>(std::numeric_limits<uint32_t>::max());
        if (vertexCount > maxCount || indexCount > maxCount)
            return reject("terrain mesh exceeds 32-bit vertex/index limits", errorMessage);
        return true;
    }

public:

    // Fields that affect the generated geometry. materialDetailStrength,
    // uvTiling and surfaceStyle are shader-only, so changing them must not
    // require a mesh rebuild.
    bool geometryEquals(const TerrainConfig& other) const
    {
        return seed == other.seed &&
               resolutionX == other.resolutionX &&
               resolutionZ == other.resolutionZ &&
               sizeX == other.sizeX &&
               sizeZ == other.sizeZ &&
               sampleOriginX == other.sampleOriginX &&
               sampleOriginZ == other.sampleOriginZ &&
               baseHeight == other.baseHeight &&
               heightScale == other.heightScale &&
               noiseFrequency == other.noiseFrequency &&
               octaveCount == other.octaveCount &&
               persistence == other.persistence &&
               lacunarity == other.lacunarity &&
               ridgeWeight == other.ridgeWeight &&
               detailWeight == other.detailWeight &&
               edgeFalloff == other.edgeFalloff &&
               heightCurve == other.heightCurve &&
               islandWeight == other.islandWeight &&
               islandRadius == other.islandRadius &&
               ridgeSharpness == other.ridgeSharpness &&
               detailFrequency == other.detailFrequency &&
               localColorRange == other.localColorRange &&
               skirtsEnabled == other.skirtsEnabled &&
               chunkGridX == other.chunkGridX &&
               chunkGridZ == other.chunkGridZ &&
               lodLevelCount == other.lodLevelCount;
    }

    bool operator==(const TerrainConfig& other) const
    {
        return geometryEquals(other) &&
               materialDetailStrength == other.materialDetailStrength &&
               uvTiling == other.uvTiling &&
               lodDistanceScale == other.lodDistanceScale &&
               surfaceStyle == other.surfaceStyle &&
               materialSetIndex == other.materialSetIndex;
    }

    bool operator!=(const TerrainConfig& other) const { return !(*this == other); }
};

} // namespace terrain
