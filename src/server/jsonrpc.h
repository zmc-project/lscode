#pragma once
// JSON-RPC поверх stdio з заголовками Content-Length (LSP base protocol).
#include <json/json.h>
#include <mutex>
#include <string>

namespace lscode {

class Transport {
public:
    // Блокуюче читання одного повідомлення. false — EOF або зламаний потік.
    bool read(Json::Value& msg);
    // Потокобезпечний запис.
    void send(const Json::Value& msg);

    void reply(const Json::Value& id, const Json::Value& result);
    void error(const Json::Value& id, int code, const std::string& message);
    void notify(const std::string& method, const Json::Value& params);
    void request(const std::string& method, const Json::Value& params);

private:
    bool read_exact(std::string& out, size_t n);
    bool read_line(std::string& out);
    std::mutex out_mu_;
    int next_id_ = 1;
    std::string buf_;
};

} // namespace lscode
