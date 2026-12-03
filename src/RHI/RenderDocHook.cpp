#include "RenderDocHook.h"
#include <cstdlib>
#include <iostream>
#include <string>

#ifdef TINY_ENABLE_RENDERDOC
#  include "renderdoc_app.h"
#  include <windows.h>

namespace
{
    RENDERDOC_API_1_6_0* g_renderDocApi = nullptr;
}
#endif

void RenderDocHook::init(bool enabled, int frame)
{
    captureFrame = frame;

#ifndef TINY_ENABLE_RENDERDOC
    enabled = false;
    (void)frame;
#endif

    if (!enabled)
        return;

#ifdef TINY_ENABLE_RENDERDOC
    HMODULE module = GetModuleHandleA("renderdoc.dll");
    if (module == nullptr)
        module = LoadLibraryA("renderdoc.dll");
    if (module == nullptr)
    {
        std::cout << "[Diag] RenderDoc not injected; --capture-frame is a no-op\n";
        return;
    }

    auto getApi = reinterpret_cast<pRENDERDOC_GetAPI>(GetProcAddress(module, "RENDERDOC_GetAPI"));
    if (getApi == nullptr)
        return;

    if (getApi(eRENDERDOC_API_Version_1_6_0, reinterpret_cast<void**>(&g_renderDocApi)) != 1 ||
        g_renderDocApi == nullptr)
    {
        std::cout << "[Diag] RENDERDOC_GetAPI failed\n";
        return;
    }

    // 决策 144：不设路径模板时 TriggerCapture() 不知道往哪写 —— 上次 renderdoccmd 抓帧
    // 退出码 0 却一个 .rdc 都没有，就是这个原因。模板由环境变量 TINY_RENDERCAP_DIR 覆盖，
    // 缺省落在 <cwd>\build-ninja\captures\capture（RenderDoc 自己会加 _frameNNN 后缀）。
    std::string captureDir;
    if (const char* fromEnv = std::getenv("TINY_RENDERCAP_DIR"); fromEnv != nullptr && *fromEnv != '\0')
    {
        captureDir = fromEnv;
    }
    else
    {
        char currentDir[MAX_PATH] = {};
        if (GetCurrentDirectoryA(MAX_PATH, currentDir) > 0)
            captureDir = std::string(currentDir) + "\\build-ninja\\captures";
    }
    if (!captureDir.empty())
    {
        CreateDirectoryA(captureDir.c_str(), nullptr);
        const std::string templatePath = captureDir + "\\capture";
        g_renderDocApi->SetCaptureFilePathTemplate(templatePath.c_str());
        std::cout << "[Diag] RenderDoc capture template: " << templatePath << "\n";
    }

    active = true;
    std::cout << "[Diag] RenderDoc hook active; will capture frame " << captureFrame << "\n";
#endif
}

void RenderDocHook::destroy()
{
#ifdef TINY_ENABLE_RENDERDOC
    g_renderDocApi = nullptr;
#endif
    active = false;
}

void RenderDocHook::triggerCapture()
{
#ifdef TINY_ENABLE_RENDERDOC
    if (active && g_renderDocApi != nullptr)
        g_renderDocApi->TriggerCapture();
#endif
}