// P6-3 装配自检：无窗口渲染一帧并读回，退出码就是判据。
#include "Render/MeshletRenderPath.h"
#include "Render/MeshletRenderPathInternal.h"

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
        const char* path = (assetPath != nullptr && assetPath[0] != '\0') ? assetPath : "build/meshlet/teapot.idx";
        if (!loadMeshletAsset(path, asset, error))
        {
            report += std::string("[meshlet-render] asset: FAIL (") + error + ")\n";
            report += "[meshlet-render] FAIL\n";
            return false;
        }
        report += std::string("[meshlet-render] asset: ") + path + " clusters=" + std::to_string(asset.clusters.size()) +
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

        constexpr uint32_t kSize = 256u;
        const VkFormat colorFormat = VK_FORMAT_R8G8B8A8_UNORM;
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

        VkImage colorImage = VK_NULL_HANDLE;
        VkDeviceMemory colorMemory = VK_NULL_HANDLE;
        VkImage depthImage = VK_NULL_HANDLE;
        VkDeviceMemory depthMemory = VK_NULL_HANDLE;
        const bool images = createImage(colorFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                        colorImage, colorMemory) &&
                            createImage(depthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, depthImage, depthMemory);
        check(images, "离屏颜色/深度目标 (256x256)");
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
        VkImageView colorView = createView(colorImage, colorFormat, VK_IMAGE_ASPECT_COLOR_BIT);
        VkImageView depthView = createView(depthImage, depthFormat, VK_IMAGE_ASPECT_DEPTH_BIT);
        check(colorView != VK_NULL_HANDLE && depthView != VK_NULL_HANDLE, "image view");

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

        VkImageMemoryBarrier toColor{};
        toColor.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toColor.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toColor.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        toColor.image = colorImage;
        toColor.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toColor.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toColor.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u};
        toColor.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        VkImageMemoryBarrier toDepth = toColor;
        toDepth.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        toDepth.image = depthImage;
        toDepth.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0u, 1u, 0u, 1u};
        toDepth.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        const VkImageMemoryBarrier initial[2] = {toColor, toDepth};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                             VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, 0u, 0u, nullptr, 0u, nullptr, 2u, initial);

        VkRenderingAttachmentInfo colorAttachment{};
        colorAttachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        colorAttachment.imageView = colorView;
        colorAttachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        colorAttachment.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
        VkRenderingAttachmentInfo depthAttachment = colorAttachment;
        depthAttachment.imageView = depthView;
        depthAttachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depthAttachment.clearValue.depthStencil = {1.0f, 0u};

        VkRenderingInfo rendering{};
        rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
        rendering.renderArea = {{0u, 0u}, {kSize, kSize}};
        rendering.layerCount = 1u;
        rendering.colorAttachmentCount = 1u;
        rendering.pColorAttachments = &colorAttachment;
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

        VkImageMemoryBarrier toTransfer = toColor;
        toTransfer.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        toTransfer.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0u,
                             0u, nullptr, 0u, nullptr, 1u, &toTransfer);

        Buffer readback;
        const bool readbackReady = createHostBuffer(gpu.device, gpu.physical, static_cast<VkDeviceSize>(kSize) * kSize * 4u,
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
        vkCmdCopyImageToBuffer(cmd, colorImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1u, &region);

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

        uint32_t covered = 0u;
        uint32_t exactTint = 0u;
        if (submitted)
        {
            const uint8_t* pixels = static_cast<const uint8_t*>(readback.mapped);
            const uint8_t expected[3] = {static_cast<uint8_t>(tint[0] * 255.0f + 0.5f),
                                         static_cast<uint8_t>(tint[1] * 255.0f + 0.5f),
                                         static_cast<uint8_t>(tint[2] * 255.0f + 0.5f)};
            for (uint32_t i = 0u; i < kSize * kSize; ++i)
            {
                const uint8_t* px = pixels + i * 4u;
                if (px[0] != 0u || px[1] != 0u || px[2] != 0u)
                {
                    ++covered;
                }
                if (std::abs(static_cast<int>(px[0]) - expected[0]) <= 1 &&
                    std::abs(static_cast<int>(px[1]) - expected[1]) <= 1 &&
                    std::abs(static_cast<int>(px[2]) - expected[2]) <= 1)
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
        vkDestroyImageView(gpu.device, colorView, nullptr);
        vkDestroyImageView(gpu.device, depthView, nullptr);
        vkDestroyImage(gpu.device, colorImage, nullptr);
        vkDestroyImage(gpu.device, depthImage, nullptr);
        vkFreeMemory(gpu.device, colorMemory, nullptr);
        vkFreeMemory(gpu.device, depthMemory, nullptr);
        vkFreeCommandBuffers(gpu.device, gpu.pool, 1u, &cmd);
        path3d.shutdown();
        gpu.destroy();

        char summary[200];
        std::snprintf(summary, sizeof(summary), "[meshlet-render] selfTest: %u checks, %u failures\n", checks, failures);
        report += summary;
        report += (failures == 0u) ? "[meshlet-render] PASS\n" : "[meshlet-render] FAIL\n";
        return failures == 0u;
    }
} // namespace tiny::meshletrender
