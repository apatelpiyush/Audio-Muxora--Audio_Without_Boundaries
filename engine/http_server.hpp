#pragma once

#include <atomic>
#include <string>

#include "pipewire_backend.hpp"

namespace multiaudio {

class HttpServer {
public:
    HttpServer(PipeWireEngine& engine, std::string web_root, std::string host = "127.0.0.1", int port = 8787);
    ~HttpServer();

    bool start(std::string& err);
    void stop();
    int port() const { return port_; }
    const std::string& host() const { return host_; }

private:
    void handle_client(int client_fd);
    std::string handle_api(const std::string& method, const std::string& path, const std::string& body, int& status);
    static std::string mime_type(const std::string& path);

    PipeWireEngine& engine_;
    std::string web_root_;
    std::string host_;
    int port_;
    int listen_fd_ = -1;
    std::atomic<bool> running_{false};
};

} // namespace multiaudio
