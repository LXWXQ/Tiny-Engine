// P6-3 装配自检：无窗口渲染一帧并读回，退出码就是判据。
#include "Render/MeshletRenderPath.h"
#include "Render/MeshletRenderPathInternal.h"
#include "RHI/GBuffer.h"  // GBufferFormat：自检必须复用几何 pass 的附件格式

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

namespace tiny::meshletrender
{
    using namespace detail;
    using tiny::meshlet::MeshletAsset;
    using tiny::meshlet::loadMeshletAsset;

    bool MeshletRenderPath::selfTest(const char* assetPath, std::string& report)
    {
        report.clear();
        std::string error;

        MeshletAsset asset;
        // 缺省候选路径：先试显式给的，再试渲染引擎产物目录（build/meshlet），
        // 最后往两个构建目录的 golden-assets 里找（PreCommit 里不能强制要求某个构建目录已生成资产）。
        const std::vector<std::string> candidates = {
            (assetPath != nullptr && assetPath[0] != '\0') ? std::string(assetPath) : std::string("build/meshlet/teapot.idx"),
            "build/meshlet/teapot.idx",
            "build-ninja/golden-assets/teapot_v2.idx",
            "build/golden-assets/teapot_v2.idx",
            "build-ninja/golden-assets/teapot.idx",
            "build/golden-assets/teapot.idx",
        };
        std::string path;
        bool loaded = false;
        for (const auto& candidate : candidates)
        {
            if (loadMeshletAsset(candidate.c_str(), asset, error))
            {
                path = candidate;
                loaded = true;
                break;
            }
        }
        if (!loaded)
        {
            report += std::string("[meshlet-render] asset: FAIL (") + error + ")\n";
            report += "[meshlet-render] FAIL\n";
            return false;
        }
        report += std::string("[meshlet-render] asset: ") + path.c_str() + " clusters=" + std::to_string(asset.clusters.size()) +
                  " vertices=" + std::to_string(asset.positions.size() / 3u) +
                  " indices=" + std::to_string(asset.indices.size()) + "\n";

        HeadlessDevice gpu;
        std::string why;
        if (!createHeadlessGraphicsDevice(gpu, why))
        {
            report += "[meshlet-render] gpu: unavailable (" + why + ")\n";
            report += "[meshlet-render] FAIL\n";
            return false;
        }
        report += "[meshlet-render] gpu: " + gpu.name + "\n";

        uint32_t checks = 0u;
        uint32_t failures = 0u;
        auto check = [&](bool condition, const char* what) {
            ++checks;
            if (!condition)
            {
                ++failures;
            }
            char line[320];
            std::snprintf(line, sizeof(line), "[meshlet-render] check %u %s: %s\n", checks, what,
                          condition ? "ok" : "FAIL");
            report += line;
        };

        MeshletRenderPath path3d;
        const bool inited = path3d.init(gpu.device, gpu.physical, asset, error);
        check(inited, "init: vertex/index/indirect 缓冲 + 管线");
        if (!inited)
        {
            report += "[meshlet-render] " + error + "\n";
            report += "[meshlet-render] FAIL\n";
            gpu.destroy();
            return false;
        }
        check(path3d.clusterCount() == static_cast<uint32_t>(asset.clusters.size()), "cluster count 与资产一致");
        // tech-debt #29：线框档热重建。建完管线立即销毁重建一遍，后续渲染全部用重建后的管线。
        for (const bool wireframeMode : {true, false})
        {
            std::string rebuildError;
            const bool rebuilt = path3d.recreatePipelines(wireframeMode, rebuildError);
            check(rebuilt, wireframeMode ? "recreatePipelines(wireframe=true)" : "recreatePipelines(wireframe=false)");
            if (!rebuilt)
            {
                report += "[meshlet-render] recreatePipelines: " + rebuildError + "\n";
                report += "[meshlet-render] FAIL\n";
                gpu.destroy();
                return false;
            }
        }


        constexpr uint32_t kSize = 256u;
        // 自检必须用几何 pass 一模一样的 5 个 G-Buffer 附件：
        // 管线里 VkPipelineRenderingCreateInfo 声明了 5 个格式，少一个就会被验证层判违规、像素也写不进来。
        const VkFormat gBufferFormats[5] = {
            GBufferFormat::Position, GBufferFormat::Normal, GBufferFormat::Albedo,
            GBufferFormat::Pbr, GBufferFormat::Velocity};
        constexpr uint32_t kAlbedoIndex = 2u;
        const VkFormat depthFormat = VK_FORMAT_D32_SFLOAT;
        auto createImage = [&](VkFormat format, VkImageUsageFlags usage, VkImage& image, VkDeviceMemory& memory) {
            VkImageCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            info.imageType = VK_IMAGE_TYPE_2D;
            info.extent = {kSize, kSize, 1u};
            info.mipLevels = 1u;
            info.arrayLayers = 1u;
            info.format = format;
            info.tiling = VK_IMAGE_TILING_OPTIMAL;
            info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            info.usage = usage;
            info.samples = VK_SAMPLE_COUNT_1_BIT;
            info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            if (vkCreateImage(gpu.device, &info, nullptr, &image) != VK_SUCCESS)
            {
                return false;
            }
            VkMemoryRequirements requirements{};
            vkGetImageMemoryRequirements(gpu.device, image, &requirements);
            const uint32_t typeIndex =
                findMemoryTypeIndex(gpu.physical, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (typeIndex == UINT32_MAX)
            {
                return false;
            }
            VkMemoryAllocateInfo allocateInfo{};
            allocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            allocateInfo.allocationSize = requirements.size;
            allocateInfo.memoryTypeIndex = typeIndex;
            return vkAllocateMemory(gpu.device, &allocateInfo, nullptr, &memory) == VK_SUCCESS &&
                   vkBindImageMemory(gpu.device, image, memory, 0u) == VK_SUCCESS;
        };

        VkImage gBufferImages[5] = {};
        VkDeviceMemory gBufferMemory[5] = {};
        VkImage depthImage = VK_NULL_HANDLE;
        VkDeviceMemory depthMemory = VK_NULL_HANDLE;
        bool images = true;
        for (uint32_t attachmentIndex = 0u; attachmentIndex < 5u && images; ++attachmentIndex)
        {
            VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            if (attachmentIndex == kAlbedoIndex)
            {
                usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            }
            images = createImage(gBufferFormats[attachmentIndex], usage, gBufferImages[attachmentIndex],
                                 gBufferMemory[attachmentIndex]);
        }
        images = images && createImage(depthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, depthImage, depthMemory);
        check(images, "离屏 5 个 G-Buffer 附件 + 深度目标 (256x256)");
        if (!images)
        {
            path3d.shutdown();
            gpu.destroy();
            report += "[meshlet-render] FAIL\n";
            return false;
        }

        auto createView = [&](VkImage image, VkFormat format, VkImageAspectFlags aspect) {
            VkImageViewCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            info.image = image;
            info.viewType = VK_IMAGE_VIEW_TYPE_2D;
            info.format = format;
            info.subresourceRange.aspectMask = aspect;
            info.subresourceRange.levelCount = 1u;
            info.subresourceRange.layerCount = 1u;
            VkImageView view = VK_NULL_HANDLE;
            vkCreateImageView(gpu.device, &info, nullptr, &view);
            return view;
        };
        VkImageView gBufferViews[5] = {};
        for (uint32_t attachmentIndex = 0u; attachmentIndex < 5u; ++attachmentIndex)
        {
            gBufferViews[attachmentIndex] = createView(gBufferImages[attachmentIndex], gBufferFormats[attachmentIndex],
                                                       VK_IMAGE_ASPECT_COLOR_BIT);
        }
        VkImageView depthView = createView(depthImage, depthFormat, VK_IMAGE_ASPECT_DEPTH_BIT);
        bool viewsOk = depthView != VK_NULL_HANDLE;
        for (uint32_t attachmentIndex = 0u; attachmentIndex < 5u; ++attachmentIndex)
        {
            viewsOk = viewsOk && gBufferViews[attachmentIndex] != VK_NULL_HANDLE;
        }
        check(viewsOk, "5 个附件 + 深度的 image view");

        // 相机：正交投影把资产包围盒铺满目标，z 归一化到 [0,1]。
        float minB[3] = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
                         std::numeric_limits<float>::max()};
        float maxB[3] = {-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(),
                         -std::numeric_limits<float>::max()};
        for (size_t i = 0u; i + 2u < asset.positions.size(); i += 3u)
        {
            for (uint32_t axis = 0u; axis < 3u; ++axis)
            {
                minB[axis] = std::min(minB[axis], asset.positions[i + axis]);
                maxB[axis] = std::max(maxB[axis], asset.positions[i + axis]);
            }
        }
        float viewProjection[16] = {0.0f};
        float span[3];
        for (uint32_t axis = 0u; axis < 3u; ++axis)
        {
            span[axis] = std::max(maxB[axis] - minB[axis], 1.0e-6f);
        }
        viewProjection[0] = 2.0f / span[0];
        viewProjection[1 * 4 + 1] = 2.0f / span[1];
        viewProjection[2 * 4 + 2] = 1.0f / span[2];
        viewProjection[3 * 4 + 0] = -(minB[0] + maxB[0]) / span[0];
        viewProjection[3 * 4 + 1] = -(minB[1] + maxB[1]) / span[1];
        viewProjection[3 * 4 + 2] = -minB[2] / span[2];
        viewProjection[3 * 4 + 3] = 1.0f;
        const float tint[4] = {0.25f, 0.5f, 0.75f, 1.0f};

        VkCommandBufferAllocateInfo cmdInfo{};
        cmdInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cmdInfo.commandPool = gpu.pool;
        cmdInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cmdInfo.commandBufferCount = 1u;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        vkAllocateCommandBuffers(gpu.device, &cmdInfo, &cmd);
        vkResetCommandBuffer(cmd, 0u);
        VkCommandBufferBeginInfo beginInfo{};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cmd, &beginInfo);

        VkImageMemoryBarrier initial[6] = {};
        for (uint32_t attachmentIndex = 0u; attachmentIndex < 5u; ++attachmentIndex)
        {
            VkImageMemoryBarrier& barrier = initial[attachmentIndex];
            barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            barrier.image = gBufferImages[attachmentIndex];
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u};
            barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        }
        VkImageMemoryBarrier& toDepth = initial[5];
        toDepth.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toDepth.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toDepth.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        toDepth.image = depthImage;
        toDepth.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toDepth.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toDepth.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0u, 1u, 0u, 1u};
        toDepth.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                 VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                             0u, 0u, nullptr, 0u, nullptr, 6u, initial);

        VkRenderingAttachmentInfo colorAttachments[5] = {};
        for (uint32_t attachmentIndex = 0u; attachmentIndex < 5u; ++attachmentIndex)
        {
            VkRenderingAttachmentInfo& attachment = colorAttachments[attachmentIndex];
            attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            attachment.imageView = gBufferViews[attachmentIndex];
            attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            attachment.clearValue.color = {{0.0f, 0.0f, 0.0f, 0.0f}};
        }
        VkRenderingAttachmentInfo depthAttachment{};
        depthAttachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        depthAttachment.imageView = depthView;
        depthAttachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depthAttachment.clearValue.depthStencil = {1.0f, 0u};

        VkRenderingInfo rendering{};
        rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
        rendering.renderArea = {{0u, 0u}, {kSize, kSize}};
        rendering.layerCount = 1u;
        rendering.colorAttachmentCount = 5u;
        rendering.pColorAttachments = colorAttachments;
        rendering.pDepthAttachment = &depthAttachment;
        vkCmdBeginRendering(cmd, &rendering);

        VkViewport viewport{};
        viewport.width = static_cast<float>(kSize);
        viewport.height = static_cast<float>(kSize);
        viewport.maxDepth = 1.0f;
        VkRect2D scissor{{0u, 0u}, {kSize, kSize}};
        vkCmdSetViewport(cmd, 0u, 1u, &viewport);
        vkCmdSetScissor(cmd, 0u, 1u, &scissor);
        path3d.record(cmd, viewProjection, tint);
        vkCmdEndRendering(cmd);

        VkImageMemoryBarrier toTransfer{};
        toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toTransfer.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        toTransfer.image = gBufferImages[kAlbedoIndex];
        toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u};
        toTransfer.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0u,
                             0u, nullptr, 0u, nullptr, 1u, &toTransfer);

        // 读回 Albedo（R16G16B16A16_SFLOAT）：每像素 4 个 half = 8 字节。
        constexpr VkDeviceSize kAlbedoPixelBytes = 8u;
        Buffer readback;
        const bool readbackReady = createHostBuffer(
            gpu.device, gpu.physical, static_cast<VkDeviceSize>(kSize) * kSize * kAlbedoPixelBytes,
            VK_BUFFER_USAGE_TRANSFER_DST_BIT, readback, error);
        check(readbackReady, "读回缓冲");
        if (!readbackReady)
        {
            vkEndCommandBuffer(cmd);
            path3d.shutdown();
            gpu.destroy();
            report += "[meshlet-render] FAIL\n";
            return false;
        }
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u};
        region.imageExtent = {kSize, kSize, 1u};
        vkCmdCopyImageToBuffer(cmd, gBufferImages[kAlbedoIndex], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer,
                               1u, &region);

        VkBufferMemoryBarrier toHost{};
        toHost.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        toHost.buffer = readback.buffer;
        toHost.size = VK_WHOLE_SIZE;
        toHost.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toHost.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0u, 0u, nullptr, 1u,
                             &toHost, 0u, nullptr);
        vkEndCommandBuffer(cmd);

        VkFenceCreateInfo fenceInfo{};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        VkFence fence = VK_NULL_HANDLE;
        vkCreateFence(gpu.device, &fenceInfo, nullptr, &fence);
        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1u;
        submit.pCommandBuffers = &cmd;
        bool submitted = vkQueueSubmit(gpu.queue, 1u, &submit, fence) == VK_SUCCESS &&
                         vkWaitForFences(gpu.device, 1u, &fence, VK_TRUE, 3000000000ull) == VK_SUCCESS;
        check(submitted, "提交并等待 GPU");

        // half -> float（只处理有限值，够读回用）。
        auto halfToFloat = [](uint16_t value) {
            const uint32_t sign = static_cast<uint32_t>(value & 0x8000u) << 16;
            uint32_t exponent = (value >> 10) & 0x1Fu;
            uint32_t mantissa = value & 0x3FFu;
            uint32_t bits = 0u;
            if (exponent == 0u)
            {
                if (mantissa == 0u)
                {
                    bits = sign;
                }
                else
                {
                    while ((mantissa & 0x400u) == 0u)
                    {
                        mantissa <<= 1;
                        --exponent;
                    }
                    mantissa &= 0x3FFu;
                    const uint32_t e = exponent + 127u - 15u + 1u;
                    bits = sign | (e << 23) | (mantissa << 13);
                }
            }
            else if (exponent == 0x1Fu)
            {
                bits = sign | 0x7F800000u | (mantissa << 13);
            }
            else
            {
                const uint32_t e = exponent + 127u - 15u;
                bits = sign | (e << 23) | (mantissa << 13);
            }
            float out = 0.0f;
            std::memcpy(&out, &bits, sizeof(out));
            return out;
        };

        uint32_t covered = 0u;
        uint32_t exactTint = 0u;
        if (submitted)
        {
            const uint8_t* pixels = static_cast<const uint8_t*>(readback.mapped);
            for (uint32_t i = 0u; i < kSize * kSize; ++i)
            {
                const uint16_t* halfs = reinterpret_cast<const uint16_t*>(pixels + i * kAlbedoPixelBytes);
                const float alpha = halfToFloat(halfs[3]);
                if (alpha > 0.5f)
                {
                    ++covered;
                }
                const float red = halfToFloat(halfs[0]);
                const float green = halfToFloat(halfs[1]);
                const float blue = halfToFloat(halfs[2]);
                if (std::abs(red - tint[0]) <= 0.01f && std::abs(green - tint[1]) <= 0.01f &&
                    std::abs(blue - tint[2]) <= 0.01f)
                {
                    ++exactTint;
                }
            }
            char line[200];
            std::snprintf(line, sizeof(line), "[meshlet-render] pixels: covered=%u exact=%u of %u (%.1f%%)\n",
                          covered, exactTint, kSize * kSize, 100.0 * static_cast<double>(covered) / (kSize * kSize));
            report += line;
        }
        check(covered > 0u, "至少画出一个像素");
        check(covered * 100u >= kSize * kSize * 30u, "覆盖率 >= 30%（茶壶铺满正交视口）");
        check(exactTint * 100u >= kSize * kSize * 30u, "颜色与 push constant tint 一致");

        vkDestroyFence(gpu.device, fence, nullptr);
        destroyBuffer(gpu.device, readback);
        for (uint32_t attachmentIndex = 0u; attachmentIndex < 5u; ++attachmentIndex)
        {
            vkDestroyImageView(gpu.device, gBufferViews[attachmentIndex], nullptr);
            vkDestroyImage(gpu.device, gBufferImages[attachmentIndex], nullptr);
            vkFreeMemory(gpu.device, gBufferMemory[attachmentIndex], nullptr);
        }
        vkDestroyImageView(gpu.device, depthView, nullptr);
        vkDestroyImage(gpu.device, depthImage, nullptr);
        vkFreeMemory(gpu.device, depthMemory, nullptr);
        vkFreeCommandBuffers(gpu.device, gpu.pool, 1u, &cmd);
        path3d.shutdown();
        gpu.destroy();
        path3d.shutdown();
        gpu.destroy();

        char summary[200];
        std::snprintf(summary, sizeof(summary), "[meshlet-render] selfTest: %u checks, %u failures\n", checks, failures);
        report += summary;
        report += (failures == 0u) ? "[meshlet-render] PASS\n" : "[meshlet-render] FAIL\n";
        return failures == 0u;
    }
} // namespace tiny::meshletrender
