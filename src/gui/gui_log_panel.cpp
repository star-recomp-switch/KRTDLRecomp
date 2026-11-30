// GUI Log Panel Implementation
// Advanced logging panel with filtering and search

#include "gui_app.h"
#include <imgui.h>
#include <algorithm>

namespace krdtl::gui {

struct LogPanel {
    enum class Level { Debug, Info, Warning, Error, Critical };

    struct Entry {
        Level level;
        std::string message;
        double timestamp;
        std::string source;

        Entry() = default;
        Entry(Level l, const std::string& src, const std::string& msg, double ts)
            : level(l), source(std::move(src)), message(std::move(msg)), timestamp(ts) {}
    };

    std::vector<Entry> entries;
    bool auto_scroll = true;
    bool show_debug = true;
    bool show_info = true;
    bool show_warning = true;
    bool show_error = true;
    bool show_critical = true;
    std::string filter_text;
    int max_entries = 10000;

    void AddEntry(Level level, const std::string& message, const std::string& source = "") {
        entries.push_back({Level(level), source, message, ImGui::GetTime()});
        if (entries.size() > static_cast<size_t>(max_entries)) {
            entries.erase(entries.begin());
        }
    }

    void Clear() {
        entries.clear();
    }

    void Draw(const char* title) {
        ImGui::Begin("Log", nullptr, ImGuiWindowFlags_HorizontalScrollbar);

        // Toolbar
        if (ImGui::Button("Clear")) Clear();
        ImGui::SameLine();
        ImGui::Checkbox("Auto Scroll", &auto_scroll);
        ImGui::SameLine();
        ImGui::Checkbox("Debug", &show_debug); ImGui::SameLine();
        ImGui::Checkbox("Info", &show_info); ImGui::SameLine();
        ImGui::Checkbox("Warning", &show_warning); ImGui::SameLine();
        ImGui::Checkbox("Error", &show_error); ImGui::SameLine();
        ImGui::Checkbox("Critical", &show_critical);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(150);
        static char filter_buf[256] = "";
        strncpy(filter_buf, filter_text.c_str(), sizeof(filter_buf) - 1);
        if (ImGui::InputText("Filter", filter_buf, IM_ARRAYSIZE(filter_buf))) {
            filter_text = filter_buf;
        }

        ImGui::Separator();

        ImGui::BeginChild("LogRegion", ImVec2(0, -ImGui::GetFrameHeightWithSpacing()), true, ImGuiWindowFlags_HorizontalScrollbar);

        for (const auto& entry : entries) {
            if (!PassesFilter(entry)) continue;

            ImVec4 color = GetLevelColor(entry.level);
            ImGui::TextColored(color, "[%.3f] [%s] %s", entry.timestamp,
                               entry.source.empty() ? "GUI" : entry.source.c_str(), entry.message.c_str());
        }

        if (auto_scroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
            ImGui::SetScrollHereY(1.0f);
        }

        ImGui::EndChild();
        ImGui::End();
    }

private:
    bool PassesFilter(const Entry& entry) {
        if (!show_debug && entry.level == Level::Debug) return false;
        if (!show_info && entry.level == Level::Info) return false;
        if (!show_warning && entry.level == Level::Warning) return false;
        if (!show_error && entry.level == Level::Error) return false;
        if (!show_critical && entry.level == Level::Critical) return false;

        if (!filter_text.empty()) {
            std::string msg = entry.message;
            std::transform(msg.begin(), msg.end(), msg.begin(), ::tolower);
            std::string filter = filter_text;
            std::transform(filter.begin(), filter.end(), filter.begin(), ::tolower);
            if (msg.find(filter) == std::string::npos) return false;
        }
        return true;
    }

    ImVec4 GetLevelColor(Level level) {
        switch (level) {
            case Level::Debug: return ImVec4(0.5f, 0.5f, 0.5f, 1.0f);
            case Level::Info: return ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
            case Level::Warning: return ImVec4(1.0f, 1.0f, 0.0f, 1.0f);
            case Level::Error: return ImVec4(1.0f, 0.4f, 0.4f, 1.0f);
            case Level::Critical: return ImVec4(1.0f, 0.0f, 0.0f, 1.0f);
        }
        return ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
    }
};

} // namespace krdtl::gui