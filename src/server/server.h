#pragma once
// LSP-сервер (SPEC 10).
#include "server/jsonrpc.h"
#include "common/status.h"
#include "common/store.h"

#include <condition_variable>
#include <deque>
#include <json/json.h>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lscode {

constexpr int ERR_INVALID_REQUEST = -32600;
constexpr int ERR_METHOD_NOT_FOUND = -32601;
constexpr int ERR_INVALID_PARAMS = -32602;
constexpr int ERR_INTERNAL = -32603;
constexpr int ERR_NOT_INITIALIZED = -32002;
constexpr int ERR_CANCELLED = -32800;

// Помилка JSON-RPC: відповідь з цим кодом і текстом.
struct RpcError : std::runtime_error {
    int code;
    RpcError(int c, const std::string& m) : std::runtime_error(m), code(c) {}
};

// Позиція з Index — як є (SPEC 10.3).
struct Loc {
    std::string path;
    uint32_t line, col, end_line, end_col;   // байти UTF-8, 0-базові
};

// Рядок для Completion з останнього didChange (SPEC 10.3, DR-64): рядок line від початку до курсора.
struct TypedLine {
    uint32_t line;
    std::string text;
};

// Мова файлу за розширенням: c, cpp, rust, text.
std::string lang_of_file(const std::string& path);
// Голий тип з тексту: `&mut foo::Bar<T>` → Bar, `const Foo*` → Foo.
std::string bare_type(std::string t);
// Рядок line файлу з диска; порожньо — нема.
std::string disk_line(const std::string& path, uint32_t line);

class Server {
public:
    int run();

private:
    // ---- цикл і потоки ----
    void reader_loop();
    int start_watch(int& root_wd);
    void background_loop(int ifd, int root_wd);
    void dispatch(const Json::Value& msg);
    void handle_internal(const Json::Value& msg);
    void post(Json::Value msg);

    // ---- корінь та Index ----
    // URI → шлях, яким файл видно з кореня; поза коренем — "" (SPEC 3.1, DR-78).
    std::string path_of(const std::string& uri) const;
    void reopen_env();
    std::shared_ptr<Env> env();   // nullptr — Index нема або несумісний

    // ---- позиції ----
    static Json::Value lsp_range(const Loc& l);
    static Json::Value lsp_location(const Loc& l);
    // Позиція з запиту → (шлях, рядок, байтова колонка).
    void request_pos(const Json::Value& params, std::string& path, uint32_t& line, uint32_t& col) const;

    // ---- обробники ----
    Json::Value on_initialize(const Json::Value& p);
    void on_did_change(const Json::Value& p);
    Json::Value on_definition(const Json::Value& p);
    Json::Value on_references(const Json::Value& p);
    Json::Value on_hover(const Json::Value& p);
    Json::Value on_implementation(const Json::Value& p);
    Json::Value on_workspace_symbol(const Json::Value& p);
    Json::Value on_completion(const Json::Value& p);
    Json::Value on_execute_command(const Json::Value& p);
    Json::Value on_reindex(const Json::Value& args);
    Json::Value on_changes(const Json::Value& args);
    void spawn_indexer(const std::string& exe, const std::string& sdir);

    // ---- спільне для Navigation і Completion ----
    // Символи в позиції з Index (DR-36). Порожньо — немає.
    std::vector<uint64_t> syms_at(Txn& t, const std::string& path, uint32_t line, uint32_t col);
    std::vector<Loc> definitions_of(Txn& t, uint64_t sym);
    std::string declaration_line(Txn& t, uint64_t sym);
    uint64_t resolve_type(Txn& t, const std::string& type_text, bool allow_namespace);
    // Тип для self/this: батько найближчого вище у файлі визначення методу (SPEC 10.6).
    uint64_t enclosing_type(Txn& t, const std::string& path, uint32_t line);

    // ---- хід індексації ----
    void update_progress();
    // Стан Index для initialize і $/lscode/state (SPEC 10.2, DR-81).
    Json::Value index_state(const IndexStatus& st);

    Transport io_;
    bool work_done_progress_ = false;
    bool shutdown_ = false;
    bool initialized_ = false;
    std::string root_, sdir_;   // корінь — поточний каталог процесу (DR-65)
    std::mutex env_mu_;
    std::shared_ptr<Env> env_;    // поточне покоління (DR-32)
    std::string status_state_;
    bool progress_open_ = false;
    int64_t attempt_ = 0;         // остання завершена спроба, про яку знає клієнт
    std::unordered_map<std::string, TypedLine> typed_;   // uri → рядок Completion

    // черга повідомлень
    std::mutex q_mu_;
    std::condition_variable q_cv_;
    std::deque<Json::Value> queue_;
    std::mutex cancel_mu_;
    std::unordered_set<std::string> cancelled_;
    bool eof_ = false;

    std::thread bg_;
    std::thread reader_;
};

} // namespace lscode
