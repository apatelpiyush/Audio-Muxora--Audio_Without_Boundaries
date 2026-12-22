#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

#include "http_server.hpp"
#include "pipewire_backend.hpp"

namespace {
multiaudio::HttpServer* g_server = nullptr;
multiaudio::PipeWireEngine* g_engine = nullptr;

void handle_signal(int /*sig*/) {
    if (g_server) g_server->stop();
    if (g_engine) g_engine->stop();
}
} // namespace

int main(int argc, char** argv) {
    std::string host = "127.0.0.1";
    int port = 8787;
    std::string web_root;
    bool open_browser = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--port" && i + 1 < argc) {
            port = std::atoi(argv[++i]);
        } else if (arg == "--host" && i + 1 < argc) {
            host = argv[++i];
        } else if (arg == "--web-root" && i + 1 < argc) {
            web_root = argv[++i];
        } else if (arg == "--open") {
            open_browser = true;
        } else if (arg == "--help" || arg == "-h") {
            std::cout
                << "MultiAudio C++20 Engine + HTML/CSS Web UI\n"
                << "Usage: multiaudio_engine [--host 127.0.0.1] [--port 8787] [--web-root ./web] [--open]\n";
            return 0;
        }
    }

    if (web_root.empty()) {
        std::filesystem::path exe_dir = std::filesystem::absolute(argv[0]).parent_path();
        if (std::filesystem::exists(exe_dir / "web" / "index.html")) {
            web_root = (exe_dir / "web").string();
        } else if (std::filesystem::exists(exe_dir.parent_path() / "web" / "index.html")) {
            web_root = (exe_dir.parent_path() / "web").string();
        } else {
            web_root = "web";
        }
    }

    multiaudio::PipeWireEngine engine;
    engine.refresh_devices();

    multiaudio::HttpServer server(engine, web_root, host, port);
    g_engine = &engine;
    g_server = &server;
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    // Periodic lightweight device hot-plug refresh (every 3 seconds).
    std::atomic<bool> refresh_running{true};
    std::thread refresher([&]() {
        while (refresh_running.load()) {
            for (int i = 0; i < 30 && refresh_running.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            if (refresh_running.load()) {
                engine.refresh_devices();
            }
        }
    });

    const std::string url = "http://" + host + ":" + std::to_string(port);
    std::cout << "MultiAudio C++20 Engine running\n"
              << "  Web UI : " << url << "\n"
              << "  Assets : " << web_root << "\n"
              << "Press Ctrl+C to stop and restore your default audio output.\n";

    if (open_browser) {
        std::string cmd = "xdg-open " + url + " >/dev/null 2>&1 &";
        std::ignore = std::system(cmd.c_str());
    }

    std::string err;
    if (!server.start(err)) {
        std::cerr << "Error: " << err << "\n";
        refresh_running.store(false);
        refresher.join();
        return 1;
    }

    refresh_running.store(false);
    refresher.join();
    engine.stop();
    std::cout << "Stopped cleanly.\n";
    return 0;
}
