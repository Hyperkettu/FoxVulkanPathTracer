#include "FoxRenderer.h"

#include "FoxVulkanPathTracer/Core/Version.h"

#include <fstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
    // Writes what it is given to several places: a log file, the editor's Log window
    class TeeBuffer : public std::streambuf {
    public:
        explicit TeeBuffer(std::vector<std::streambuf*> targets) : targets(std::move(targets)) {}

    protected:
        int overflow(int c) override {
            if (c == traits_type::eof()) {
                return traits_type::not_eof(c);
            }
            const auto ch = traits_type::to_char_type(c);
            for (std::streambuf* target : targets) target->sputc(ch);
            return c;
        }
        std::streamsize xsputn(const char* text, std::streamsize count) override {
            for (std::streambuf* target : targets) target->sputn(text, count);
            return count;
        }
        int sync() override {
            int result = 0;
            for (std::streambuf* target : targets) result |= target->pubsync();
            return result == 0 ? 0 : -1;
        }

    private:
        std::vector<std::streambuf*> targets;
    };

    // What the engine prints goes to a log file (written as it goes: there after a crash too), and in the editor also
    // to its Log window. Never closed: std::cout may still write while the program exits.
    void LogTo(const char* file, bool editorWindow) {
        auto* log = new std::ofstream(file);
        std::vector<std::streambuf*> out, err;
        if (*log) {
            out.push_back(log->rdbuf());
            err.push_back(log->rdbuf());
        }
        if (editorWindow) {
            out.push_back(Fox::Editor::Log::Capture());
            err.push_back(Fox::Editor::Log::Capture());
        }
        if (out.empty()) {
            return;
        }
        std::cout.rdbuf(new TeeBuffer(out));
        std::cerr.rdbuf(new TeeBuffer(err));
        std::cout.setf(std::ios::unitbuf);
    }
}

int main(int argc, char* argv[]) {

#ifdef _WIN32
    // Aware of each monitor's DPI (scaling), before any window: windows, the mouse and the swapchain are in the screen's
    // own pixels, and the engine scales its user interface itself. Not aware, Windows would stretch a smaller image to
    // fit (blurry on 125%, 150%... displays). Per monitor v2 is Windows 10 1703+; older ones get the system DPI.
    using SetContext = BOOL(WINAPI*)(HANDLE);
    const auto setContext = reinterpret_cast<SetContext>(GetProcAddress(GetModuleHandleA("user32.dll"), "SetProcessDpiAwarenessContext"));
    if (!setContext || !setContext(reinterpret_cast<HANDLE>(-4) /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */)) {
        SetProcessDPIAware();
    }
#endif

    // A published game (Game.json beside the executable): its name, and its output in Game.log only. The editor: its
    // output in Editor.log (in the working directory, the project's folder) and its Log window.
    //
    // No console window: the program is a Windows (GUI) one, so none is opened for it, and nothing is written to one.
    const Fox::Platform::GameConfig& game = Fox::Platform::GetGameConfig();
    // The engine's folder and the project's (the working directory from here on: see Core/Project.h)
    Fox::Core::Project::SetUp(game.enabled);
    if (game.enabled) {
        LogTo("Game.log", false);
#ifdef _WIN32
        DisableProcessWindowsGhosting(); // Loading a scene takes long: no white "Not Responding" over its loading picture
#endif
    }
    else {
        LogTo("Editor.log", true);
    }
    std::cout << FOX_ENGINE_NAME " " FOX_ENGINE_VERSION_STRING "\n";
    if (!game.enabled) {
        if (!Fox::Core::Project::SetUpProblem().empty()) {
            std::cout << "Project: " << Fox::Core::Project::SetUpProblem() << "; the engine's folder is the project\n";
        }
        std::cout << "Project: " << Fox::Core::Project::ProjectRoot().string() << " (engine: "
            << Fox::Core::Project::EngineRoot().string() << ")\n";
        bool isProblem = false;
        if (const std::string& notice = Fox::Core::Project::Notice(isProblem); !notice.empty()) {
            std::cout << "Project: " << notice << "\n";
        }
    }

    // The editor's window names the project it has open (one of its own)
    const std::string title = game.enabled ? game.name
        : Fox::Core::Project::IsSeparate() ? Fox::Core::Project::Name() + " - " FOX_ENGINE_NAME : std::string(FOX_ENGINE_NAME);
    Fox::Platform::Vulkan::Application app(title, 1280, 840);

    try {
        if (!app.Initialize()) {
            return EXIT_FAILURE;
        }

        app.Run();
    }
    catch (const std::exception& e) {
        std::cerr << "Fatal error: " << e.what() << "\n";
        return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;
}
