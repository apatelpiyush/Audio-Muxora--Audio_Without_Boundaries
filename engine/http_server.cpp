#include "http_server.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif
using SocketHandle = SOCKET;
constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
inline int close_socket(SocketHandle s) { return closesocket(s); }
constexpr int kSendFlags = 0;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using SocketHandle = int;
constexpr SocketHandle kInvalidSocket = -1;
inline int close_socket(SocketHandle s) { return close(s); }
constexpr int kSendFlags = MSG_NOSIGNAL;
#endif

#include "json.hpp"
#ifdef AUDIO_MUXORA_EMBED_WEB
#include "embedded_web.hpp"
#endif

namespace multiaudio {
namespace {

#ifdef _WIN32
struct WinsockGuard {
    bool ok = false;
    WinsockGuard() {
        WSADATA wsa{};
        ok = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    }
    ~WinsockGuard() {
        if (ok) WSACleanup();
    }
};
#endif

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

void send_all(SocketHandle fd, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        int chunk = static_cast<int>(std::min<size_t>(data.size() - sent, 65536));
        auto n = send(fd, data.data() + sent, chunk, kSendFlags);
        if (n <= 0) {
#ifndef _WIN32
            if (n < 0 && errno == EINTR) continue;
#endif
            break;
        }
        sent += static_cast<size_t>(n);
    }
}

void send_http_response(SocketHandle fd, int status, const std::string& content_type, const std::string& body) {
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
    if (path.find('\\') != std::string::npos) return false;
    if (path.find('\0') != std::string::npos) return false;
    return true;
}

} // namespace

HttpServer::HttpServer(IAudioEngine& engine, std::string web_root, std::string host, int port)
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
#ifdef _WIN32
    static WinsockGuard wsa_guard;
    if (!wsa_guard.ok) {
        err = "WSAStartup failed";
        return false;
    }
#endif

    SocketHandle sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock == kInvalidSocket) {
        err = "socket() failed";
        return false;
    }
    listen_fd_ = static_cast<intptr_t>(sock);

    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port_));
    if (inet_pton(AF_INET, host_.c_str(), &addr.sin_addr) != 1) {
        close_socket(sock);
        listen_fd_ = -1;
        err = "Invalid bind host: " + host_;
        return false;
    }

    if (bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        close_socket(sock);
        listen_fd_ = -1;
        err = "bind(" + host_ + ":" + std::to_string(port_) + ") failed";
        return false;
    }

    if (listen(sock, 32) != 0) {
        close_socket(sock);
        listen_fd_ = -1;
        err = "listen() failed";
        return false;
    }

    sockaddr_in bound{};
#ifdef _WIN32
    int bound_len = sizeof(bound);
#else
    socklen_t bound_len = sizeof(bound);
#endif
    if (getsockname(sock, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0) {
        bound_port_.store(static_cast<int>(ntohs(bound.sin_port)));
    } else {
        bound_port_.store(port_);
    }

    running_.store(true);
    while (running_.load()) {
        sockaddr_in client_addr{};
#ifdef _WIN32
        int client_len = sizeof(client_addr);
#else
        socklen_t client_len = sizeof(client_addr);
#endif
        SocketHandle client_fd = accept(sock, reinterpret_cast<sockaddr*>(&client_addr), &client_len);
        if (client_fd == kInvalidSocket) {
#ifndef _WIN32
            if (errno == EINTR) continue;
#endif
            if (!running_.load()) break;
            continue;
        }
        std::thread(&HttpServer::handle_client, this, static_cast<intptr_t>(client_fd)).detach();
    }
    return true;
}

void HttpServer::stop() {
    if (!running_.exchange(false)) return;
    if (listen_fd_ >= 0) {
        auto sock = static_cast<SocketHandle>(listen_fd_);
#ifdef _WIN32
        shutdown(sock, SD_BOTH);
#else
        shutdown(sock, SHUT_RDWR);
#endif
        close_socket(sock);
        listen_fd_ = -1;
    }
}

void HttpServer::handle_client(intptr_t raw_fd) {
    auto client_fd = static_cast<SocketHandle>(raw_fd);
#ifdef _WIN32
    DWORD tv_ms = 3000;
    setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv_ms), sizeof(tv_ms));
#else
    timeval tv{3, 0};
    setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif

    std::string req;
    req.reserve(2048);
    char buf[2048];
    size_t header_end = std::string::npos;
    size_t content_length = 0;

    while (req.size() < 65536) {
        auto n = recv(client_fd, buf, sizeof(buf), 0);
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
        close_socket(client_fd);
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
        close_socket(client_fd);
        return;
    }

    if (method != "GET" && method != "HEAD") {
        send_http_response(client_fd, 405, "text/plain", "Method Not Allowed");
        close_socket(client_fd);
        return;
    }

    if (path == "/") path = "/index.html";
    if (!safe_relative_path(path)) {
        send_http_response(client_fd, 403, "text/plain", "Forbidden");
        close_socket(client_fd);
        return;
    }

#ifdef AUDIO_MUXORA_EMBED_WEB
    const char* embedded_data = nullptr;
    size_t embedded_size = 0;
    if (embedded::get_web_asset(path, embedded_data, embedded_size)) {
        std::string body = (method == "HEAD") ? "" : std::string(embedded_data, embedded_size);
        send_http_response(client_fd, 200, mime_type(path), body);
        close_socket(client_fd);
        return;
    }
#endif

    bool ok = false;
    std::string content = read_file(web_root_ + path, ok);
    if (!ok) {
        send_http_response(client_fd, 404, "text/plain", "Not Found");
        close_socket(client_fd);
        return;
    }
    send_http_response(client_fd, 200, mime_type(path), method == "HEAD" ? "" : content);
    close_socket(client_fd);
}

std::string HttpServer::handle_api(const std::string& method, const std::string& path, const std::string& body, int& status) {
    if (path == "/api/state" && method == "GET") {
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
