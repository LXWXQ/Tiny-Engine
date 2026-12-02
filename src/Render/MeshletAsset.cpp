#include "Render/MeshletAsset.h"

#include <cstdio>
#include <cstring>
#include <string>

namespace tiny::meshlet
{
    namespace
    {
        bool readWholeFile(const char* path, std::vector<uint8_t>& bytes, std::string& error)
        {
            std::FILE* file = std::fopen(path, "rb");
            if (file == nullptr)
            {
                error = std::string("cannot open ") + path;
                return false;
            }
            bool ok = std::fseek(file, 0, SEEK_END) == 0;
            const long size = ok ? std::ftell(file) : -1L;
            ok = ok && size > 0;
            if (ok) { ok = std::fseek(file, 0, SEEK_SET) == 0; }
            if (ok)
            {
                bytes.resize(static_cast<size_t>(size));
                ok = std::fread(bytes.data(), 1u, bytes.size(), file) == bytes.size();
            }
            std::fclose(file);
            if (!ok)
            {
                error = std::string("cannot read ") + path;
                bytes.clear();
            }
            return ok;
        }

        void readU32(const uint8_t*& cursor, uint32_t& value)
        {
            std::memcpy(&value, cursor, sizeof(value));
            cursor += sizeof(value);
        }
    }

    bool loadMeshletAsset(const char* path, MeshletAsset& out, std::string& error)
    {
        error.clear();
        if (path == nullptr || path[0] == '\0')
        {
            error = "empty path";
            return false;
        }

        std::vector<uint8_t> bytes;
        if (!readWholeFile(path, bytes, error)) { return false; }
        if (bytes.size() < kFileHeaderBytes)
        {
            error = "file shorter than header";
            return false;
        }

        const uint8_t* cursor = bytes.data();
        uint32_t header[8] = {};
        for (uint32_t& field : header) { readU32(cursor, field); }

        const uint32_t magic = header[0];
        const uint32_t version = header[1];
        const uint32_t clusterCount = header[2];
        const uint32_t vertexCount = header[3];
        const uint32_t indexCount = header[4];
        if (magic != kFileMagic) { error = "bad magic"; return false; }
        if (version != kFileVersion) { error = "unsupported version"; return false; }
        if (clusterCount == 0u || vertexCount == 0u || indexCount == 0u) { error = "empty asset"; return false; }

        const uint64_t expected = static_cast<uint64_t>(kFileHeaderBytes) +
                                  static_cast<uint64_t>(clusterCount) * kClusterBytes +
                                  static_cast<uint64_t>(vertexCount) * 12u +
                                  static_cast<uint64_t>(indexCount) +
                                  (((header[7] & kFileFlagVertexAttributes) != 0u)
                                       ? static_cast<uint64_t>(vertexCount) *
                                             static_cast<uint64_t>(kNormalBytes + kUvBytes)
                                       : 0u);
        if (static_cast<uint64_t>(bytes.size()) != expected)
        {
            error = "size mismatch: header says " + std::to_string(expected) + " bytes, file has " +
                    std::to_string(bytes.size());
            return false;
        }

        std::vector<MeshletClusterPacked> clusters(clusterCount);
        std::memcpy(clusters.data(), cursor, static_cast<size_t>(clusterCount) * kClusterBytes);
        cursor += static_cast<size_t>(clusterCount) * kClusterBytes;

        std::vector<float> positions(static_cast<size_t>(vertexCount) * 3u);
        std::memcpy(positions.data(), cursor, static_cast<size_t>(vertexCount) * 12u);
        cursor += static_cast<size_t>(vertexCount) * 12u;

        std::vector<uint8_t> indices(indexCount);
        std::memcpy(indices.data(), cursor, indexCount);
        cursor += indexCount;

        // 决策 120（资产 v2）：属性段在 indices 之后，法线（4 B/顶点）再 UV（4 B/顶点）。
        std::vector<int8_t> normals;
        std::vector<uint16_t> uvs;
        if ((header[7] & kFileFlagVertexAttributes) != 0u)
        {
            normals.resize(static_cast<size_t>(vertexCount) * 4u);
            std::memcpy(normals.data(), cursor, static_cast<size_t>(vertexCount) * kNormalBytes);
            cursor += static_cast<size_t>(vertexCount) * kNormalBytes;

            uvs.resize(static_cast<size_t>(vertexCount) * 2u);
            for (uint32_t i = 0; i < vertexCount; ++i)
            {
                uvs[static_cast<size_t>(i) * 2u + 0u] = static_cast<uint16_t>(cursor[0] | (cursor[1] << 8));
                uvs[static_cast<size_t>(i) * 2u + 1u] = static_cast<uint16_t>(cursor[2] | (cursor[3] << 8));
                cursor += kUvBytes;
            }
        }

        for (uint32_t i = 0; i < clusterCount; ++i)
        {
            const MeshletClusterPacked& cluster = clusters[i];
            const uint32_t vertices = unpackVertexCount(cluster.word0);
            const uint32_t triangles = unpackTriangleCount(cluster.word1);
            if (vertices == 0u || vertices > kMaxClusterVertices)
            {
                error = "cluster " + std::to_string(i) + ": vertex count out of range";
                return false;
            }
            if (triangles == 0u || triangles > kMaxClusterTriangles)
            {
                error = "cluster " + std::to_string(i) + ": triangle count out of range";
                return false;
            }
            if (static_cast<uint64_t>(cluster.vertexOffset) + vertices > vertexCount)
            {
                error = "cluster " + std::to_string(i) + ": vertex slice out of range";
                return false;
            }
            if (static_cast<uint64_t>(cluster.indexOffset) + static_cast<uint64_t>(triangles) * 3u > indexCount)
            {
                error = "cluster " + std::to_string(i) + ": index slice out of range";
                return false;
            }
            for (uint32_t k = 0; k < triangles * 3u; ++k)
            {
                if (indices[static_cast<size_t>(cluster.indexOffset) + k] >= vertices)
                {
                    error = "cluster " + std::to_string(i) + ": index out of cluster range";
                    return false;
                }
            }
        }

        out.clusters = std::move(clusters);
        out.positions = std::move(positions);
        out.indices = std::move(indices);
        out.normals = std::move(normals);
        out.uvs = std::move(uvs);
        out.lodCount = header[5];
        out.sourceTriangles = header[6];
        out.fileFlags = header[7];
        return true;
    }

    bool selfTestAsset(std::string& report)
    {
        report.clear();
        bool ok = true;
        auto expect = [&ok, &report](bool condition, const char* what)
        {
            if (!condition)
            {
                ok = false;
                report += std::string("  FAIL ") + what + "\n";
            }
        };

        expect(sizeof(MeshletClusterPacked) == kClusterBytes, "sizeof(MeshletClusterPacked) == 48");
        expect(kFileHeaderBytes == 32u, "header is 32 bytes");
        expect(kFileMagic == 0x4C43534Du, "magic is 'MSCL'");
        expect(kFileVersion == 1u, "file version is 1");
        expect(kMaxClusterVertices == 128u && kMaxClusterTriangles == 255u, "cluster caps are 128 / 255");

        // 位域往返：用冻结的编解码器拼一个簇，再逐字段读回来。
        MeshletClusterPacked probe = {};
        const uint32_t positionOffset = encodePositionOffset(0.5f);
        probe.word0 = packWord0(64u, positionOffset);
        probe.word1 = packWord1(124u, kDefaultIndexBits, 2u, kClusterFlagLeaf);
        expect(unpackVertexCount(probe.word0) == 64u, "word0 vertex count round-trip");
        expect(unpackPositionOffset(probe.word0) == positionOffset, "word0 position offset round-trip");
        expect(unpackTriangleCount(probe.word1) == 124u, "word1 triangle count round-trip");
        expect(unpackIndexBits(probe.word1) == kDefaultIndexBits, "word1 index bits round-trip");
        expect(unpackLodLevel(probe.word1) == 2u, "word1 lod round-trip");
        expect(unpackClusterFlags(probe.word1) == kClusterFlagLeaf, "word1 flags round-trip");

        report = ok ? "meshlet asset loader: format constants + bitfield round-trip PASS"
                    : "meshlet asset loader: FAIL\n" + report;
        return ok;
    }
}