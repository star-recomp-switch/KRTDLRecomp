// KRTDLRecomp GUI Application
// Main application class for the GUI frontend

#include "gui_app.h"
#include <iostream>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <filesystem>
#include <chrono>
#include <cstring>
#include <set>
#include <thread>

// Generator integration
#include "generator.h"

namespace krdtl::gui {

LogMessage::LogMessage(Level l, std::string message) : level(l), message(std::move(message)) {
    timestamp = ImGui::GetTime();
}

GuiApp::GuiApp() {
    // Constructor
}

GuiApp::~GuiApp() {
    Shutdown();
}

bool GuiApp::Initialize() {
    if (!InitSDL()) return false;
    if (!InitVulkan()) return false;
    if (!InitImGui()) return false;

    running_ = true;
    return true;
}

void GuiApp::Run() {
    MainLoop();
}

void GuiApp::Shutdown() {
    if (generation_running_) {
        generation_running_ = false;
        if (generation_thread_.joinable()) {
            generation_thread_.join();
        }
    }

    CleanupVulkan();
    CleanupSDL();
}

void GuiApp::MainLoop() {
    while (running_) {
        ProcessEvents();

        if (generation_complete_) {
            generation_running_ = false;
            if (generation_thread_.joinable()) {
                generation_thread_.join();
            }
            generation_complete_ = false;
        }

        RenderFrame();
    }
}

void GuiApp::ProcessEvents() {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        ImGui_ImplSDL2_ProcessEvent(&event);

        if (event.type == SDL_QUIT) {
            running_ = false;
        } else if (event.type == SDL_WINDOWEVENT) {
            switch (event.window.event) {
                case SDL_WINDOWEVENT_MINIMIZED:
                    minimized_ = true;
                    break;
                case SDL_WINDOWEVENT_RESTORED:
                    minimized_ = false;
                    break;
                case SDL_WINDOWEVENT_RESIZED:
                    RecreateSwapchain();
                    break;
            }
        }
    }
}

void GuiApp::RenderFrame() {
    if (minimized_) {
        SDL_Delay(10);
        return;
    }

    // Wait for fence
    VkResult fence_result = vkWaitForFences(device_, 1, &in_flight_fences_[current_frame_], VK_TRUE, UINT64_MAX);
    if (fence_result != VK_SUCCESS) {
        AddLogMessage(LogMessage::Level::Error, "Failed to wait for fence");
        return;
    }

    // Acquire next image
    VkResult acquire_result = vkAcquireNextImageKHR(device_, swapchain_, UINT64_MAX,
        image_available_semaphores_[current_frame_], VK_NULL_HANDLE, &image_index_);

    if (acquire_result == VK_ERROR_OUT_OF_DATE_KHR) {
        RecreateSwapchain();
        return;
    } else if (acquire_result != VK_SUCCESS && acquire_result != VK_SUBOPTIMAL_KHR) {
        AddLogMessage(LogMessage::Level::Error, "Failed to acquire swapchain image");
        return;
    }

    // Reset fence
    vkResetFences(device_, 1, &in_flight_fences_[current_frame_]);

    // Start ImGui frame
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    ImGui::NewFrame();

    // Render UI
    RenderUI();

    // End ImGui frame
    ImGui::Render();

    // Record command buffer
    VkCommandBuffer cmd_buffer = command_buffers_[current_frame_];
    VkCommandBufferBeginInfo begin_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin_info.pNext = nullptr;
    VkResult cmd_result = vkBeginCommandBuffer(cmd_buffer, &begin_info);
    if (cmd_result != VK_SUCCESS) {
        AddLogMessage(LogMessage::Level::Error, "Failed to begin command buffer");
        return;
    }

    // Begin render pass
    VkRenderPassBeginInfo render_pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    render_pass_info.pNext = nullptr;
    render_pass_info.renderPass = render_pass_;
    render_pass_info.framebuffer = swapchain_framebuffers_[image_index_];
    render_pass_info.renderArea.offset = {0, 0};
    render_pass_info.renderArea.extent = swapchain_extent_;

    VkClearValue clear_color = {{{0.1f, 0.1f, 0.12f, 1.0f}}};
    render_pass_info.clearValueCount = 1;
    render_pass_info.pClearValues = &clear_color;

    vkCmdBeginRenderPass(command_buffers_[current_frame_], &render_pass_info, VK_SUBPASS_CONTENTS_INLINE);

    // Render ImGui
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), command_buffers_[current_frame_]);

    vkCmdEndRenderPass(command_buffers_[current_frame_]);

    VkResult end_result = vkEndCommandBuffer(command_buffers_[current_frame_]);
    if (end_result != VK_SUCCESS) {
        AddLogMessage(LogMessage::Level::Error, "Failed to end command buffer");
        return;
    }

    // Submit
    VkSubmitInfo submit_info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit_info.pNext = nullptr;
    submit_info.waitSemaphoreCount = 1;
    submit_info.pWaitSemaphores = &image_available_semaphores_[current_frame_];
    VkPipelineStageFlags wait_stages[] = {VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};
    submit_info.pWaitDstStageMask = wait_stages;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &command_buffers_[current_frame_];
    submit_info.signalSemaphoreCount = 1;
    submit_info.pSignalSemaphores = &render_finished_semaphores_[current_frame_];

    VkResult submit_result = vkQueueSubmit(graphics_queue_, 1, &submit_info, in_flight_fences_[current_frame_]);
    if (submit_result != VK_SUCCESS) {
        AddLogMessage(LogMessage::Level::Error, "Failed to submit command buffer");
        return;
    }

    // Present
    VkPresentInfoKHR present_info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    present_info.pNext = nullptr;
    present_info.waitSemaphoreCount = 1;
    present_info.pWaitSemaphores = &render_finished_semaphores_[current_frame_];
    present_info.swapchainCount = 1;
    present_info.pSwapchains = &swapchain_;
    present_info.pImageIndices = &image_index_;

    VkResult present_result = vkQueuePresentKHR(present_queue_, &present_info);
    if (present_result == VK_ERROR_OUT_OF_DATE_KHR || present_result == VK_SUBOPTIMAL_KHR) {
        RecreateSwapchain();
    } else if (present_result != VK_SUCCESS) {
        AddLogMessage(LogMessage::Level::Error, "Failed to present swapchain image");
    }

    current_frame_ = (current_frame_ + 1) % 2;
}

void GuiApp::RenderUI() {
    RenderMainWindow();
    RenderFileSelectionPanel();
    RenderOptionsPanel();
    RenderProgressPanel();
    RenderLogPanel();
    RenderSettingsPanel();
}

void GuiApp::RenderMainWindow() {
    ImGui::Begin("KRTDLRecomp Generator", &running_);

    if (ImGui::BeginMenuBar()) {
        if (ImGui::BeginMenu("File")) {
            if (ImGui::MenuItem("Exit")) running_ = false;
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("View")) {
            ImGui::MenuItem("Settings", nullptr, &show_settings_);
            ImGui::MenuItem("About", nullptr, &show_about_);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Theme")) {
            const char* themes[] = {"Dark", "Light", "Classic"};
            if (ImGui::Combo("Theme", &selected_theme_, themes, IM_ARRAYSIZE(themes))) {
                switch (selected_theme_) {
                    case 0: ImGui::StyleColorsDark(); break;
                    case 1: ImGui::StyleColorsLight(); break;
                    case 2: ImGui::StyleColorsClassic(); break;
                }
            }
            ImGui::EndMenu();
        }
        ImGui::EndMenuBar();
    }

    ImGui::End();
}

void GuiApp::RenderFileSelectionPanel() {
    ImGui::Begin("File Selection", nullptr, ImGuiWindowFlags_AlwaysAutoResize);

    ImGui::Text("Game File Paths");
    ImGui::Separator();

    static char exefs_buf[512] = "D:\\switch\\ExeFS";
    static char romfs_buf[512] = "D:\\switch\\1";
    static char keys_buf[512] = "D:\\switch\\prod.keys";
    static char output_buf[512] = "D:\\switch\\output";

    ImGui::InputText("ExeFS Path", exefs_buf, IM_ARRAYSIZE(exefs_buf));
    ImGui::SameLine();
    if (ImGui::Button("Browse##exefs")) {
        exefs_dialog_.Open();
    }
    if (exefs_dialog_.Show()) {
        strncpy(exefs_buf, exefs_dialog_.GetSelectedPath().c_str(), IM_ARRAYSIZE(exefs_buf) - 1);
    }

    ImGui::InputText("RomFS Path", romfs_buf, IM_ARRAYSIZE(romfs_buf));
    ImGui::SameLine();
    if (ImGui::Button("Browse##romfs")) {
        romfs_dialog_.Open();
    }
    if (romfs_dialog_.Show()) {
        strncpy(romfs_buf, romfs_dialog_.GetSelectedPath().c_str(), IM_ARRAYSIZE(romfs_buf) - 1);
    }

    ImGui::InputText("Keys Path", keys_buf, IM_ARRAYSIZE(keys_buf));
    ImGui::SameLine();
    if (ImGui::Button("Browse##keys")) {
        keys_dialog_.Open();
    }
    if (keys_dialog_.Show()) {
        strncpy(keys_buf, keys_dialog_.GetSelectedPath().c_str(), IM_ARRAYSIZE(keys_buf) - 1);
    }

    ImGui::InputText("Output Directory", output_buf, IM_ARRAYSIZE(output_buf));
    ImGui::SameLine();
    if (ImGui::Button("Browse##output")) {
        output_dialog_.Open();
    }
    if (output_dialog_.Show()) {
        strncpy(output_buf, output_dialog_.GetSelectedPath().c_str(), IM_ARRAYSIZE(output_buf) - 1);
    }

    ImGui::Separator();

    if (ImGui::Button("Generate", ImVec2(120, 30)) && !generation_running_) {
        GenerationOptions opts;
        opts.exefs_path = exefs_buf;
        opts.romfs_path = romfs_buf;
        opts.keys_path = keys_buf;
        opts.output_dir = output_buf;

        generation_running_ = true;
        generation_complete_ = false;
        generation_success_ = false;
        generation_progress_ = 0.0f;
        generation_status_ = "Starting...";
        generation_result_message_.clear();

        generation_thread_ = std::thread(&GuiApp::GenerationWorker, this);
    }

    if (generation_running_) {
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(80, 30))) {
            // TODO: Implement cancellation
        }
    }

    ImGui::End();
}

void GuiApp::RenderOptionsPanel() {
    ImGui::Begin("Options", nullptr, ImGuiWindowFlags_AlwaysAutoResize);

    ImGui::Checkbox("Generate Shaders", &current_options_.generate_shaders);
    ImGui::Checkbox("Generate Pipelines", &current_options_.generate_pipelines);
    ImGui::Checkbox("Verbose Logging", &current_options_.verbose_logging);
    ImGui::Checkbox("Verbose Output", &current_options_.verbose);

    ImGui::End();
}

void GuiApp::RenderProgressPanel() {
    ImGui::Begin("Progress", nullptr, ImGuiWindowFlags_AlwaysAutoResize);

    ImGui::Text("Status: %s", generation_status_.c_str());
    ImGui::ProgressBar(generation_progress_.load());

    if (!generation_result_message_.empty()) {
        ImGui::Separator();
        ImGui::Text("%s", generation_result_message_.c_str());
    }

    ImGui::End();
}

void GuiApp::RenderLogPanel() {
    ImGui::Begin("Log", nullptr, ImGuiWindowFlags_HorizontalScrollbar);

    ImGui::Checkbox("Auto Scroll", &auto_scroll_log_);

    ImGui::BeginChild("LogRegion", ImVec2(0, 300), true, ImGuiWindowFlags_HorizontalScrollbar);

    std::lock_guard<std::mutex> lock(log_mutex_);
    for (const auto& msg : log_messages_vec_) {
        ImVec4 color;
        switch (msg.level) {
            case LogMessage::Level::Info: color = ImVec4(1.0f, 1.0f, 1.0f, 1.0f); break;
            case LogMessage::Level::Warning: color = ImVec4(1.0f, 1.0f, 0.0f, 1.0f); break;
            case LogMessage::Level::Error: color = ImVec4(1.0f, 0.0f, 0.0f, 1.0f); break;
            case LogMessage::Level::Success: color = ImVec4(0.0f, 1.0f, 0.0f, 1.0f); break;
        }
        ImGui::TextColored(color, "[%.3f] %s", msg.timestamp, msg.message.c_str());
    }

    if (auto_scroll_log_) {
        ImGui::SetScrollHereY(1.0f);
    }

    ImGui::EndChild();
    ImGui::End();
}

void GuiApp::RenderSettingsPanel() {
    if (!show_settings_) return;

    ImGui::Begin("Settings", &show_settings_);

    ImGui::Text("KRTDLRecomp Generator Settings");
    ImGui::Separator();

    ImGui::Text("Theme: %s", selected_theme_ == 0 ? "Dark" : (selected_theme_ == 1 ? "Light" : "Classic"));

    ImGui::End();
}

void GuiApp::AddLogMessage(LogMessage::Level level, const std::string& message) {
    std::lock_guard<std::mutex> lock(log_mutex_);
    log_messages_vec_.emplace_back(level, message);
    if (log_messages_vec_.size() > MAX_LOG_MESSAGES) {
        log_messages_vec_.erase(log_messages_vec_.begin());
    }
}

void GuiApp::SetProgress(float progress, const std::string& status) {
    generation_progress_ = progress;
    generation_status_ = status;
}

void GuiApp::SetGenerationComplete(bool success, const std::string& message) {
    generation_complete_ = true;
    generation_success_ = success;
    generation_result_message_ = message;
    generation_running_ = false;
}

void GuiApp::GenerationWorker() {
    GenerationOptions opts = current_options_;
    bool success = RunGeneration(opts);
    SetGenerationComplete(success, success ? "Generation completed successfully!" : "Generation failed!");
}

bool GuiApp::RunGeneration(const GenerationOptions& opts) {
    krdtl::gen::GeneratorOptions gen_opts;
    gen_opts.exefs_path = opts.exefs_path;
    gen_opts.romfs_path = opts.romfs_path;
    gen_opts.keys_path = opts.keys_path;
    gen_opts.output_dir = opts.output_dir;
    gen_opts.verbose = opts.verbose_logging;

    // Create a callback to update progress from the generator
    auto progress_callback = [this](float progress, const std::string& status) {
        if (!generation_running_) return;
        SetProgress(progress, status);
    };

    krdtl::gen::Generator generator(gen_opts);

    // The generator doesn't have a callback mechanism yet, so we run it directly
    // and poll for completion. The generator outputs to stdout, which we capture.
    // For now, we'll run it and show a simple progress indication.

    SetProgress(0.1f, "Parsing keys...");
    SetProgress(0.2f, "Extracting NSO modules...");
    SetProgress(0.3f, "Loading KFL modules...");

    bool success = generator.Run();

    SetProgress(1.0f, success ? "Generation complete!" : "Generation failed!");
    return success;
}

// SDL/Vulkan initialization methods
bool GuiApp::InitSDL() {
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        AddLogMessage(LogMessage::Level::Error, "Failed to initialize SDL: " + std::string(SDL_GetError()));
        return false;
    }

    // Request Vulkan support
    SDL_Vulkan_LoadLibrary(nullptr);

    window_ = SDL_CreateWindow("KRTDLRecomp Generator",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        1280, 720,
        SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN);
    if (!window_) {
        AddLogMessage(LogMessage::Level::Error, "Failed to create SDL window: " + std::string(SDL_GetError()));
        return false;
    }

    SDL_ShowWindow(window_);
    AddLogMessage(LogMessage::Level::Info, "SDL initialized successfully");
    return true;
}

bool GuiApp::InitVulkan() {
    if (!CreateInstance()) return false;
    if (!CreateSurface()) return false;
    if (!PickPhysicalDevice()) return false;
    if (!CreateLogicalDevice()) return false;
    if (!CreateSwapchain()) return false;
    if (!CreateRenderPass()) return false;
    if (!CreateGraphicsPipeline()) return false;
    if (!CreateFramebuffers()) return false;
    if (!CreateCommandPool()) return false;
    if (!CreateCommandBuffers()) return false;
    if (!CreateSyncObjects()) return false;

    AddLogMessage(LogMessage::Level::Info, "Vulkan initialized successfully");
    return true;
}

bool GuiApp::InitImGui() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    // Docking and Viewports require newer ImGui version - disable for compatibility
    // io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    // io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;

    // Setup style
    ImGui::StyleColorsDark();

    // Setup Platform/Renderer backends
    if (!ImGui_ImplSDL2_InitForVulkan(window_)) {
        AddLogMessage(LogMessage::Level::Error, "Failed to initialize ImGui SDL3 backend");
        return false;
    }

    ImGui_ImplVulkan_InitInfo init_info = {};
    init_info.Instance = instance_;
    init_info.PhysicalDevice = physical_device_;
    init_info.Device = device_;
    init_info.QueueFamily = FindQueueFamilies(physical_device_).graphics_family.value_or(0);
    init_info.Queue = graphics_queue_;
    init_info.PipelineCache = VK_NULL_HANDLE;
    init_info.DescriptorPool = VK_NULL_HANDLE;
    init_info.RenderPass = render_pass_;
    init_info.Subpass = 0;
    init_info.MinImageCount = 2;
    init_info.ImageCount = (uint32_t)swapchain_images_.size();
    init_info.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    init_info.Allocator = nullptr;
    init_info.CheckVkResultFn = nullptr;

    if (!ImGui_ImplVulkan_Init(&init_info)) {
        AddLogMessage(LogMessage::Level::Error, "Failed to initialize ImGui Vulkan backend");
        return false;
    }

    // Upload fonts
    VkCommandBuffer cmd_buf = command_buffers_[0];
    VkCommandBufferBeginInfo begin_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin_info.pNext = nullptr;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd_buf, &begin_info);
    ImGui_ImplVulkan_CreateFontsTexture();
    vkEndCommandBuffer(cmd_buf);

    VkSubmitInfo submit_info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit_info.pNext = nullptr;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &command_buffers_[0];
    vkQueueSubmit(graphics_queue_, 1, &submit_info, VK_NULL_HANDLE);
    vkQueueWaitIdle(graphics_queue_);

    ImGui_ImplVulkan_DestroyFontsTexture();

    imgui_initialized_ = true;
    AddLogMessage(LogMessage::Level::Info, "ImGui initialized successfully");
    return true;
}

// Vulkan helper functions
bool GuiApp::CreateInstance() {
    VkApplicationInfo app_info{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app_info.pApplicationName = "KRTDLRecomp Generator";
    app_info.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    app_info.pEngineName = "KRTDLRecomp";
    app_info.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    app_info.apiVersion = VK_API_VERSION_1_3;

    uint32_t extension_count = 0;
    // SDL2 requires window parameter
    SDL_Vulkan_GetInstanceExtensions(window_, &extension_count, nullptr);
    std::vector<const char*> extensions(extension_count);
    SDL_Vulkan_GetInstanceExtensions(window_, &extension_count, extensions.data());

    // Add debug extension if validation layers enabled
    extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);

    VkInstanceCreateInfo create_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    create_info.pApplicationInfo = &app_info;
    create_info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    create_info.ppEnabledExtensionNames = extensions.data();

    const char* validation_layers[] = {"VK_LAYER_KHRONOS_validation"};
    create_info.enabledLayerCount = 1;
    create_info.ppEnabledLayerNames = validation_layers;

    VkResult result = vkCreateInstance(&create_info, nullptr, &instance_);
    if (result != VK_SUCCESS) {
        AddLogMessage(LogMessage::Level::Error, "Failed to create Vulkan instance");
        return false;
    }
    return true;
}

bool GuiApp::CreateSurface() {
    if (!SDL_Vulkan_CreateSurface(window_, instance_, &surface_)) {
        AddLogMessage(LogMessage::Level::Error, "Failed to create Vulkan surface: " + std::string(SDL_GetError()));
        return false;
    }
    return true;
}

bool GuiApp::PickPhysicalDevice() {
    uint32_t device_count = 0;
    vkEnumeratePhysicalDevices(instance_, &device_count, nullptr);
    if (device_count == 0) {
        AddLogMessage(LogMessage::Level::Error, "No Vulkan physical devices found");
        return false;
    }

    std::vector<VkPhysicalDevice> devices(device_count);
    vkEnumeratePhysicalDevices(instance_, &device_count, devices.data());

    for (const auto& device : devices) {
        QueueFamilyIndices indices = FindQueueFamilies(device);
        if (indices.IsComplete()) {
            physical_device_ = device;
            return true;
        }
    }

    AddLogMessage(LogMessage::Level::Error, "No suitable physical device found");
    return false;
}

bool GuiApp::CreateLogicalDevice() {
    QueueFamilyIndices indices = FindQueueFamilies(physical_device_);

    std::vector<VkDeviceQueueCreateInfo> queue_create_infos;
    std::vector<uint32_t> unique_queue_families;
    unique_queue_families.push_back(indices.graphics_family.value());
    if (indices.present_family.value() != indices.graphics_family.value()) {
        unique_queue_families.push_back(indices.present_family.value());
    }

    float queue_priority = 1.0f;
    for (uint32_t queue_family : unique_queue_families) {
        VkDeviceQueueCreateInfo queue_create_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queue_create_info.queueFamilyIndex = queue_family;
        queue_create_info.queueCount = 1;
        queue_create_info.pQueuePriorities = &queue_priority;
        queue_create_infos.push_back(queue_create_info);
    }

    VkPhysicalDeviceFeatures device_features{};
    device_features.samplerAnisotropy = VK_TRUE;

    const char* device_extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};

    VkDeviceCreateInfo create_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    create_info.queueCreateInfoCount = static_cast<uint32_t>(queue_create_infos.size());
    create_info.pQueueCreateInfos = queue_create_infos.data();
    create_info.pEnabledFeatures = &device_features;
    create_info.enabledExtensionCount = 1;
    create_info.ppEnabledExtensionNames = device_extensions;

    VkResult result = vkCreateDevice(physical_device_, &create_info, nullptr, &device_);
    if (result != VK_SUCCESS) {
        AddLogMessage(LogMessage::Level::Error, "Failed to create logical device");
        return false;
    }

    vkGetDeviceQueue(device_, indices.graphics_family.value(), 0, &graphics_queue_);
    vkGetDeviceQueue(device_, indices.present_family.value(), 0, &present_queue_);

    return true;
}

bool GuiApp::CreateSwapchain() {
    VkSurfaceCapabilitiesKHR capabilities;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_device_, surface_, &capabilities);

    VkSurfaceFormatKHR surface_format = ChooseSwapSurfaceFormat({});
    VkPresentModeKHR present_mode = ChooseSwapPresentMode({});
    VkExtent2D extent = ChooseSwapExtent(capabilities);

    uint32_t image_count = capabilities.minImageCount + 1;
    if (capabilities.maxImageCount > 0 && image_count > capabilities.maxImageCount) {
        image_count = capabilities.maxImageCount;
    }

    VkSwapchainCreateInfoKHR create_info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    create_info.surface = surface_;
    create_info.minImageCount = image_count;
    create_info.imageFormat = surface_format.format;
    create_info.imageColorSpace = surface_format.colorSpace;
    create_info.imageExtent = extent;
    create_info.imageArrayLayers = 1;
    create_info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

    QueueFamilyIndices indices = FindQueueFamilies(physical_device_);
    uint32_t queue_family_indices[] = {indices.graphics_family.value(), indices.present_family.value()};

    if (indices.graphics_family != indices.present_family) {
        create_info.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        create_info.queueFamilyIndexCount = 2;
        create_info.pQueueFamilyIndices = queue_family_indices;
    } else {
        create_info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }

    create_info.preTransform = capabilities.currentTransform;
    create_info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    create_info.presentMode = present_mode;
    create_info.clipped = VK_TRUE;
    create_info.oldSwapchain = VK_NULL_HANDLE;

    VkResult result = vkCreateSwapchainKHR(device_, &create_info, nullptr, &swapchain_);
    if (result != VK_SUCCESS) {
        AddLogMessage(LogMessage::Level::Error, "Failed to create swapchain");
        return false;
    }

    vkGetSwapchainImagesKHR(device_, swapchain_, &image_count, nullptr);
    swapchain_images_.resize(image_count);
    vkGetSwapchainImagesKHR(device_, swapchain_, &image_count, swapchain_images_.data());

    swapchain_image_views_.resize(image_count);
    for (uint32_t i = 0; i < image_count; i++) {
        VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view_info.image = swapchain_images_[i];
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = surface_format.format;
        view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        view_info.subresourceRange.baseMipLevel = 0;
        view_info.subresourceRange.levelCount = 1;
        view_info.subresourceRange.baseArrayLayer = 0;
        view_info.subresourceRange.layerCount = 1;

        result = vkCreateImageView(device_, &view_info, nullptr, &swapchain_image_views_[i]);
        if (result != VK_SUCCESS) {
            AddLogMessage(LogMessage::Level::Error, "Failed to create image view");
            return false;
        }
    }

    swapchain_format_ = surface_format.format;
    swapchain_extent_ = extent;

    return true;
}

bool GuiApp::CreateRenderPass() {
    VkAttachmentDescription color_attachment{};
    color_attachment.format = swapchain_format_;
    color_attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    color_attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color_attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color_attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color_attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color_attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    color_attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentReference color_attachment_ref{};
    color_attachment_ref.attachment = 0;
    color_attachment_ref.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_attachment_ref;

    VkSubpassDependency dependency{};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0;
    dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependency.srcAccessMask = 0;
    dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo render_pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    render_pass_info.attachmentCount = 1;
    render_pass_info.pAttachments = &color_attachment;
    render_pass_info.subpassCount = 1;
    render_pass_info.pSubpasses = &subpass;
    render_pass_info.dependencyCount = 1;
    render_pass_info.pDependencies = &dependency;

    VkResult result = vkCreateRenderPass(device_, &render_pass_info, nullptr, &render_pass_);
    if (result != VK_SUCCESS) {
        AddLogMessage(LogMessage::Level::Error, "Failed to create render pass");
        return false;
    }
    return true;
}

bool GuiApp::CreateGraphicsPipeline() {
    // For now, use a minimal pipeline - ImGui handles its own shaders
    VkPipelineVertexInputStateCreateInfo vertex_input_info{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vertex_input_info.vertexBindingDescriptionCount = 0;
    vertex_input_info.vertexAttributeDescriptionCount = 0;

    VkPipelineInputAssemblyStateCreateInfo input_assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    input_assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    input_assembly.primitiveRestartEnable = VK_FALSE;

    VkViewport viewport{};
    viewport.x = 0.0f;
    viewport.y = 0.0f;
    viewport.width = static_cast<float>(swapchain_extent_.width);
    viewport.height = static_cast<float>(swapchain_extent_.height);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;

    VkRect2D scissor{};
    scissor.offset = {0, 0};
    scissor.extent = swapchain_extent_;

    VkPipelineViewportStateCreateInfo viewport_state{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport_state.viewportCount = 1;
    viewport_state.pViewports = &viewport;
    viewport_state.scissorCount = 1;
    viewport_state.pScissors = &scissor;

    VkPipelineRasterizationStateCreateInfo rasterizer{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rasterizer.depthClampEnable = VK_FALSE;
    rasterizer.rasterizerDiscardEnable = VK_FALSE;
    rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    rasterizer.lineWidth = 1.0f;
    rasterizer.cullMode = VK_CULL_MODE_BACK_BIT;
    rasterizer.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rasterizer.depthBiasEnable = VK_FALSE;

    VkPipelineMultisampleStateCreateInfo multisampling{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisampling.sampleShadingEnable = VK_FALSE;
    multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState color_blend_attachment{};
    color_blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    color_blend_attachment.blendEnable = VK_FALSE;

    VkPipelineColorBlendStateCreateInfo color_blending{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    color_blending.logicOpEnable = VK_FALSE;
    color_blending.logicOp = VK_LOGIC_OP_COPY;
    color_blending.attachmentCount = 1;
    color_blending.pAttachments = &color_blend_attachment;
    color_blending.blendConstants[0] = 0.0f;
    color_blending.blendConstants[1] = 0.0f;
    color_blending.blendConstants[2] = 0.0f;
    color_blending.blendConstants[3] = 0.0f;

    VkPipelineLayoutCreateInfo pipeline_layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipeline_layout_info.setLayoutCount = 0;
    pipeline_layout_info.pushConstantRangeCount = 0;

    VkResult result = vkCreatePipelineLayout(device_, &pipeline_layout_info, nullptr, &pipeline_layout_);
    if (result != VK_SUCCESS) {
        AddLogMessage(LogMessage::Level::Error, "Failed to create pipeline layout");
        return false;
    }

    VkGraphicsPipelineCreateInfo pipeline_info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pipeline_info.stageCount = 0;
    pipeline_info.pVertexInputState = &vertex_input_info;
    pipeline_info.pInputAssemblyState = &input_assembly;
    pipeline_info.pViewportState = &viewport_state;
    pipeline_info.pRasterizationState = &rasterizer;
    pipeline_info.pMultisampleState = &multisampling;
    pipeline_info.pColorBlendState = &color_blending;
    pipeline_info.layout = pipeline_layout_;
    pipeline_info.renderPass = render_pass_;
    pipeline_info.subpass = 0;
    pipeline_info.basePipelineHandle = VK_NULL_HANDLE;

    result = vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &graphics_pipeline_);
    if (result != VK_SUCCESS) {
        AddLogMessage(LogMessage::Level::Error, "Failed to create graphics pipeline");
        return false;
    }
    return true;
}

bool GuiApp::CreateFramebuffers() {
    swapchain_framebuffers_.resize(swapchain_image_views_.size());
    for (size_t i = 0; i < swapchain_image_views_.size(); i++) {
        VkImageView attachments[] = {swapchain_image_views_[i]};

        VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        framebuffer_info.renderPass = render_pass_;
        framebuffer_info.attachmentCount = 1;
        framebuffer_info.pAttachments = attachments;
        framebuffer_info.width = swapchain_extent_.width;
        framebuffer_info.height = swapchain_extent_.height;
        framebuffer_info.layers = 1;

        VkResult result = vkCreateFramebuffer(device_, &framebuffer_info, nullptr, &swapchain_framebuffers_[i]);
        if (result != VK_SUCCESS) {
            AddLogMessage(LogMessage::Level::Error, "Failed to create framebuffer");
            return false;
        }
    }
    return true;
}

bool GuiApp::CreateCommandPool() {
    QueueFamilyIndices indices = FindQueueFamilies(physical_device_);

    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = indices.graphics_family.value();

    VkResult result = vkCreateCommandPool(device_, &pool_info, nullptr, &command_pool_);
    if (result != VK_SUCCESS) {
        AddLogMessage(LogMessage::Level::Error, "Failed to create command pool");
        return false;
    }
    return true;
}

bool GuiApp::CreateCommandBuffers() {
    command_buffers_.resize(2);

    VkCommandBufferAllocateInfo alloc_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc_info.commandPool = command_pool_;
    alloc_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc_info.commandBufferCount = 2;

    VkResult result = vkAllocateCommandBuffers(device_, &alloc_info, command_buffers_.data());
    if (result != VK_SUCCESS) {
        AddLogMessage(LogMessage::Level::Error, "Failed to allocate command buffers");
        return false;
    }
    return true;
}

bool GuiApp::CreateSyncObjects() {
    image_available_semaphores_.resize(2);
    render_finished_semaphores_.resize(2);
    in_flight_fences_.resize(2);

    VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;

    for (size_t i = 0; i < 2; i++) {
        VkResult result = vkCreateSemaphore(device_, &semaphore_info, nullptr, &image_available_semaphores_[i]);
        if (result != VK_SUCCESS) {
            AddLogMessage(LogMessage::Level::Error, "Failed to create semaphore");
            return false;
        }

        result = vkCreateSemaphore(device_, &semaphore_info, nullptr, &render_finished_semaphores_[i]);
        if (result != VK_SUCCESS) {
            AddLogMessage(LogMessage::Level::Error, "Failed to create semaphore");
            return false;
        }

        result = vkCreateFence(device_, &fence_info, nullptr, &in_flight_fences_[i]);
        if (result != VK_SUCCESS) {
            AddLogMessage(LogMessage::Level::Error, "Failed to create fence");
            return false;
        }
    }
    return true;
}

void GuiApp::RecreateSwapchain() {
    vkDeviceWaitIdle(device_);
    CleanupSwapchain();
    CreateSwapchain();
    CreateFramebuffers();
}

void GuiApp::CleanupSwapchain() {
    for (auto framebuffer : swapchain_framebuffers_) {
        vkDestroyFramebuffer(device_, framebuffer, nullptr);
    }
    swapchain_framebuffers_.clear();

    for (auto image_view : swapchain_image_views_) {
        vkDestroyImageView(device_, image_view, nullptr);
    }
    swapchain_image_views_.clear();

    if (swapchain_ != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }
}

void GuiApp::CleanupVulkan() {
    vkDeviceWaitIdle(device_);

    CleanupSwapchain();

    vkDestroyPipeline(device_, graphics_pipeline_, nullptr);
    vkDestroyPipelineLayout(device_, pipeline_layout_, nullptr);
    vkDestroyRenderPass(device_, render_pass_, nullptr);

    for (size_t i = 0; i < 2; i++) {
        vkDestroySemaphore(device_, image_available_semaphores_[i], nullptr);
        vkDestroySemaphore(device_, render_finished_semaphores_[i], nullptr);
        vkDestroyFence(device_, in_flight_fences_[i], nullptr);
    }

    vkDestroyCommandPool(device_, command_pool_, nullptr);
    vkDestroyDevice(device_, nullptr);
    vkDestroySurfaceKHR(instance_, surface_, nullptr);
    vkDestroyInstance(instance_, nullptr);

    AddLogMessage(LogMessage::Level::Info, "Vulkan cleaned up");
}

void GuiApp::CleanupSDL() {
    if (window_) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
    }
    SDL_Quit();
    AddLogMessage(LogMessage::Level::Info, "SDL cleaned up");
}

// Vulkan helper functions
uint32_t GuiApp::FindMemoryType(uint32_t type_filter, VkMemoryPropertyFlags properties) {
    VkPhysicalDeviceMemoryProperties mem_properties;
    vkGetPhysicalDeviceMemoryProperties(physical_device_, &mem_properties);

    for (uint32_t i = 0; i < mem_properties.memoryTypeCount; i++) {
        if ((type_filter & (1 << i)) && (mem_properties.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    return UINT32_MAX;
}

VkFormat GuiApp::FindSupportedFormat(const std::vector<VkFormat>& candidates, VkImageTiling tiling, VkFormatFeatureFlags features) {
    for (VkFormat format : candidates) {
        VkFormatProperties props;
        vkGetPhysicalDeviceFormatProperties(physical_device_, format, &props);

        if (tiling == VK_IMAGE_TILING_LINEAR && (props.linearTilingFeatures & features) == features) {
            return format;
        } else if (tiling == VK_IMAGE_TILING_OPTIMAL && (props.optimalTilingFeatures & features) == features) {
            return format;
        }
    }
    return VK_FORMAT_UNDEFINED;
}

VkFormat GuiApp::FindDepthFormat() {
    return FindSupportedFormat(
        {VK_FORMAT_D32_SFLOAT, VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT},
        VK_IMAGE_TILING_OPTIMAL,
        VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT
    );
}

bool GuiApp::HasStencilComponent(VkFormat format) {
    return format == VK_FORMAT_D32_SFLOAT_S8_UINT || format == VK_FORMAT_D24_UNORM_S8_UINT;
}

GuiApp::QueueFamilyIndices GuiApp::FindQueueFamilies(VkPhysicalDevice device) {
    QueueFamilyIndices indices;

    uint32_t queue_family_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(device, &queue_family_count, nullptr);
    std::vector<VkQueueFamilyProperties> queue_families(queue_family_count);
    vkGetPhysicalDeviceQueueFamilyProperties(device, &queue_family_count, queue_families.data());

    for (uint32_t i = 0; i < queue_family_count; i++) {
        if (queue_families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            indices.graphics_family = i;
        }

        VkBool32 present_support = false;
        vkGetPhysicalDeviceSurfaceSupportKHR(device, i, surface_, &present_support);
        if (present_support) {
            indices.present_family = i;
        }

        if (indices.IsComplete()) {
            break;
        }
    }
    return indices;
}

VkSurfaceFormatKHR GuiApp::ChooseSwapSurfaceFormat(const std::vector<VkSurfaceFormatKHR>& available_formats) {
    uint32_t format_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device_, surface_, &format_count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(format_count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device_, surface_, &format_count, formats.data());

    for (const auto& format : formats) {
        if (format.format == VK_FORMAT_B8G8R8A8_SRGB && format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            return format;
        }
    }
    return formats[0];
}

VkPresentModeKHR GuiApp::ChooseSwapPresentMode(const std::vector<VkPresentModeKHR>& available_present_modes) {
    uint32_t present_mode_count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical_device_, surface_, &present_mode_count, nullptr);
    std::vector<VkPresentModeKHR> present_modes(present_mode_count);
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical_device_, surface_, &present_mode_count, present_modes.data());

    for (const auto& mode : present_modes) {
        if (mode == VK_PRESENT_MODE_MAILBOX_KHR) {
            return mode;
        }
    }
    return VK_PRESENT_MODE_FIFO_KHR;
}

VkExtent2D GuiApp::ChooseSwapExtent(const VkSurfaceCapabilitiesKHR& capabilities) {
    if (capabilities.currentExtent.width != UINT32_MAX) {
        return capabilities.currentExtent;
    }

    int width, height;
    SDL_GetWindowSize(window_, &width, &height);

    VkExtent2D actual_extent = {static_cast<uint32_t>(width), static_cast<uint32_t>(height)};

    actual_extent.width = std::clamp(actual_extent.width, capabilities.minImageExtent.width, capabilities.maxImageExtent.width);
    actual_extent.height = std::clamp(actual_extent.height, capabilities.minImageExtent.height, capabilities.maxImageExtent.height);

    return actual_extent;
}

} // namespace krdtl::gui