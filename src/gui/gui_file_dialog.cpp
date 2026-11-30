// GUI File Dialog Implementation
// Simple file dialog implementation using SDL3

#include "gui_app.h"
#include <imgui.h>
#include <SDL3/SDL.h>
#include <filesystem>

namespace krdtl::gui {

// Simple file dialog implementation using ImGui
// In a full implementation, this would use native file dialogs

struct FileDialog {
    std::string title;
    std::string filter;
    std::string selected_path;
    bool open = false;
    bool is_save = false;
    std::string current_path;

    FileDialog(const std::string& title, bool is_save = false)
        : title(title), is_save(is_save), open(false) {
        current_path = std::filesystem::current_path().string();
    }

    bool Show() {
        if (!open) return false;

        ImGui::OpenPopup(title.c_str());
        if (ImGui::BeginPopupModal(title.c_str(), &open, ImGuiWindowFlags_AlwaysAutoResize)) {
            // Path input
            static char path_buf[1024];
            strncpy(path_buf, current_path.c_str(), sizeof(path_buf) - 1);
            ImGui::InputText("Path", path_buf, IM_ARRAYSIZE(path_buf));
            current_path = path_buf;

            // File list
            if (ImGui::BeginChild("FileList", ImVec2(500, 300), true)) {
                try {
                    for (const auto& entry : std::filesystem::directory_iterator(current_path)) {
                        std::string name = entry.path().filename().string();
                        bool is_dir = entry.is_directory();
                        std::string display = (is_dir ? "[D] " : "") + name;

                        if (ImGui::Selectable(display.c_str())) {
                            if (is_dir) {
                                current_path = entry.path().string();
                            } else {
                                selected_path = entry.path().string();
                            }
                        }
                    }
                } catch (...) {
                    ImGui::Text("Error reading directory");
                }
                ImGui::EndChild();
            }

            ImGui::Separator();

            if (ImGui::Button("Select", ImVec2(80, 0))) {
                if (!is_save || !selected_path.empty()) {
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

    std::string GetSelectedPath() const { return selected_path; }
    void SetPath(const std::string& path) { current_path = path; }
    void Open() { open = true; selected_path.clear(); }

private:
    char path_buf[1024];
};

} // namespace krdtl::gui