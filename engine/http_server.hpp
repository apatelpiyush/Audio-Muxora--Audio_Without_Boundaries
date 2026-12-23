#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "engine.hpp"

namespace multiaudio {

class HttpServer {
public:
    HttpServer(IAudioEngine& engine, std::string web_root, std::string host = "127.0.0.1", int port = 8787);
    ~HttpServer();

    bool start(std::string& err);
    void stop();
    int port() const { return bound_port_.load(); }
    bool is_running() const { return running_.load(); }
    const std::string& host() const { return host_; }

private:
    void handle_client(intptr_t client_fd);
    std::string handle_api(const std::string& method, const std::string& path, const std::string& body, int& status);
    static std::string mime_type(const std::string& path);

    IAudioEngine& engine_;
    std::string web_root_;
    std::string host_;
    int port_;
    std::atomic<int> bound_port_{0};
    intptr_t listen_fd_ = -1;
    std::atomic<bool> running_{false};
};

} // namespace multiaudio
