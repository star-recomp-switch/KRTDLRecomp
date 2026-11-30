// KRTDLRecomp GUI Application
// Entry point for the GUI frontend

#include "gui_app.h"
#include <iostream>

int main(int argc, char* argv[]) {
    (void)argc;
    (void)argv;

    try {
        krdtl::gui::GuiApp app;

        if (!app.Initialize()) {
            std::cerr << "Failed to initialize GUI application" << std::endl;
            return 1;
        }

        app.Run();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "Unhandled exception: " << e.what() << std::endl;
        return 1;
    } catch (...) {
        std::cerr << "Unknown exception occurred" << std::endl;
        return 1;
    }
}