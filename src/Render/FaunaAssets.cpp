#include "Render/FaunaAssets.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

namespace fauna
{

bool loadAssetSet(const std::string& path, AssetSet& out, std::string* error)
{
    out = AssetSet{};
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in)
    {
        if (error != nullptr)
            *error = "cannot open " + path;
        return false;
    }
    const std::streamsize size = in.tellg();
    if (size < static_cast<std::streamsize>(kAssetHeaderWords * 4) || (size % 4) != 0)
    {
        if (error != nullptr)
            *error = "bad size " + std::to_string(size);
        return false;
    }
    in.seekg(0);
    out.words.resize(static_cast<size_t>(size) / 4);
    if (!in.read(reinterpret_cast<char*>(out.words.data()), size))
    {
        if (error != nullptr)
            *error = "read failed";
        return false;
    }

    const uint32_t* w = out.words.data();
    const uint32_t wordCount = static_cast<uint32_t>(out.words.size());
    if (w[0] != 0x31424E46u)
    {
        if (error != nullptr)
            *error = "bad magic";
        return false;
    }
    const uint32_t version = w[1];
    const uint32_t kindCount = w[2];
    const uint32_t clipsPerKind = w[3];
    const uint32_t headerWords = w[4];
    if (version != 1u || kindCount > static_cast<uint32_t>(kAssetKindCount) ||
        clipsPerKind != static_cast<uint32_t>(kAssetClipsPerKind) ||
        headerWords != static_cast<uint32_t>(kAssetHeaderWords) || headerWords >= wordCount)
    {
        if (error != nullptr)
            *error = "unsupported header";
        return false;
    }

    const uint32_t* vertexCounts = w + 5;
    const uint32_t* clipFirst = w + 9;
    const uint32_t* clipFrames = w + 25;
    const float* clipDur = reinterpret_cast<const float*>(w + 41);
    const float* boxes = reinterpret_cast<const float*>(w + 57);

    size_t cursor = headerWords;
    for (uint32_t kind = 0; kind < kindCount; ++kind)
    {
        if (cursor >= wordCount)
        {
            if (error != nullptr)
                *error = "truncated stream";
            return false;
        }
        const uint32_t indexCount = w[cursor++];
        const uint32_t vc = vertexCounts[kind];
        const size_t need = static_cast<size_t>(vc) * 11u + indexCount;
        if (cursor + need > wordCount)
        {
            if (error != nullptr)
                *error = "truncated species";
            return false;
        }
        AssetSpecies& sp = out.species[kind];
        sp.vertices.resize(vc);
        const float* vf = reinterpret_cast<const float*>(w + cursor);
        for (uint32_t i = 0; i < vc; ++i)
        {
            Vertex v{};
            v.position = glm::vec3(vf[0], vf[1], vf[2]);
            v.color = glm::vec3(std::pow(std::max(vf[3], 0.0f), 2.2f), std::pow(std::max(vf[4], 0.0f), 2.2f),
                                std::pow(std::max(vf[5], 0.0f), 2.2f));
            v.normal = glm::vec3(vf[6], vf[7], vf[8]);
            v.uv = glm::vec2(vf[9], vf[10]);
            sp.vertices[i] = v;
            vf += 11;
        }
        cursor += static_cast<size_t>(vc) * 11u;
        sp.indices.assign(w + cursor, w + cursor + indexCount);
        cursor += indexCount;
        for (uint32_t c = 0; c < static_cast<uint32_t>(kAssetClipsPerKind); ++c)
        {
            const uint32_t ci = kind * static_cast<uint32_t>(kAssetClipsPerKind) + c;
            sp.clips[c].firstWord = headerWords + clipFirst[ci];
            sp.clips[c].frameCount = clipFrames[ci];
            sp.clips[c].duration = clipDur[ci];
        }
        sp.box = glm::vec4(boxes[kind * 4 + 0], boxes[kind * 4 + 1], boxes[kind * 4 + 2], boxes[kind * 4 + 3]);
    }
    out.loaded = true;
    return true;
}

} // namespace fauna
