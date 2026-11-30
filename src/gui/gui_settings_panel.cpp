// GUI Settings Panel Implementation
// Application settings and configuration

#include "gui_app.h"
#include <imgui.h>
#include <fstream>
#include <nlohmann/json.hpp>
#include <array>

namespace krdtl::gui {

struct Settings {
    // General
    bool auto_save = true;
    bool auto_load_last = true;
    bool confirm_exit = true;
    bool minimize_to_tray = false;

    // Generation
    bool verbose_logging = false;
    bool generate_debug_info = true;
    int max_threads = 0;  // 0 = auto
    bool enable_optimization = true;

    // Paths
    std::string default_exefs_path;
    std::string default_romfs_path;
    std::string default_keys_path;
    std::string default_output_dir;

    // Shader
    bool cache_spirv = true;
    bool optimize_spirv = true;
    int spirv_version = 103;  // SPIR-V 1.3

    // Performance
    size_t cache_size_mb = 512;
    bool parallel_translation = true;

    // Advanced
    bool enable_validation_layers = false;
    bool enable_gpu_debug = false;
    bool dump_spirv = false;
    bool dump_ir = false;

    static Settings Load() {
        Settings settings;
        // Try to load from config file
        std::ifstream f("settings.json");
        if (f.is_open()) {
            nlohmann::json j;
            f >> j;
            if (j.contains("general")) {
                auto& g = j["general"];
                settings.auto_save = g.value("auto_save", true);
                settings.auto_load_last = g.value("auto_load_last", true);
                settings.confirm_exit = g.value("confirm_exit", true);
                settings.minimize_to_tray = g.value("minimize_to_tray", false);
            }
            if (j.contains("generation")) {
                auto& g = j["generation"];
                settings.verbose_logging = g.value("verbose_logging", false);
                settings.generate_debug_info = g.value("generate_debug_info", true);
                settings.max_threads = g.value("max_threads", 0);
                settings.enable_optimization = g.value("enable_optimization", true);
            }
            if (j.contains("paths")) {
                auto& p = j["paths"];
                settings.default_exefs_path = p.value("exefs", "");
                settings.default_romfs_path = p.value("romfs", "");
                settings.default_keys_path = p.value("keys", "");
                settings.default_output_dir = p.value("output", "");
            }
            if (j.contains("shader")) {
                auto& s = j["shader"];
                settings.cache_spirv = s.value("cache_spirv", true);
                settings.optimize_spirv = s.value("optimize_spirv", true);
                settings.spirv_version = s.value("spirv_version", 103);
            }
            if (j.contains("performance")) {
                auto& p = j["performance"];
                settings.max_threads = p.value("max_threads", 0);
                settings.parallel_translation = p.value("parallel_translation", true);
                settings.cache_size_mb = p.value("cache_size_mb", 512);
            }
            if (j.contains("advanced")) {
                auto& a = j["advanced"];
                settings.enable_validation_layers = a.value("enable_validation_layers", false);
                settings.enable_gpu_debug = a.value("enable_gpu_debug", false);
                settings.dump_spirv = a.value("dump_spirv", false);
                settings.dump_ir = a.value("dump_ir", false);
            }
        }
        return settings;
    }

    void Save() const {
        nlohmann::json j;
        j["general"] = {
            {"auto_save", auto_save},
            {"auto_load_last", auto_load_last},
            {"confirm_exit", confirm_exit},
            {"minimize_to_tray", minimize_to_tray}
        };
        j["generation"] = {
            {"verbose_logging", verbose_logging},
            {"generate_debug_info", generate_debug_info},
            {"max_threads", max_threads},
            {"enable_optimization", enable_optimization}
        };
        j["paths"] = {
            {"exefs", default_exefs_path},
            {"romfs", default_romfs_path},
            {"keys", default_keys_path},
            {"output", default_output_dir}
        };
        j["shader"] = {
            {"cache_spirv", cache_spirv},
            {"optimize_spirv", optimize_spirv},
            {"spirv_version", spirv_version}
        };
        j["performance"] = {
            {"max_threads", max_threads},
            {"parallel_translation", parallel_translation},
            {"cache_size_mb", cache_size_mb}
        };
        j["advanced"] = {
            {"enable_validation_layers", enable_validation_layers},
            {"enable_gpu_debug", enable_gpu_debug},
            {"dump_spirv", dump_spirv},
            {"dump_ir", dump_ir}
        };

        std::ofstream f("settings.json");
        if (f.is_open()) {
            f << j.dump(4);
        }
    }
};

void DrawSettingsPanel(GuiApp& app) {
    static Settings settings = Settings::Load();
    static bool show_settings = false;

    ImGui::Begin("Settings", &app.show_settings_);

    if (ImGui::BeginTabBar("SettingsTabs")) {
        // General
        if (ImGui::BeginTabItem("General")) {
            ImGui::Checkbox("Auto-save settings", &settings.auto_save);
            ImGui::Checkbox("Auto-load last project", &settings.auto_load_last);
            ImGui::Checkbox("Confirm on exit", &settings.confirm_exit);
            ImGui::Checkbox("Minimize to tray", &settings.minimize_to_tray);
            ImGui::EndTabItem();
        }

        // Generation
        if (ImGui::BeginTabItem("Generation")) {
            ImGui::Checkbox("Verbose logging", &settings.verbose_logging);
            ImGui::Checkbox("Generate debug info", &settings.generate_debug_info);
            ImGui::Checkbox("Enable optimization", &settings.enable_optimization);
            ImGui::DragInt("Max threads (0=auto)", &settings.max_threads, 1, 0, 64);
            ImGui::EndTabItem();
        }

        // Paths
        if (ImGui::BeginTabItem("Paths")) {
            static char exefs_buf[512] = "";
            static char romfs_buf[512] = "";
            static char keys_buf[512] = "";
            static char output_buf[512] = "";

            strncpy(exefs_buf, settings.default_exefs_path.c_str(), sizeof(exefs_buf) - 1);
            strncpy(romfs_buf, settings.default_romfs_path.c_str(), sizeof(romfs_buf) - 1);
            strncpy(keys_buf, settings.default_keys_path.c_str(), sizeof(keys_buf) - 1);
            strncpy(output_buf, settings.default_output_dir.c_str(), sizeof(output_buf) - 1);

            ImGui::InputText("Default ExeFS path", exefs_buf, IM_ARRAYSIZE(exefs_buf));
            ImGui::SameLine();
            if (ImGui::Button("Browse##exefs")) {
                // TODO: Implement file dialog
            }

            ImGui::InputText("Default RomFS path", romfs_buf, IM_ARRAYSIZE(romfs_buf));
            ImGui::SameLine();
            if (ImGui::Button("Browse##romfs")) {
                // TODO: Implement file dialog
            }

            ImGui::InputText("Default Keys path", keys_buf, IM_ARRAYSIZE(keys_buf));
            ImGui::SameLine();
            if (ImGui::Button("Browse##keys")) {
                // TODO: Implement file dialog
            }

            ImGui::InputText("Default output dir", output_buf, IM_ARRAYSIZE(output_buf));
            ImGui::SameLine();
            if (ImGui::Button("Browse##output")) {
                // TODO: Implement file dialog
            }

            settings.default_exefs_path = exefs_buf;
            settings.default_romfs_path = romfs_buf;
            settings.default_keys_path = keys_buf;
            settings.default_output_dir = output_buf;

            ImGui::EndTabItem();
        }

        // Shader
        if (ImGui::BeginTabItem("Shader")) {
            ImGui::Checkbox("Cache SPIR-V", &settings.cache_spirv);
            ImGui::Checkbox("Optimize SPIR-V", &settings.optimize_spirv);
            ImGui::DragInt("SPIR-V version", &settings.spirv_version, 1, 100, 106);
            ImGui::EndTabItem();
        }

        // Performance
        if (ImGui::BeginTabItem("Performance")) {
            ImGui::DragInt("Max threads (0=auto)", &settings.max_threads, 1, 0, 64);
            ImGui::Checkbox("Parallel translation", &settings.parallel_translation);
            ImGui::DragInt("Cache size (MB)", reinterpret_cast<int*>(&settings.cache_size_mb), 1, 64, 4096);
            ImGui::EndTabItem();
        }

        // Advanced
        if (ImGui::BeginTabItem("Advanced")) {
            ImGui::Checkbox("Enable validation layers", &settings.enable_validation_layers);
            ImGui::Checkbox("Enable GPU debug", &settings.enable_gpu_debug);
            ImGui::Checkbox("Dump SPIR-V", &settings.dump_spirv);
            ImGui::Checkbox("Dump IR", &settings.dump_ir);
            ImGui::EndTabItem();
        }

        ImGui::EndTabBar();
        ImGui::Separator();

        if (ImGui::Button("Save")) {
            settings.Save();
        }
        ImGui::SameLine();
        if (ImGui::Button("Reset to defaults")) {
            settings = Settings();
        }

        ImGui::End();
    }
};

} // namespace krdtl::gui