#include "server/jsonrpc.h"

#include <cerrno>
#include <sstream>
#include <unistd.h>

namespace lscode {

static bool fill(std::string& buf) {
    char tmp[65536];
    while (true) {
        ssize_t n = ::read(0, tmp, sizeof tmp);
        if (n > 0) { buf.append(tmp, n); return true; }
        if (n < 0 && errno == EINTR) continue;
        return false;
    }
}

bool Transport::read_line(std::string& out) {
    while (true) {
        auto pos = buf_.find("\r\n");
        if (pos != std::string::npos) {
            out = buf_.substr(0, pos);
            buf_.erase(0, pos + 2);
            return true;
        }
        if (!fill(buf_)) return false;
    }
}

bool Transport::read_exact(std::string& out, size_t n) {
    while (buf_.size() < n)
        if (!fill(buf_)) return false;
    out = buf_.substr(0, n);
    buf_.erase(0, n);
    return true;
}

bool Transport::read(Json::Value& msg) {
    while (true) {
        size_t len = 0;
        bool have_len = false;
        std::string line;
        while (true) {
            if (!read_line(line)) return false;
            if (line.empty()) break;
            auto colon = line.find(':');
            if (colon == std::string::npos) continue;
            std::string key = line.substr(0, colon);
            for (auto& c : key) c = char(tolower(c));
            if (key == "content-length") {
                try { len = std::stoul(line.substr(colon + 1)); have_len = true; } catch (...) {}
            }
        }
        if (!have_len) continue;
        std::string body;
        if (!read_exact(body, len)) return false;
        Json::CharReaderBuilder b;
        std::string err;
        std::istringstream in(body);
        if (Json::parseFromStream(b, in, &msg, &err) && msg.isObject()) return true;
    }
}

void Transport::send(const Json::Value& msg) {
    Json::StreamWriterBuilder w;
    w["indentation"] = "";
    w["emitUTF8"] = true;
    std::string body = Json::writeString(w, msg);
    std::string out = "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    std::lock_guard<std::mutex> lk(out_mu_);
    size_t off = 0;
    while (off < out.size()) {
        ssize_t n = ::write(1, out.data() + off, out.size() - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        off += n;
    }
}

void Transport::reply(const Json::Value& id, const Json::Value& result) {
    Json::Value m;
    m["jsonrpc"] = "2.0";
    m["id"] = id;
    m["result"] = result;
    send(m);
}

void Transport::error(const Json::Value& id, int code, const std::string& message) {
    Json::Value m;
    m["jsonrpc"] = "2.0";
    m["id"] = id;
    m["error"]["code"] = code;
    m["error"]["message"] = message;
    send(m);
}

void Transport::notify(const std::string& method, const Json::Value& params) {
    Json::Value m;
    m["jsonrpc"] = "2.0";
    m["method"] = method;
    m["params"] = params;
    send(m);
}

void Transport::request(const std::string& method, const Json::Value& params) {
    Json::Value m;
    m["jsonrpc"] = "2.0";
    {
        std::lock_guard<std::mutex> lk(out_mu_);
        m["id"] = "lscode-" + std::to_string(next_id_++);
    }
    m["method"] = method;
    m["params"] = params;
    send(m);
}

} // namespace lscode
