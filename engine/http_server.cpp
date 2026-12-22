#include "http_server.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <netinet/in.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/time.h>
#include <thread>
#include <unistd.h>

#include "json.hpp"

namespace multiaudio {
namespace {

std::string status_text(int code) {
    switch (code) {
        case 200: return "OK";
        case 204: return "No Content";
        case 400: return "Bad Request";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 500: return "Internal Server Error";
        default: return "OK";
    }
}

void send_all(int fd, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        ssize_t n = send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        sent += static_cast<size_t>(n);
    }
}

void send_http_response(int fd, int status, const std::string& content_type, const std::string& body) {
    std::ostringstream oss;
    oss << "HTTP/1.1 " << status << " " << status_text(status) << "\r\n"
        << "Content-Type: " << content_type << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Cache-Control: no-store\r\n"
        << "Connection: close\r\n\r\n"
        << body;
    send_all(fd, oss.str());
}

std::string read_file(const std::string& path, bool& ok) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        ok = false;
        return "";
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    ok = true;
    return oss.str();
}

std::string ok_json(const std::string& msg = "ok") {
    return "{\"ok\":true,\"message\":" + json_quote(msg) + "}";
}

std::string err_json(const std::string& msg) {
    return "{\"ok\":false,\"error\":" + json_quote(msg) + "}";
}

bool safe_relative_path(const std::string& path) {
    if (path.empty() || path[0] != '/') return false;
    if (path.find("..") != std::string::npos) return false;
    if (path.find('\0') != std::string::npos) return false;
    return true;
}

} // namespace

HttpServer::HttpServer(PipeWireEngine& engine, std::string web_root, std::string host, int port)
    : engine_(engine), web_root_(std::move(web_root)), host_(std::move(host)), port_(port) {}

HttpServer::~HttpServer() {
    stop();
}

std::string HttpServer::mime_type(const std::string& path) {
    auto ends_with = [&](const char* suffix) {
        size_t slen = std::strlen(suffix);
        return path.size() >= slen && path.compare(path.size() - slen, slen, suffix) == 0;
    };
    if (ends_with(".html")) return "text/html; charset=utf-8";
    if (ends_with(".css")) return "text/css; charset=utf-8";
    if (ends_with(".js")) return "application/javascript; charset=utf-8";
    if (ends_with(".json")) return "application/json; charset=utf-8";
    if (ends_with(".svg")) return "image/svg+xml";
    if (ends_with(".png")) return "image/png";
    return "application/octet-stream";
}

bool HttpServer::start(std::string& err) {
    listen_fd_ = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        err = "socket() failed: " + std::string(std::strerror(errno));
        return false;
    }

    int opt = 1;
    setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port_));
    if (inet_pton(AF_INET, host_.c_str(), &addr.sin_addr) != 1) {
        close(listen_fd_);
        listen_fd_ = -1;
        err = "Invalid bind host: " + host_;
        return false;
    }

    if (bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        close(listen_fd_);
        listen_fd_ = -1;
        err = "bind(" + host_ + ":" + std::to_string(port_) + ") failed: " + std::strerror(errno);
        return false;
    }

    if (listen(listen_fd_, 32) != 0) {
        close(listen_fd_);
        listen_fd_ = -1;
        err = "listen() failed: " + std::string(std::strerror(errno));
        return false;
    }

    running_.store(true);
    while (running_.load()) {
        sockaddr_in client_addr{};
        socklen_t client_len = sizeof(client_addr);
        int client_fd = accept(listen_fd_, reinterpret_cast<sockaddr*>(&client_addr), &client_len);
        if (client_fd < 0) {
            if (errno == EINTR) continue;
            if (!running_.load()) break;
            continue;
        }
        std::thread(&HttpServer::handle_client, this, client_fd).detach();
    }
    return true;
}

void HttpServer::stop() {
    if (!running_.exchange(false)) return;
    if (listen_fd_ >= 0) {
        shutdown(listen_fd_, SHUT_RDWR);
        close(listen_fd_);
        listen_fd_ = -1;
    }
}

void HttpServer::handle_client(int client_fd) {
    timeval tv{3, 0};
    setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    std::string req;
    req.reserve(2048);
    char buf[2048];
    size_t header_end = std::string::npos;
    size_t content_length = 0;

    while (req.size() < 65536) {
        ssize_t n = recv(client_fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        req.append(buf, static_cast<size_t>(n));
        if (header_end == std::string::npos) {
            header_end = req.find("\r\n\r\n");
            if (header_end != std::string::npos) {
                std::string headers = to_lower(req.substr(0, header_end));
                auto cl_pos = headers.find("content-length:");
                if (cl_pos != std::string::npos) {
                    size_t start = cl_pos + 15;
                    size_t end = headers.find("\r\n", start);
                    std::string val = headers.substr(start, end - start);
                    content_length = static_cast<size_t>(std::max(0L, std::strtol(val.c_str(), nullptr, 10)));
                }
            }
        }
        if (header_end != std::string::npos && req.size() >= header_end + 4 + content_length) {
            break;
        }
    }

    if (header_end == std::string::npos) {
        close(client_fd);
        return;
    }

    std::istringstream line_stream(req.substr(0, req.find("\r\n")));
    std::string method, raw_target;
    line_stream >> method >> raw_target;

    std::string path = raw_target;
    auto qpos = path.find('?');
    if (qpos != std::string::npos) path = path.substr(0, qpos);

    std::string body = (content_length > 0 && req.size() >= header_end + 4)
        ? req.substr(header_end + 4, content_length)
        : "";

    if (path.rfind("/api/", 0) == 0) {
        int status = 200;
        std::string resp = handle_api(method, path, body, status);
        send_http_response(client_fd, status, "application/json; charset=utf-8", resp);
        close(client_fd);
        return;
    }

    if (method != "GET" && method != "HEAD") {
        send_http_response(client_fd, 405, "text/plain", "Method Not Allowed");
        close(client_fd);
        return;
    }

    if (path == "/") path = "/index.html";
    if (!safe_relative_path(path)) {
        send_http_response(client_fd, 403, "text/plain", "Forbidden");
        close(client_fd);
        return;
    }

    bool ok = false;
    std::string content = read_file(web_root_ + path, ok);
    if (!ok) {
        send_http_response(client_fd, 404, "text/plain", "Not Found");
        close(client_fd);
        return;
    }
    send_http_response(client_fd, 200, mime_type(path), method == "HEAD" ? "" : content);
    close(client_fd);
}

std::string HttpServer::handle_api(const std::string& method, const std::string& path, const std::string& body, int& status) {
    if (path == "/api/state" && method == "GET") {
        // Refresh gently only when requested explicitly or via /api/refresh to keep polling ultra-fast.
        return engine_.state_json();
    }
    if (path == "/api/refresh" && method == "POST") {
        engine_.refresh_devices();
        return engine_.state_json();
    }
    if (path == "/api/start" && method == "POST") {
        std::string err;
        if (!engine_.start(err)) {
            status = 400;
            return err_json(err);
        }
        return engine_.state_json();
    }
    if (path == "/api/stop" && method == "POST") {
        engine_.stop();
        return engine_.state_json();
    }
    if (path == "/api/select-all" && method == "POST") {
        engine_.select_all();
        return engine_.state_json();
    }
    if (path == "/api/auto-align" && method == "POST") {
        auto delays = engine_.auto_align_enabled();
        std::ostringstream oss;
        oss << "{\"ok\":true,\"delays\":{";
        bool first = true;
        for (const auto& kv : delays) {
            if (!first) oss << ",";
            first = false;
            oss << json_quote(kv.first) << ":" << kv.second;
        }
        oss << "}}";
        return oss.str();
    }
    if (path == "/api/ping" && method == "POST") {
        engine_.trigger_sync_ping();
        return ok_json("Sync ping triggered");
    }

    if (method != "POST") {
        status = 405;
        return err_json("Method not allowed");
    }

    JsonValue payload;
    std::string perr;
    if (!body.empty() && !parse_json(body, payload, perr)) {
        status = 400;
        return err_json("Invalid JSON: " + perr);
    }

    if (path == "/api/preset") {
        const std::string key = payload.at_or_null("preset").as_string();
        engine_.set_preset(key);
        return engine_.state_json();
    }

    const std::string name = payload.at_or_null("name").as_string();
    if (name.empty()) {
        status = 400;
        return err_json("Missing 'name' field");
    }

    if (path == "/api/device/toggle") {
        const bool enabled = payload.at_or_null("enabled").as_bool(false);
        std::string err;
        if (!engine_.set_device_enabled(name, enabled, err)) {
            status = 400;
            return err_json(err);
        }
        return engine_.state_json();
    }
    if (path == "/api/device/delay") {
        const int delay_ms = payload.at_or_null("delay_ms").as_int(0);
        engine_.set_device_delay(name, delay_ms);
        return ok_json();
    }
    if (path == "/api/device/volume") {
        const float volume = static_cast<float>(payload.at_or_null("volume").as_double(1.0));
        engine_.set_device_volume(name, volume);
        return ok_json();
    }
    if (path == "/api/device/mute") {
        const bool muted = payload.at_or_null("muted").as_bool(false);
        engine_.set_device_mute(name, muted);
        return ok_json();
    }

    status = 404;
    return err_json("Unknown API endpoint: " + path);
}

} // namespace multiaudio
