// GUI Progress Panel Implementation
// Progress tracking with detailed status

#include "gui_app.h"
#include <imgui.h>
#include <sstream>
#include <iomanip>

namespace krdtl::gui {

struct ProgressPanel {
    struct Task {
        std::string name;
        float progress = 0.0f;  // 0.0 to 1.0
        std::string status;
        bool completed = false;
        bool failed = false;
    };

    std::vector<Task> tasks;
    float overall_progress = 0.0f;
    std::string overall_status;

    void AddTask(const std::string& name);
    void UpdateTask(size_t index, float progress, const std::string& status);
    void SetTaskFailed(size_t index, const std::string& error);
    void UpdateOverallProgress();
    void Draw(const char* title);
};

void ProgressPanel::AddTask(const std::string& name) {
    tasks.push_back({name, 0.0f, "Pending", false, false});
}

void ProgressPanel::UpdateTask(size_t index, float progress, const std::string& status) {
    if (index < tasks.size()) {
        tasks[index].progress = progress;
        tasks[index].status = status;
        if (progress >= 1.0f) tasks[index].completed = true;
    }
}

void ProgressPanel::SetTaskFailed(size_t index, const std::string& error) {
    if (index < tasks.size()) {
        tasks[index].failed = true;
        tasks[index].status = "Failed: " + error;
    }
}

void ProgressPanel::UpdateOverallProgress() {
    if (tasks.empty()) {
        overall_progress = 0.0f;
        return;
    }
    float total = 0.0f;
    for (const auto& task : tasks) {
        total += task.progress;
    }
    overall_progress = total / tasks.size();
}

void ProgressPanel::Draw(const char* title) {
    ImGui::Begin(title);

    // Overall progress
    ImGui::Text("Overall Progress: %.1f%%", overall_progress * 100.0f);
    ImGui::ProgressBar(overall_progress, ImVec2(-1.0f, 0.0f));
    ImGui::Separator();

    // Task list
    for (size_t i = 0; i < tasks.size(); ++i) {
        const auto& task = tasks[i];
        ImGui::PushID(static_cast<int>(i));

        ImGui::Text("%s", task.name.c_str());
        ImGui::SameLine();

        ImVec4 color = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
        if (task.failed) color = ImVec4(1.0f, 0.4f, 0.4f, 1.0f);
        else if (task.completed) color = ImVec4(0.4f, 1.0f, 0.4f, 1.0f);
        else if (task.progress > 0.0f) color = ImVec4(0.4f, 0.8f, 1.0f, 1.0f);

        ImGui::ProgressBar(task.progress, ImVec2(-1.0f, 0.0f), task.status.c_str());
        ImGui::PopID();
    }

    ImGui::End();
}

} // namespace krdtl::gui