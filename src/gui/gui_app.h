#pragma once

// KRTDLRecomp GUI Application
// Main application class for the GUI frontend

#include <SDL2/SDL.h>
#include <SDL2/SDL_vulkan.h>
#include <vulkan/vulkan.h>
#include <imgui.h>
#include <imgui_impl_sdl2.h>
#include <imgui_impl_vulkan.h>
#include <memory>
#include <string>
#include <vector>
#include <functional>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <queue>
#include <atomic>
#include <optional>
#include <chrono>
#include <sys/stat.h>
#include <dirent.h>

namespace krdtl::gui {

class LogMessage {
public:
    enum class Level { Info, Warning, Error, Success };
    Level level;
    std::string message;
    double timestamp;

    LogMessage() = default;
    LogMessage(Level l, std::string message);
};

struct GenerationOptions {
    std::string exefs_path;
    std::string romfs_path;
    std::string keys_path;
    std::string output_dir;
    bool verbose = false;
    bool generate_shaders = true;
    bool generate_pipelines = true;
    bool verbose_logging = false;
};

class GuiApp {
public:
    GuiApp();
    ~GuiApp();

    bool Initialize();
    void Run();
    void Shutdown();

    // Thread-safe logging from worker threads
    void AddLogMessage(LogMessage::Level level, const std::string& message);
    void SetProgress(float progress, const std::string& status = "");
    void SetGenerationComplete(bool success, const std::string& message = "");

private:
    // SDL/Vulkan initialization
    bool InitSDL();
    bool InitVulkan();
    bool InitImGui();
    void CleanupVulkan();
    void CleanupSDL();

    // Main loop
    void MainLoop();
    void ProcessEvents();
    void RenderFrame();
    void RenderUI();

    // UI Panels
    void RenderMainWindow();
    void RenderFileSelectionPanel();
    void RenderOptionsPanel();
    void RenderProgressPanel();
    void RenderLogPanel();
    void RenderSettingsPanel();

    // Generation worker thread
    void GenerationWorker();
    bool RunGeneration(const GenerationOptions& opts);

    // SDL/Vulkan resources
    SDL_Window* window_ = nullptr;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_device_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue graphics_queue_ = VK_NULL_HANDLE;
    VkQueue present_queue_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    std::vector<VkImage> swapchain_images_;
    std::vector<VkImageView> swapchain_image_views_;
    VkFormat swapchain_format_ = VK_FORMAT_B8G8R8A8_SRGB;
    VkExtent2D swapchain_extent_;
    std::vector<VkFramebuffer> swapchain_framebuffers_;
    VkRenderPass render_pass_ = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout_ = VK_NULL_HANDLE;
    VkPipeline graphics_pipeline_ = VK_NULL_HANDLE;
    VkCommandPool command_pool_ = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> command_buffers_;
    std::vector<VkSemaphore> image_available_semaphores_;
    std::vector<VkSemaphore> render_finished_semaphores_;
    std::vector<VkFence> in_flight_fences_;
    uint32_t current_frame_ = 0;
    uint32_t image_index_ = 0;

    // ImGui
    bool imgui_initialized_ = false;

    // Application state
    bool running_ = false;
    bool minimized_ = false;
    GenerationOptions current_options_;
    std::thread generation_thread_;
    std::atomic<bool> generation_running_{false};
    std::atomic<bool> generation_complete_{false};
    std::atomic<bool> generation_success_{false};
    std::string generation_result_message_;
    std::atomic<float> generation_progress_{0.0f};
    std::string generation_status_;

    // Thread-safe logging
    std::mutex log_mutex_;
    std::vector<LogMessage> log_messages_vec_;
    static constexpr size_t MAX_LOG_MESSAGES = 1000;

    public:
    // UI state
    bool show_settings_ = false;
    bool show_about_ = false;
    int selected_theme_ = 0;
    bool auto_scroll_log_ = true;

    // File dialogs (using narrow strings to avoid codecvt issues on MinGW)
    struct FileDialog {
        std::string title;
        bool is_directory = false;
        std::string selected_path;
        bool open = false;
        std::string current_path;

        FileDialog(const std::string& title, bool is_dir = false) : title(title), is_directory(is_dir) {
            char cwd[1024];
            if (_getcwd(cwd, sizeof(cwd))) {
                current_path = cwd;
            } else {
                current_path = ".";
            }
        }

        bool Show() {
            if (!open) return false;

            ImGui::OpenPopup(title.c_str());
            if (ImGui::BeginPopupModal(title.c_str(), &open, ImGuiWindowFlags_AlwaysAutoResize)) {
                static char path_buf[1024];
                strncpy(path_buf, current_path.c_str(), sizeof(path_buf) - 1);
                if (ImGui::InputText("Path", path_buf, IM_ARRAYSIZE(path_buf))) {
                    current_path = path_buf;
                }

                if (ImGui::BeginChild("FileList", ImVec2(500, 300), true)) {
                    // Simple directory listing using dirent (avoids std::filesystem codecvt issues)
                    DIR* dir = opendir(current_path.c_str());
                    if (dir) {
                        // Add ".." entry
                        std::string parent = get_parent_dir(current_path);
                        if (!parent.empty() && parent != current_path) {
                            if (ImGui::Selectable("[D] ..")) {
                                current_path = parent;
                            }
                        }

                        struct dirent* entry;
                        while ((entry = readdir(dir)) != nullptr) {
                            std::string name = entry->d_name;
                            if (name == "." || name == "..") continue;

                            std::string full_path = current_path + "/" + name;
                            bool is_dir = false;
                            struct stat st;
                            if (stat(full_path.c_str(), &st) == 0) {
                                is_dir = S_ISDIR(st.st_mode);
                            }

                            if (is_directory && !is_dir) continue;
                            if (!is_directory && is_dir) continue;

                            std::string display = (is_dir ? "[D] " : "[F] ") + name;

                            if (ImGui::Selectable(display.c_str())) {
                                if (is_dir) {
                                    current_path = full_path;
                                } else {
                                    selected_path = full_path;
                                }
                            }
                        }
                        closedir(dir);
                    } else {
                        ImGui::Text("Error reading directory");
                    }
                    ImGui::EndChild();
                }

                ImGui::Separator();

                if (ImGui::Button("Select", ImVec2(80, 0))) {
                    if (is_directory) {
                        selected_path = current_path;
                    }
                    if (!selected_path.empty()) {
                        open = false;
                        return true;
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel", ImVec2(80, 0))) {
                    open = false;
                    return false;
                }

                ImGui::EndPopup();
            }
            return false;
        }

        static std::string get_parent_dir(const std::string& path) {
            size_t pos = path.find_last_of("/\\");
            if (pos == std::string::npos) return "";
            if (pos == 0) return "/";
            return path.substr(0, pos);
        }

        std::string GetSelectedPath() const { return selected_path; }
        void SetPath(const std::string& path) { current_path = path; }
        void Open() { open = true; selected_path.clear(); }
    };

    FileDialog exefs_dialog_{"Select ExeFS Directory", true};
    FileDialog romfs_dialog_{"Select RomFS Directory", true};
    FileDialog keys_dialog_{"Select Keys File", false};
    FileDialog output_dialog_{"Select Output Directory", true};

    // Vulkan helper functions
    bool CreateInstance();
    bool CreateSurface();
    bool PickPhysicalDevice();
    bool CreateLogicalDevice();
    bool CreateSwapchain();
    bool CreateRenderPass();
    bool CreateGraphicsPipeline();
    bool CreateFramebuffers();
    bool CreateCommandPool();
    bool CreateCommandBuffers();
    bool CreateSyncObjects();
    void RecreateSwapchain();
    void CleanupSwapchain();

    // Vulkan helper functions
    uint32_t FindMemoryType(uint32_t type_filter, VkMemoryPropertyFlags properties);
    VkFormat FindSupportedFormat(const std::vector<VkFormat>& candidates, VkImageTiling tiling, VkFormatFeatureFlags features);
    VkFormat FindDepthFormat();
    bool HasStencilComponent(VkFormat format);

    // Queue family indices
    struct QueueFamilyIndices {
        std::optional<uint32_t> graphics_family;
        std::optional<uint32_t> present_family;
        bool IsComplete() const { return graphics_family.has_value() && present_family.has_value(); }
    };
    QueueFamilyIndices FindQueueFamilies(VkPhysicalDevice device);
    VkSurfaceFormatKHR ChooseSwapSurfaceFormat(const std::vector<VkSurfaceFormatKHR>& available_formats);
    VkPresentModeKHR ChooseSwapPresentMode(const std::vector<VkPresentModeKHR>& available_present_modes);
    VkExtent2D ChooseSwapExtent(const VkSurfaceCapabilitiesKHR& capabilities);
};

} // namespace krdtl::gui