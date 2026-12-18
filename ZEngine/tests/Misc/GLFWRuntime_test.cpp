#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>
#include <ZEngine/Hardwares/AuxiliaryPresenter.h>
#include <ZEngine/Hardwares/AuxiliarySwapchain.h>
#include <ZEngine/Hardwares/SurfaceCompatibility.h>
#include <ZEngine/Windows/Events/MouseEvent.h>
#include <ZEngine/Windows/Events/WindowEvent.h>
#include <ZEngine/Windows/GLFWRuntime.h>
#include <ZEngine/Windows/GameWindow.h>
#include <gtest/gtest.h>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>
#include "AuxiliaryZUITestSupport.h"

using ZEngine::Hardwares::AuxiliarySwapchainResult;

struct TestGameWindow : ZEngine::Windows::GameWindow
{
    using GameWindow::__OnGlfwCursorMoved;
    using GameWindow::__OnGlfwMouseScrollRaised;
    using GameWindow::__OnGlfwWindowClose;
};

struct GLFWWindowEventProbe
{
    TestGameWindow* Window       = nullptr;
    double          DeltaX       = 0.0;
    double          DeltaY       = 0.0;
    double          Scroll       = 0.0;
    int             CloseCount   = 0;
    bool            ProcessClose = false;

    static void     OnEvent(ZEngine::Core::CoreEvent& event, void* context)
    {
        auto& probe = *static_cast<GLFWWindowEventProbe*>(context);
        if (event.GetType() == ZEngine::Windows::Events::MouseButtonMovedEvent::GetStaticType())
        {
            auto& move   = static_cast<ZEngine::Windows::Events::MouseButtonMovedEvent&>(event);
            probe.DeltaX = move.GetXOffset();
            probe.DeltaY = move.GetYOffset();
        }
        else if (event.GetType() == ZEngine::Windows::Events::MouseButtonWheelEvent::GetStaticType())
        {
            probe.Scroll += static_cast<ZEngine::Windows::Events::MouseButtonWheelEvent&>(event).GetOffetY();
        }
        else if (event.GetType() == ZEngine::Windows::Events::WindowClosedEvent::GetStaticType())
        {
            ++probe.CloseCount;
            if (probe.ProcessClose)
            {
                probe.Window->OnEvent(event);
            }
        }
    }
};

struct GLFWTwoSurfaceTestState
{
    TestGameWindow                         First            = {};
    TestGameWindow                         Second           = {};
    VkInstance                             Instance         = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT               DebugMessenger   = VK_NULL_HANDLE;
    PFN_vkDestroyDebugUtilsMessengerEXT    DestroyMessenger = nullptr;
    VkSurfaceKHR                           FirstSurface     = VK_NULL_HANDLE;
    VkSurfaceKHR                           SecondSurface    = VK_NULL_HANDLE;
    VkDevice                               Device           = VK_NULL_HANDLE;
    ZEngine::Hardwares::AuxiliarySwapchain FirstSwapchain   = {};
    ZEngine::Hardwares::AuxiliarySwapchain SecondSwapchain  = {};

    ~GLFWTwoSurfaceTestState()
    {
        FirstSwapchain.ResetAfterPresentationComplete();
        SecondSwapchain.ResetAfterPresentationComplete();
        if (Device)
        {
            vkDestroyDevice(Device, nullptr);
        }
        if (FirstSurface)
        {
            vkDestroySurfaceKHR(Instance, FirstSurface, nullptr);
        }
        if (SecondSurface)
        {
            vkDestroySurfaceKHR(Instance, SecondSurface, nullptr);
        }
        First.Deinitialize();
        Second.Deinitialize();
        if (DebugMessenger && DestroyMessenger)
        {
            DestroyMessenger(Instance, DebugMessenger, nullptr);
        }
        if (Instance)
        {
            vkDestroyInstance(Instance, nullptr);
        }
    }
};

VKAPI_ATTR VkBool32 VKAPI_CALL ReportAuxiliaryValidation(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void*)
{
    if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0)
    {
        ADD_FAILURE() << (data && data->pMessage ? data->pMessage : "Vulkan validation error");
    }
    return VK_FALSE;
}

struct GLFWGpuClearTestState
{
    VkDevice      Device          = VK_NULL_HANDLE;
    VkCommandPool Pool            = VK_NULL_HANDLE;
    VkRenderPass  RenderPass      = VK_NULL_HANDLE;
    VkFramebuffer Framebuffers[2] = {};
    VkSemaphore   Acquired[2]     = {};
    VkFence       Fences[2]       = {};

    ~GLFWGpuClearTestState()
    {
        if (!Device)
        {
            return;
        }
        // Test-only cleanup also covers an assertion after a partial submit.
        vkDeviceWaitIdle(Device);
        for (uint32_t index = 0; index < 2; ++index)
        {
            if (Framebuffers[index])
            {
                vkDestroyFramebuffer(Device, Framebuffers[index], nullptr);
            }
            if (Acquired[index])
            {
                vkDestroySemaphore(Device, Acquired[index], nullptr);
            }
            if (Fences[index])
            {
                vkDestroyFence(Device, Fences[index], nullptr);
            }
        }
        if (Pool)
        {
            vkDestroyCommandPool(Device, Pool, nullptr);
        }
        if (RenderPass)
        {
            vkDestroyRenderPass(Device, RenderPass, nullptr);
        }
    }
};

struct GLFWPresenterTestState
{
    ZEngine::Hardwares::AuxiliaryPresenter Presenters[2] = {};
    ZEngine::Hardwares::AuxiliaryFrame     Frames[2]     = {};
    bool                                   Acquired[2]   = {};

    ~GLFWPresenterTestState()
    {
        for (uint32_t index = 0; index < 2; ++index)
        {
            if (Acquired[index])
            {
                EXPECT_EQ(Presenters[index].Cancel(Frames[index]), VK_SUCCESS);
            }
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            VkResult   result   = VK_NOT_READY;
            while (result == VK_NOT_READY && std::chrono::steady_clock::now() < deadline)
            {
                result = Presenters[index].TryShutdown();
                if (result == VK_NOT_READY)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
            EXPECT_EQ(result, VK_SUCCESS);
        }
    }
};

void ClearTwoSwapchainImages(GLFWTwoSurfaceTestState& surfaces, uint32_t graphics_family, VkFormat format, bool present)
{
    GLFWGpuClearTestState  gpu          = {};
    GLFWPresenterTestState presentation = {};
    gpu.Device                          = surfaces.Device;
    VkCommandPoolCreateInfo pool_info   = {};
    pool_info.sType                     = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.queueFamilyIndex          = graphics_family;
    ASSERT_EQ(vkCreateCommandPool(gpu.Device, &pool_info, nullptr, &gpu.Pool), VK_SUCCESS);
    VkAttachmentDescription attachment      = {};
    attachment.format                       = format;
    attachment.samples                      = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp                       = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp                      = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp                = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp               = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout                = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout                  = present ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    const VkAttachmentReference reference   = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription        subpass     = {};
    subpass.pipelineBindPoint               = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount            = 1;
    subpass.pColorAttachments               = &reference;
    VkRenderPassCreateInfo render_pass_info = {};
    render_pass_info.sType                  = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    render_pass_info.attachmentCount        = 1;
    render_pass_info.pAttachments           = &attachment;
    render_pass_info.subpassCount           = 1;
    render_pass_info.pSubpasses             = &subpass;
    ASSERT_EQ(vkCreateRenderPass(gpu.Device, &render_pass_info, nullptr, &gpu.RenderPass), VK_SUCCESS);
    VkCommandBufferAllocateInfo allocate = {};
    allocate.sType                       = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocate.commandPool                 = gpu.Pool;
    allocate.level                       = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount          = 2;
    VkCommandBuffer commands[2]          = {};
    ASSERT_EQ(vkAllocateCommandBuffers(gpu.Device, &allocate, commands), VK_SUCCESS);
    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(gpu.Device, graphics_family, 0, &queue);
    ASSERT_NE(queue, VK_NULL_HANDLE);
    ZEngine::Hardwares::AuxiliarySwapchain* swapchains[] = {&surfaces.FirstSwapchain, &surfaces.SecondSwapchain};
    for (uint32_t index = 0; index < 2; ++index)
    {
        if (present)
        {
            ASSERT_EQ(presentation.Presenters[index].Initialize(gpu.Device, queue, swapchains[index], true), VK_SUCCESS);
        }
        else
        {
            VkSemaphoreCreateInfo semaphore_info = {};
            semaphore_info.sType                 = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            ASSERT_EQ(vkCreateSemaphore(gpu.Device, &semaphore_info, nullptr, &gpu.Acquired[index]), VK_SUCCESS);
            VkFenceCreateInfo fence_info = {};
            fence_info.sType             = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            ASSERT_EQ(vkCreateFence(gpu.Device, &fence_info, nullptr, &gpu.Fences[index]), VK_SUCCESS);
        }
        uint32_t   image_index = 0;
        VkResult   acquired    = VK_NOT_READY;
        const auto deadline    = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        while ((acquired == VK_NOT_READY || acquired == VK_TIMEOUT) && std::chrono::steady_clock::now() < deadline)
        {
            if (present)
            {
                acquired = presentation.Presenters[index].TryAcquire(&presentation.Frames[index]);
            }
            else
            {
                acquired = swapchains[index]->TryAcquire(gpu.Acquired[index], &image_index);
            }
            if (acquired == VK_NOT_READY || acquired == VK_TIMEOUT)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        ASSERT_TRUE(acquired == VK_SUCCESS || acquired == VK_SUBOPTIMAL_KHR);
        if (present)
        {
            presentation.Acquired[index] = true;
            image_index                  = presentation.Frames[index].ImageIndex;
        }
        const VkImageView view = swapchains[index]->ImageView(image_index);
        ASSERT_NE(view, VK_NULL_HANDLE);
        const VkExtent2D        extent           = swapchains[index]->Extent();
        VkFramebufferCreateInfo framebuffer_info = {};
        framebuffer_info.sType                   = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        framebuffer_info.renderPass              = gpu.RenderPass;
        framebuffer_info.attachmentCount         = 1;
        framebuffer_info.pAttachments            = &view;
        framebuffer_info.width                   = extent.width;
        framebuffer_info.height                  = extent.height;
        framebuffer_info.layers                  = 1;
        ASSERT_EQ(vkCreateFramebuffer(gpu.Device, &framebuffer_info, nullptr, &gpu.Framebuffers[index]), VK_SUCCESS);
        VkCommandBufferBeginInfo begin = {};
        begin.sType                    = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags                    = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        ASSERT_EQ(vkBeginCommandBuffer(commands[index], &begin), VK_SUCCESS);
        VkClearValue clear                 = {};
        clear.color.float32[index]         = 1.f;
        clear.color.float32[3]             = 1.f;
        VkRenderPassBeginInfo render_begin = {};
        render_begin.sType                 = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        render_begin.renderPass            = gpu.RenderPass;
        render_begin.framebuffer           = gpu.Framebuffers[index];
        render_begin.renderArea.extent     = extent;
        render_begin.clearValueCount       = 1;
        render_begin.pClearValues          = &clear;
        vkCmdBeginRenderPass(commands[index], &render_begin, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdEndRenderPass(commands[index]);
        ASSERT_EQ(vkEndCommandBuffer(commands[index]), VK_SUCCESS);
        if (present)
        {
            bool           accepted      = false;
            const VkResult result        = presentation.Presenters[index].SubmitAndPresent(presentation.Frames[index], commands[index], &accepted);
            presentation.Acquired[index] = !accepted;
            ASSERT_TRUE(result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR);
            ASSERT_TRUE(accepted);
        }
        else
        {
            const VkPipelineStageFlags stage  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            VkSubmitInfo               submit = {};
            submit.sType                      = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submit.waitSemaphoreCount         = 1;
            submit.pWaitSemaphores            = &gpu.Acquired[index];
            submit.pWaitDstStageMask          = &stage;
            submit.commandBufferCount         = 1;
            submit.pCommandBuffers            = &commands[index];
            ASSERT_EQ(vkQueueSubmit(queue, 1, &submit, gpu.Fences[index]), VK_SUCCESS);
        }
    }
    if (!present)
    {
        ASSERT_EQ(vkWaitForFences(gpu.Device, 2, gpu.Fences, VK_TRUE, 2'000'000'000), VK_SUCCESS);
        return;
    }
    if (std::getenv("ZENGINE_AUXILIARY_VISUAL_TEST"))
    {
        const auto visual_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (std::chrono::steady_clock::now() < visual_deadline)
        {
            glfwPollEvents();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    for (uint32_t index = 0; index < 2; ++index)
    {
        VkResult   retired  = VK_NOT_READY;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (retired == VK_NOT_READY && std::chrono::steady_clock::now() < deadline)
        {
            retired = presentation.Presenters[index].PollFrame(presentation.Frames[index]);
            if (retired == VK_NOT_READY)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        ASSERT_EQ(retired, VK_SUCCESS);
        const auto previous         = presentation.Frames[index];
        VkResult   reacquired       = VK_NOT_READY;
        const auto acquire_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (reacquired == VK_NOT_READY && std::chrono::steady_clock::now() < acquire_deadline)
        {
            reacquired = presentation.Presenters[index].TryAcquire(&presentation.Frames[index]);
            if (reacquired == VK_NOT_READY)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        ASSERT_TRUE(reacquired == VK_SUCCESS || reacquired == VK_SUBOPTIMAL_KHR);
        presentation.Acquired[index] = true;
        EXPECT_EQ(presentation.Presenters[index].TryShutdown(), VK_NOT_READY);
        EXPECT_EQ(presentation.Presenters[index].Cancel(previous), VK_ERROR_INITIALIZATION_FAILED);
        ASSERT_EQ(presentation.Presenters[index].Cancel(presentation.Frames[index]), VK_SUCCESS);
        presentation.Acquired[index] = false;
        EXPECT_EQ(presentation.Presenters[index].Cancel(presentation.Frames[index]), VK_ERROR_INITIALIZATION_FAILED);
        retired                    = VK_NOT_READY;
        const auto cancel_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (retired == VK_NOT_READY && std::chrono::steady_clock::now() < cancel_deadline)
        {
            retired = presentation.Presenters[index].PollFrame(presentation.Frames[index]);
            if (retired == VK_NOT_READY)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        ASSERT_EQ(retired, VK_SUCCESS);
    }
}

TEST(GLFWRuntimeTest, ClosingOneWindowKeepsTheOtherAlive)
{
    if (!std::getenv("ZENGINE_NATIVE_WINDOW_TEST"))
    {
        GTEST_SKIP() << "Requires an interactive desktop";
    }
    ZEngine::Windows::GLFWRuntime first  = {};
    ZEngine::Windows::GLFWRuntime second = {};
    ASSERT_TRUE(first.Acquire());
    ASSERT_TRUE(second.Acquire());
    glfwDefaultWindowHints();
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    GLFWwindow* primary = glfwCreateWindow(128, 96, "primary", nullptr, nullptr);
    ASSERT_NE(primary, nullptr);
    GLFWwindow* auxiliary = glfwCreateWindow(96, 64, "auxiliary", nullptr, nullptr);
    ASSERT_NE(auxiliary, nullptr);
    glfwDestroyWindow(primary);
    first.Release();
    int width  = 0;
    int height = 0;
    glfwGetWindowSize(auxiliary, &width, &height);
    EXPECT_EQ(width, 96);
    EXPECT_EQ(height, 64);
    glfwPollEvents();
    glfwDestroyWindow(auxiliary);
    second.Release();
    EXPECT_TRUE(first.Acquire());
}

TEST(GLFWRuntimeTest, AuxiliaryWindowsKeepIndependentInputAndCloseState)
{
    if (!std::getenv("ZENGINE_NATIVE_WINDOW_TEST"))
    {
        GTEST_SKIP() << "Requires an interactive desktop";
    }
    alignas(16) unsigned char             storage[1024] = {};
    ZEngine::Core::Memory::ArenaAllocator arena         = {};
    ASSERT_TRUE(arena.InitializeBorrowed(storage, sizeof(storage), "AuxWindowTest"));
    ZEngine::Windows::WindowConfiguration config = {};
    ASSERT_TRUE(config.Title.try_init(&arena, "Dock test"));
    config.Width           = 128;
    config.Height          = 96;
    TestGameWindow first   = {};
    TestGameWindow second  = {};
    auto           invalid = config;
    invalid.Width          = 0;
    EXPECT_FALSE(first.TryInitializeAuxiliary(invalid));
    EXPECT_FALSE(first.ShowAuxiliary());
    GLFWWindowEventProbe first_probe  = {};
    first_probe.Window                = &first;
    first_probe.ProcessClose          = true;
    GLFWWindowEventProbe second_probe = {};
    second_probe.Window               = &second;
    first.SetCallbackFunction(&GLFWWindowEventProbe::OnEvent, &first_probe);
    second.SetCallbackFunction(&GLFWWindowEventProbe::OnEvent, &second_probe);
    ASSERT_TRUE(first.TryInitializeAuxiliary(config));
    ASSERT_TRUE(second.TryInitializeAuxiliary(config));
    EXPECT_FALSE(first.TryInitializeAuxiliary(config));
    config.Title.m_data[0] = 'X';
    EXPECT_STREQ(first.GetTitle().data(), "Dock test");
    char transient_title[] = "Changed";
    first.SetTitle(transient_title);
    transient_title[0] = 'X';
    EXPECT_STREQ(first.GetTitle().data(), "Changed");
    auto* first_native  = first.GetNativeWindow();
    auto* second_native = second.GetNativeWindow();
    ASSERT_NE(first_native, nullptr);
    ASSERT_NE(second_native, nullptr);
    EXPECT_EQ(glfwGetWindowAttrib(first_native, GLFW_VISIBLE), GLFW_FALSE);
    EXPECT_EQ(glfwGetWindowAttrib(second_native, GLFW_VISIBLE), GLFW_FALSE);
    TestGameWindow::__OnGlfwCursorMoved(first_native, 10.0, 20.0);
    TestGameWindow::__OnGlfwCursorMoved(second_native, 100.0, 200.0);
    TestGameWindow::__OnGlfwCursorMoved(first_native, 11.0, 22.0);
    EXPECT_DOUBLE_EQ(first_probe.DeltaX, 1.0);
    EXPECT_DOUBLE_EQ(first_probe.DeltaY, 2.0);
    EXPECT_DOUBLE_EQ(second_probe.DeltaX, 100.0);
    EXPECT_DOUBLE_EQ(second_probe.DeltaY, 200.0);
    TestGameWindow::__OnGlfwMouseScrollRaised(first_native, 0.0, 2.0);
    EXPECT_DOUBLE_EQ(first_probe.Scroll, 2.0);
    EXPECT_DOUBLE_EQ(second_probe.Scroll, 0.0);
    glfwSetWindowShouldClose(first_native, GLFW_TRUE);
    TestGameWindow::__OnGlfwWindowClose(first_native);
    EXPECT_EQ(first_probe.CloseCount, 1);
    EXPECT_EQ(second_probe.CloseCount, 0);
    EXPECT_EQ(glfwWindowShouldClose(first_native), GLFW_FALSE);
    first.Deinitialize();
    EXPECT_TRUE(second.ShowAuxiliary());
    EXPECT_EQ(glfwGetWindowAttrib(second_native, GLFW_VISIBLE), GLFW_TRUE);
    second.Deinitialize();
    EXPECT_FALSE(second.ShowAuxiliary());
}

TEST(GLFWRuntimeTest, IndependentVulkanSurfacesSurviveTheOtherWindowClosing)
{
    if (!std::getenv("ZENGINE_NATIVE_WINDOW_TEST"))
    {
        GTEST_SKIP() << "Requires an interactive Vulkan desktop";
    }
    alignas(16) unsigned char             storage[1024] = {};
    ZEngine::Core::Memory::ArenaAllocator arena         = {};
    ASSERT_TRUE(arena.InitializeBorrowed(storage, sizeof(storage), "AuxSurfaceTest"));
    ZEngine::Windows::WindowConfiguration config = {};
    ASSERT_TRUE(config.Title.try_init(&arena, "Dock surface test"));
    config.Width                  = 128;
    config.Height                 = 96;
    GLFWTwoSurfaceTestState state = {};
    ASSERT_TRUE(state.First.TryInitializeAuxiliary(config));
    ASSERT_TRUE(state.Second.TryInitializeAuxiliary(config));
    ASSERT_TRUE(glfwVulkanSupported());
    uint32_t     extension_count = 0;
    const char** required        = glfwGetRequiredInstanceExtensions(&extension_count);
    ASSERT_NE(required, nullptr);
    std::vector<cstring> extensions(required, required + extension_count);
    uint32_t             available_instance_count = 0;
    ASSERT_EQ(vkEnumerateInstanceExtensionProperties(nullptr, &available_instance_count, nullptr), VK_SUCCESS);
    std::vector<VkExtensionProperties> available_instance_extensions(available_instance_count);
    ASSERT_EQ(vkEnumerateInstanceExtensionProperties(nullptr, &available_instance_count, available_instance_extensions.data()), VK_SUCCESS);
    bool capabilities2_available       = false;
    bool surface_maintenance_available = false;
    bool debug_utils_available         = false;
    for (const auto& extension : available_instance_extensions)
    {
        capabilities2_available       |= std::strcmp(extension.extensionName, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME) == 0;
        surface_maintenance_available |= std::strcmp(extension.extensionName, VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME) == 0;
        debug_utils_available         |= std::strcmp(extension.extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0;
    }
    if (debug_utils_available)
    {
        bool enabled = false;
        for (cstring extension : extensions)
        {
            enabled |= std::strcmp(extension, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0;
        }
        if (!enabled)
        {
            extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }
    }
    const bool maintenance_instance_enabled = capabilities2_available && surface_maintenance_available;
    if (maintenance_instance_enabled)
    {
        bool capabilities2_enabled       = false;
        bool surface_maintenance_enabled = false;
        for (cstring extension : extensions)
        {
            capabilities2_enabled       |= std::strcmp(extension, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME) == 0;
            surface_maintenance_enabled |= std::strcmp(extension, VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME) == 0;
        }
        if (!capabilities2_enabled)
        {
            extensions.push_back(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
        }
        if (!surface_maintenance_enabled)
        {
            extensions.push_back(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
        }
    }
    VkInstanceCreateFlags flags = 0;
#if defined(__APPLE__)
    extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
    flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
#endif
    VkApplicationInfo application  = {};
    application.sType              = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    application.apiVersion         = VK_API_VERSION_1_3;
    VkInstanceCreateInfo create    = {};
    create.sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    create.flags                   = flags;
    create.pApplicationInfo        = &application;
    create.enabledExtensionCount   = static_cast<uint32_t>(extensions.size());
    create.ppEnabledExtensionNames = extensions.data();
    ASSERT_EQ(vkCreateInstance(&create, nullptr, &state.Instance), VK_SUCCESS);
    if (debug_utils_available)
    {
        const auto create_messenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(state.Instance, "vkCreateDebugUtilsMessengerEXT"));
        state.DestroyMessenger      = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(state.Instance, "vkDestroyDebugUtilsMessengerEXT"));
        ASSERT_NE(create_messenger, nullptr);
        ASSERT_NE(state.DestroyMessenger, nullptr);
        VkDebugUtilsMessengerCreateInfoEXT debug = {};
        debug.sType                              = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        debug.messageSeverity                    = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        debug.messageType                        = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        debug.pfnUserCallback                    = &ReportAuxiliaryValidation;
        ASSERT_EQ(create_messenger(state.Instance, &debug, nullptr, &state.DebugMessenger), VK_SUCCESS);
    }
    ASSERT_TRUE(state.First.CreateSurface(state.Instance, &state.FirstSurface));
    ASSERT_TRUE(state.Second.CreateSurface(state.Instance, &state.SecondSurface));
    ASSERT_NE(state.FirstSurface, state.SecondSurface);
    uint32_t device_count = 0;
    ASSERT_EQ(vkEnumeratePhysicalDevices(state.Instance, &device_count, nullptr), VK_SUCCESS);
    ASSERT_GT(device_count, 0u);
    std::vector<VkPhysicalDevice> devices(device_count);
    ASSERT_EQ(vkEnumeratePhysicalDevices(state.Instance, &device_count, devices.data()), VK_SUCCESS);
    uint32_t queue_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(devices[0], &queue_count, nullptr);
    std::vector<VkQueueFamilyProperties> queues(queue_count);
    vkGetPhysicalDeviceQueueFamilyProperties(devices[0], &queue_count, queues.data());
    uint32_t graphics_family = queue_count;
    for (uint32_t index = 0; index < queue_count; ++index)
    {
        VkBool32 present = VK_FALSE;
        ASSERT_EQ(vkGetPhysicalDeviceSurfaceSupportKHR(devices[0], index, state.FirstSurface, &present), VK_SUCCESS);
        if ((queues[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present)
        {
            graphics_family = index;
            break;
        }
    }
    ASSERT_LT(graphics_family, queue_count);
    uint32_t format_count = 0;
    ASSERT_EQ(vkGetPhysicalDeviceSurfaceFormatsKHR(devices[0], state.FirstSurface, &format_count, nullptr), VK_SUCCESS);
    ASSERT_GT(format_count, 0u);
    std::vector<VkSurfaceFormatKHR> formats(format_count);
    ASSERT_EQ(vkGetPhysicalDeviceSurfaceFormatsKHR(devices[0], state.FirstSurface, &format_count, formats.data()), VK_SUCCESS);
    VkSurfaceFormatKHR required_format = formats[0];
    if (required_format.format == VK_FORMAT_UNDEFINED)
    {
        required_format.format = VK_FORMAT_B8G8R8A8_UNORM;
    }
    ZEngine::Hardwares::SurfaceConfiguration selection = {};
    ASSERT_EQ(ZEngine::Hardwares::QuerySurfaceCompatibility(devices[0], graphics_family, state.FirstSurface, required_format, VK_PRESENT_MODE_FIFO_KHR, &selection), ZEngine::Hardwares::SurfaceCompatibilityResult::Compatible);
    const bool first_readback = (selection.Capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    ASSERT_EQ(ZEngine::Hardwares::QuerySurfaceCompatibility(devices[0], graphics_family, state.SecondSurface, required_format, VK_PRESENT_MODE_FIFO_KHR, &selection), ZEngine::Hardwares::SurfaceCompatibilityResult::Compatible);
    const bool second_readback          = (selection.Capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    const bool rgba8                    = required_format.format == VK_FORMAT_R8G8B8A8_UNORM || required_format.format == VK_FORMAT_R8G8B8A8_SRGB || required_format.format == VK_FORMAT_B8G8R8A8_UNORM || required_format.format == VK_FORMAT_B8G8R8A8_SRGB;
    const bool readback                 = first_readback && second_readback && rgba8;
    uint32_t   extension_property_count = 0;
    ASSERT_EQ(vkEnumerateDeviceExtensionProperties(devices[0], nullptr, &extension_property_count, nullptr), VK_SUCCESS);
    std::vector<VkExtensionProperties> device_extensions(extension_property_count);
    ASSERT_EQ(vkEnumerateDeviceExtensionProperties(devices[0], nullptr, &extension_property_count, device_extensions.data()), VK_SUCCESS);
    std::vector<cstring> enabled_extensions           = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    bool                 maintenance_device_available = false;
    for (const auto& extension : device_extensions)
    {
        if (std::strcmp(extension.extensionName, "VK_KHR_portability_subset") == 0)
        {
            enabled_extensions.push_back("VK_KHR_portability_subset");
        }
        maintenance_device_available |= std::strcmp(extension.extensionName, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME) == 0;
    }
    VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance_features = {};
    maintenance_features.sType                                            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT;
    if (maintenance_instance_enabled && maintenance_device_available)
    {
        VkPhysicalDeviceFeatures2 features = {};
        features.sType                     = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        features.pNext                     = &maintenance_features;
        vkGetPhysicalDeviceFeatures2(devices[0], &features);
    }
    const bool maintenance_enabled = maintenance_features.swapchainMaintenance1 == VK_TRUE;
    if (std::getenv("ZENGINE_REQUIRE_PRESENT_FENCE_TEST"))
    {
        ASSERT_TRUE(maintenance_enabled) << "Presentation-fence test requires VK_EXT_swapchain_maintenance1";
    }
    if (maintenance_enabled)
    {
        enabled_extensions.push_back(VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
    }
    VkPhysicalDeviceVulkan12Features available_vulkan12 = {};
    available_vulkan12.sType                            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    VkPhysicalDeviceProperties device_properties        = {};
    vkGetPhysicalDeviceProperties(devices[0], &device_properties);
    const bool                       has_vulkan13       = VK_API_VERSION_MAJOR(device_properties.apiVersion) > 1 || (VK_API_VERSION_MAJOR(device_properties.apiVersion) == 1 && VK_API_VERSION_MINOR(device_properties.apiVersion) >= 3);
    VkPhysicalDeviceVulkan13Features available_vulkan13 = {};
    available_vulkan13.sType                            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    available_vulkan12.pNext                            = has_vulkan13 ? &available_vulkan13 : nullptr;
    VkPhysicalDeviceFeatures2 descriptor_query          = {};
    descriptor_query.sType                              = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    descriptor_query.pNext                              = &available_vulkan12;
    vkGetPhysicalDeviceFeatures2(devices[0], &descriptor_query);
    const bool zui_descriptors_available = available_vulkan12.runtimeDescriptorArray && available_vulkan12.shaderSampledImageArrayNonUniformIndexing;
    const bool dynamic_rendering         = has_vulkan13 && available_vulkan13.dynamicRendering;
    if (std::getenv("ZENGINE_REQUIRE_AUX_DYNAMIC_TEST"))
    {
        ASSERT_TRUE(dynamic_rendering) << "Auxiliary dynamic rendering test requires Vulkan 1.3 dynamic rendering";
    }
    if (std::getenv("ZENGINE_REQUIRE_AUX_ZUI_TEST"))
    {
        ASSERT_TRUE(maintenance_enabled && zui_descriptors_available && readback) << "Auxiliary ZUI test requires presentation fences, descriptor indexing and readable RGBA swapchains";
    }
    VkPhysicalDeviceVulkan12Features enabled_vulkan12          = {};
    enabled_vulkan12.sType                                     = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    enabled_vulkan12.runtimeDescriptorArray                    = zui_descriptors_available ? VK_TRUE : VK_FALSE;
    enabled_vulkan12.shaderSampledImageArrayNonUniformIndexing = zui_descriptors_available ? VK_TRUE : VK_FALSE;
    VkPhysicalDeviceVulkan13Features enabled_vulkan13          = {};
    enabled_vulkan13.sType                                     = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    enabled_vulkan13.dynamicRendering                          = dynamic_rendering ? VK_TRUE : VK_FALSE;
    enabled_vulkan13.pNext                                     = maintenance_enabled ? &maintenance_features : nullptr;
    enabled_vulkan12.pNext                                     = has_vulkan13 ? static_cast<void*>(&enabled_vulkan13) : maintenance_enabled ? static_cast<void*>(&maintenance_features) : nullptr;
    VkPhysicalDeviceFeatures enabled_features                  = {};
    enabled_features.shaderSampledImageArrayDynamicIndexing    = descriptor_query.features.shaderSampledImageArrayDynamicIndexing;
    const float             priority                           = 1.f;
    VkDeviceQueueCreateInfo queue_info                         = {};
    queue_info.sType                                           = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue_info.queueFamilyIndex                                = graphics_family;
    queue_info.queueCount                                      = 1;
    queue_info.pQueuePriorities                                = &priority;
    VkDeviceCreateInfo device_info                             = {};
    device_info.sType                                          = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_info.pNext                                          = &enabled_vulkan12;
    device_info.pEnabledFeatures                               = &enabled_features;
    device_info.queueCreateInfoCount                           = 1;
    device_info.pQueueCreateInfos                              = &queue_info;
    device_info.enabledExtensionCount                          = static_cast<uint32_t>(enabled_extensions.size());
    device_info.ppEnabledExtensionNames                        = enabled_extensions.data();
    ASSERT_EQ(vkCreateDevice(devices[0], &device_info, nullptr, &state.Device), VK_SUCCESS);
    EXPECT_EQ(state.FirstSwapchain.Create(devices[0], state.Device, graphics_family, state.FirstSurface, required_format, VK_PRESENT_MODE_FIFO_KHR, {0, 0}), AuxiliarySwapchainResult::ZeroExtent);
    EXPECT_EQ(state.FirstSwapchain.Handle(), VK_NULL_HANDLE);
    const VkImageUsageFlags additional_usage = readback ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0;
    ASSERT_EQ(state.FirstSwapchain.Create(devices[0], state.Device, graphics_family, state.FirstSurface, required_format, VK_PRESENT_MODE_FIFO_KHR, {128, 96}, nullptr, additional_usage), AuxiliarySwapchainResult::Success);
    ASSERT_EQ(state.SecondSwapchain.Create(devices[0], state.Device, graphics_family, state.SecondSurface, required_format, VK_PRESENT_MODE_FIFO_KHR, {128, 96}, nullptr, additional_usage), AuxiliarySwapchainResult::Success);
    ASSERT_NE(state.FirstSwapchain.Handle(), state.SecondSwapchain.Handle());
    ASSERT_GT(state.FirstSwapchain.ImageCount(), 0u);
    ASSERT_GT(state.SecondSwapchain.ImageCount(), 0u);
    for (uint32_t index = 0; index < state.SecondSwapchain.ImageCount(); ++index)
    {
        EXPECT_NE(state.SecondSwapchain.Image(index), VK_NULL_HANDLE);
        EXPECT_NE(state.SecondSwapchain.ImageView(index), VK_NULL_HANDLE);
    }
    EXPECT_EQ(state.FirstSwapchain.Create(devices[0], state.Device, graphics_family, state.FirstSurface, required_format, VK_PRESENT_MODE_FIFO_KHR, {128, 96}), AuxiliarySwapchainResult::AlreadyInitialized);
    if (maintenance_enabled)
    {
        ASSERT_TRUE(state.First.ShowAuxiliary());
        ASSERT_TRUE(state.Second.ShowAuxiliary());
#if defined(__APPLE__)
        glfwSetWindowPos(state.First.GetNativeWindow(), 100, 100);
        glfwSetWindowPos(state.Second.GetNativeWindow(), 350, 100);
#endif
        ClearTwoSwapchainImages(state, graphics_family, required_format.format, true);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        if (zui_descriptors_available)
        {
            VkQueue queue = VK_NULL_HANDLE;
            vkGetDeviceQueue(state.Device, graphics_family, 0, &queue);
            ValidateAuxiliaryZUIDraw(state.Instance, devices[0], state.Device, queue, graphics_family, required_format.format, readback, dynamic_rendering, state.FirstSwapchain, state.SecondSwapchain);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
        }
    }
    ClearTwoSwapchainImages(state, graphics_family, required_format.format, false);
    ASSERT_FALSE(::testing::Test::HasFatalFailure());
    // The graphics work completed and these images were never presented.
    state.FirstSwapchain.ResetAfterPresentationComplete();
    VkSurfaceCapabilitiesKHR capabilities = {};
    ASSERT_EQ(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(devices[0], state.FirstSurface, &capabilities), VK_SUCCESS);
    ASSERT_EQ(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(devices[0], state.SecondSurface, &capabilities), VK_SUCCESS);
    vkDestroySurfaceKHR(state.Instance, state.FirstSurface, nullptr);
    state.FirstSurface = VK_NULL_HANDLE;
    state.First.Deinitialize();
    EXPECT_EQ(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(devices[0], state.SecondSurface, &capabilities), VK_SUCCESS);
    EXPECT_EQ(ZEngine::Hardwares::QuerySurfaceCompatibility(devices[0], graphics_family, state.SecondSurface, required_format, VK_PRESENT_MODE_FIFO_KHR, &selection), ZEngine::Hardwares::SurfaceCompatibilityResult::Compatible);
    EXPECT_NE(state.SecondSwapchain.Handle(), VK_NULL_HANDLE);
    EXPECT_TRUE(state.Second.ShowAuxiliary());
}
