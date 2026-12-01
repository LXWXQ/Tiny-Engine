#include "Render/VisibilityBuffer.h"

// P6-5 接缝桩（S-M6，2026-12-01）：接口与编码已冻结，实现由 W-1 补。
// 这里所有 GPU 入口都返回 false / 空句柄，selfTest 打印 stub 行并返回 true，
// 好让 --visibility-buffer-selftest 在接缝阶段就能跑通并给出可读输出。
namespace tiny::visbuf
{
    bool resolvePixels(const uint32_t* pixels, uint32_t pixelCount, const VisibilityMaterialTable& materials,
                       VisibilityStats& stats, std::string& error)
    {
        (void)pixels;
        (void)pixelCount;
        (void)materials;
        (void)stats;
        error = "visibility buffer: stub (P6-5 pending)";
        return false;
    }

    struct VisibilityBuffer::Impl
    {
        VkDevice device = VK_NULL_HANDLE;
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VisibilityBufferDesc desc{};
    };

    VisibilityBuffer::VisibilityBuffer() = default;
    VisibilityBuffer::~VisibilityBuffer() { shutdown(); }

    bool VisibilityBuffer::init(VkDevice device, VkPhysicalDevice physicalDevice, const VisibilityBufferDesc& desc)
    {
        (void)device;
        (void)physicalDevice;
        (void)desc;
        return false;
    }

    void VisibilityBuffer::shutdown()
    {
        if (impl_) { impl_.reset(); }
    }

    bool VisibilityBuffer::ready() const { return impl_ != nullptr && impl_->image != VK_NULL_HANDLE; }
    VkImage VisibilityBuffer::image() const { return impl_ ? impl_->image : VK_NULL_HANDLE; }
    VkImageView VisibilityBuffer::view() const { return impl_ ? impl_->view : VK_NULL_HANDLE; }
    VkFormat VisibilityBuffer::format() const { return VK_FORMAT_R32_UINT; }
    VisibilityBufferDesc VisibilityBuffer::desc() const { return impl_ ? impl_->desc : VisibilityBufferDesc{}; }

    bool VisibilityBuffer::readback(VkDevice device, VkCommandPool commandPool, VkQueue queue, uint32_t* pixels,
                                    const VisibilityMaterialTable& materials, VisibilityStats& stats,
                                    std::string& error)
    {
        (void)device;
        (void)commandPool;
        (void)queue;
        (void)pixels;
        (void)materials;
        (void)stats;
        error = "visibility buffer: stub (P6-5 pending)";
        return false;
    }

    bool VisibilityBuffer::selfTest(std::string& report)
    {
        report = "visibility buffer: stub (P6-5 pending)";
        return true;
    }
}