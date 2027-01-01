// Ядро LSP-сервера: цикл повідомлень, потоки, корінь, рядок Completion, запит на індексацію, хід індексації
// (SPEC 3.1, 4, 7.1.1, 10.1–10.3, 10.8).
#include "server/server.h"
#include "common/fs.h"
#include "common/paths.h"
#include "common/project.h"
#include "common/snapshot.h"
#include "common/status.h"
#include "common/text.h"
#include "common/tools.h"
#include "lscode_config.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <set>
#include <signal.h>
#include <spawn.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace lscode {

std::string lang_of_file(const std::string& path) {
    auto dot = path.rfind('.');
    std::string ext = dot == std::string::npos ? "" : path.substr(dot + 1);
    if (ext == "c") return "c";
    if (ext == "h" || ext == "cc" || ext == "cpp" || ext == "cxx" || ext == "hpp" || ext == "hh" || ext == "hxx" ||
        ext == "inl")
        return "cpp";
    if (ext == "rs") return "rust";
    return "text";
}

std::string disk_line(const std::string& path, uint32_t line) {
    auto data = read_file(path);
    if (!data) return {};
    size_t start = 0;
    for (uint32_t i = 0; i < line; ++i) {
        start = data->find('\n', start);
        if (start == std::string::npos) return {};
        ++start;
    }
    size_t end = data->find('\n', start);
    std::string l = data->substr(start, end == std::string::npos ? std::string::npos : end - start);
    if (!l.empty() && l.back() == '\r') l.pop_back();
    return l;
}

// ---------- цикл ----------

void Server::post(Json::Value msg) {
    {
        std::lock_guard<std::mutex> lk(q_mu_);
        queue_.push_back(std::move(msg));
    }
    q_cv_.notify_one();
}

void Server::reader_loop() {
    Json::Value msg;
    while (io_.read(msg)) {
        if (msg.get("method", "").asString() == "$/cancelRequest") {
            std::lock_guard<std::mutex> lk(cancel_mu_);
            cancelled_.insert(msg["params"]["id"].toStyledString());
            continue;
        }
        post(msg);
    }
    std::lock_guard<std::mutex> lk(q_mu_);
    eof_ = true;
    q_cv_.notify_one();
}

int Server::run() {
    reader_ = std::thread([this] { reader_loop(); });
    int exit_code = 0;
    while (true) {
        Json::Value msg;
        {
            std::unique_lock<std::mutex> lk(q_mu_);
            q_cv_.wait(lk, [&] { return !queue_.empty() || eof_; });
            if (queue_.empty()) { exit_code = shutdown_ ? 0 : 1; break; }
            msg = std::move(queue_.front());
            queue_.pop_front();
        }
        if (msg.isMember("lscode_internal")) { handle_internal(msg); continue; }
        std::string method = msg.get("method", "").asString();
        if (method == "exit") { exit_code = shutdown_ ? 0 : 1; break; }
        try {
            dispatch(msg);
        } catch (const RpcError& e) {
            if (msg.isMember("id")) io_.error(msg["id"], e.code, e.what());
        } catch (const std::exception& e) {
            if (msg.isMember("id")) io_.error(msg["id"], ERR_INTERNAL, e.what());
        }
    }
    // фоновий потік і читач не тримають ресурсів, які треба коректно закривати
    _exit(exit_code);
}

void Server::dispatch(const Json::Value& msg) {
    std::string method = msg.get("method", "").asString();
    const Json::Value& p = msg["params"];
    bool is_request = msg.isMember("id") && !method.empty();
    if (method.empty()) return;   // відповідь на наш запит (workDoneProgress/create)
    if (is_request) {
        std::lock_guard<std::mutex> lk(cancel_mu_);
        auto it = cancelled_.find(msg["id"].toStyledString());
        if (it != cancelled_.end()) {
            cancelled_.erase(it);
            io_.error(msg["id"], ERR_CANCELLED, "request cancelled");
            return;
        }
    }
    auto reply = [&](const Json::Value& r) { io_.reply(msg["id"], r); };

    // SPEC 4: до успішного initialize — лише initialize; нотифікації відкидаються.
    if (method == "initialize") {
        if (!is_request) return;
        if (initialized_) throw RpcError(ERR_INVALID_REQUEST, "initialize has already been done");
        return reply(on_initialize(p));
    }
    if (!initialized_) {
        if (is_request) throw RpcError(ERR_NOT_INITIALIZED, "the server is not initialized: send initialize first");
        return;
    }
    if (method == "initialized") {
        // Спершу стеження, потім стан: навпаки подія між ними загубилася б, і клієнт не дізнався б про кінець індексації.
        int root_wd = -1, ifd = start_watch(root_wd);
        update_progress();
        if (ifd >= 0) {
            bg_ = std::thread([this, ifd, root_wd] { background_loop(ifd, root_wd); });
            bg_.detach();
        }
        return;
    }
    if (method == "shutdown") { shutdown_ = true; return reply(Json::Value()); }
    if (method == "textDocument/didChange") return on_did_change(p);
    if (!is_request) return;   // інші нотифікації (didOpen, didClose, didSave…) не потрібні (SPEC 10.3)
    // SPEC 3.1: запит щодо файлу поза коренем — помилка.
    if (p["textDocument"]["uri"].isString()) {
        std::string uri = p["textDocument"]["uri"].asString();
        if (!is_file_uri(uri)) throw RpcError(ERR_INVALID_PARAMS, "not a file:// URI: " + uri);
        if (path_of(uri).empty())
            throw RpcError(ERR_INVALID_PARAMS, "file is outside the project root " + root_ + ": " + uri_to_path(uri));
    }
    if (method == "textDocument/definition") return reply(on_definition(p));
    if (method == "textDocument/references") return reply(on_references(p));
    if (method == "textDocument/hover") return reply(on_hover(p));
    if (method == "textDocument/implementation") return reply(on_implementation(p));
    if (method == "workspace/symbol") return reply(on_workspace_symbol(p));
    if (method == "textDocument/completion") return reply(on_completion(p));
    if (method == "workspace/executeCommand") return reply(on_execute_command(p));
    throw RpcError(ERR_METHOD_NOT_FOUND, "method is not supported: " + method);
}

// ---------- корінь (SPEC 3.1, DR-65) ----------

std::string Server::path_of(const std::string& uri) const { return project_path(root_, uri_to_path(uri)); }

void Server::reopen_env() {
    int gen = read_current_gen(sdir_);
    // Відкрите покоління вдруге не відкривай: LMDB цього в одному процесі не дозволяє. Закриття першого середовища
    // знищує м'ютекси другого, і кожен запит далі відповідає «mdb_txn_begin: Invalid argument» (SPEC 9.1).
    // Буває щоразу, коли сервер відстав: про нове покоління йому кажуть і status.json, і current.
    if (auto cur = this->env(); cur && gen > 0 && cur->is_open(gen_dir(sdir_, gen))) return;
    std::shared_ptr<Env> env;
    if (gen > 0) {
        try {
            env = Env::open(gen_dir(sdir_, gen), root_, false);
            if (env && !env->schema_ok) env.reset();   // SPEC 9.1: несумісна схема — Index не читається
        } catch (const std::exception&) {
            env.reset();
        }
    }
    std::lock_guard<std::mutex> lk(env_mu_);
    env_ = env;
}

std::shared_ptr<Env> Server::env() {
    std::lock_guard<std::mutex> lk(env_mu_);
    return env_;
}

// ---------- initialize ----------

Json::Value Server::on_initialize(const Json::Value& p) {
    // Позиції лише в UTF-8 (DR-63).
    const Json::Value& caps = p["capabilities"];
    bool utf8 = false;
    for (auto& e : caps["general"]["positionEncodings"])
        if (e.isString() && e.asString() == "utf-8") utf8 = true;
    if (!utf8) throw RpcError(ERR_INVALID_PARAMS, "the client does not offer positionEncoding utf-8");
    work_done_progress_ = caps["window"]["workDoneProgress"].asBool();
    // Корінь — поточний каталог процесу; поля коренів з initialize не читаються (DR-65).
    char* cwd = ::getcwd(nullptr, 0);
    if (!cwd) throw RpcError(ERR_INTERNAL, std::string("current directory: ") + std::strerror(errno));
    root_ = real_path(cwd);
    std::free(cwd);
    sdir_ = state_dir(root_);
    reopen_env();
    initialized_ = true;

    Json::Value c;
    c["positionEncoding"] = "utf-8";
    c["textDocumentSync"]["openClose"] = false;
    c["textDocumentSync"]["change"] = 2;
    c["definitionProvider"] = true;
    c["referencesProvider"] = true;
    c["hoverProvider"] = true;
    c["implementationProvider"] = true;
    c["workspaceSymbolProvider"] = true;
    c["completionProvider"]["triggerCharacters"].append(".");
    c["completionProvider"]["triggerCharacters"].append(":");
    c["completionProvider"]["triggerCharacters"].append(">");
    c["completionProvider"]["resolveProvider"] = false;
    c["executeCommandProvider"]["commands"].append("lscode.reindex");
    c["executeCommandProvider"]["commands"].append("lscode.changes");
    Json::Value r;
    r["capabilities"] = c;
    r["serverInfo"]["name"] = "lscode";
    r["serverInfo"]["version"] = LSCODE_VERSION;
    // Стан Index на момент initialize (SPEC 10.2, DR-70).
    IndexStatus st = read_status(sdir_);
    r["lscode"] = index_state(st);
    attempt_ = st.raw["attempt"].isIntegral() ? st.raw["attempt"].asInt64() : 0;
    return r;
}

Json::Value Server::index_state(const IndexStatus& st) {
    bool ready = env() != nullptr;
    Json::Value r;
    r["index"] = ready ? "ready" : "none";
    r["updatedAt"] = ready && st.raw["updated"].isString() ? st.raw["updated"] : Json::Value();
    r["duration"] = ready && st.raw["duration"].isIntegral() ? st.raw["duration"] : Json::Value();
    for (auto k : {"kinds", "warnings"})
        r[k] = ready && st.raw[k].isArray() ? st.raw[k] : Json::Value(Json::arrayValue);
    r["error"] = st.error.empty() ? Json::Value() : Json::Value(st.error);
    return r;
}

// ---------- рядок Completion (SPEC 10.3, DR-64) ----------

// Клієнт перед кожним Completion шле зміну «від початку рядка до курсора». Тримається лише остання; на неї нічого
// не накладається. Будь-яка інша зміна прибирає рядок — Completion у цьому файлі дасть помилку.
void Server::on_did_change(const Json::Value& p) {
    std::string uri = p["textDocument"]["uri"].asString();
    if (!is_file_uri(uri) || path_of(uri).empty()) return;   // SPEC 3.1: поза коренем — ігнорується
    const Json::Value& changes = p["contentChanges"];
    if (!changes.isArray() || changes.empty()) return;
    const Json::Value& ch = changes[changes.size() - 1];
    const Json::Value& start = ch["range"]["start"];
    std::string text = ch["text"].asString();
    if (!ch["range"].isObject() || !start["line"].isUInt() || start["character"].asUInt() != 0 ||
        text.find('\n') != std::string::npos) {
        typed_.erase(uri);
        return;
    }
    typed_[uri] = TypedLine{start["line"].asUInt(), std::move(text)};
}

// ---------- команди ----------

Json::Value Server::on_execute_command(const Json::Value& p) {
    std::string cmd = p["command"].asString();
    if (cmd == "lscode.reindex") return on_reindex(p["arguments"]);
    if (cmd == "lscode.changes") return on_changes(p["arguments"]);
    throw RpcError(ERR_INVALID_PARAMS, "unknown command: " + cmd);
}

// arguments команди: нема або рівно один об'єкт. Форма одна для всіх команд, зокрема тих, що ключів не мають (SPEC 7.1.1, 7.10).
static Json::Value command_args(const std::string& cmd, const Json::Value& args, const std::set<std::string>& keys) {
    if (args.isNull()) return Json::Value(Json::objectValue);
    if (!args.isArray() || args.size() != 1 || !args[0].isObject())
        throw RpcError(ERR_INVALID_PARAMS, cmd + ": arguments must be an array with one object");
    for (auto& k : args[0].getMemberNames())
        if (!keys.count(k)) throw RpcError(ERR_INVALID_PARAMS, cmd + ": unknown key \"" + k + "\"");
    return args[0];
}

// Скільки рядків змінилося на диску після індексації (SPEC 7.10, DR-85). Лише читає.
Json::Value Server::on_changes(const Json::Value& args) {
    command_args("lscode.changes", args, {});
    Project proj;
    std::set<std::string> tus;
    std::string err;
    if (!load_project(root_, proj, err) || !project_tus(proj, tus, err)) throw RpcError(ERR_INVALID_PARAMS, err);
    if (which("git").empty()) throw RpcError(ERR_INVALID_PARAMS, GIT_INSTALL);
    Changes ch;
    if (env()) {
        int gen = read_current_gen(sdir_);
        while (!Snapshot(proj, tus, gen_dir(sdir_, gen)).changes(ch, err)) {
            // Індексатор міг саме прибрати це покоління, бо зібрав нове.
            int now = read_current_gen(sdir_);
            if (now == gen) throw RpcError(ERR_INTERNAL, "cannot compare the files with the Index: " + err);
            gen = now;
        }
    }
    if (!ch.known) return Json::Value();   // не 0: «рахувати нема від чого» — це не «змін нема»
    Json::Value r;
    r["lines"] = Json::UInt64(ch.lines);
    return r;
}

// Запит на індексацію (SPEC 7.1.1, DR-54, DR-59).
Json::Value Server::on_reindex(const Json::Value& args) {
    // Порожній об'єкт — весь проєкт, як і без arguments.
    Json::Value a = command_args("lscode.reindex", args, {"files", "changed"});
    if (a.isMember("files") && a.isMember("changed"))
        throw RpcError(ERR_INVALID_PARAMS, "lscode.reindex: files and changed exclude each other");
    if (a.isMember("changed") && !(a["changed"].isBool() && a["changed"].asBool()))
        throw RpcError(ERR_INVALID_PARAMS, "lscode.reindex: changed must be true");

    // 1. Опис проєкту.
    Project proj;
    std::string err;
    if (!load_project(root_, proj, err)) throw RpcError(ERR_INVALID_PARAMS, err);
    // compdb, який не веде до файлів проєкту, — теж помилка опису (DR-79).
    std::vector<CompdbEntry> entries;
    CompdbFiles usable;
    if (proj.cxx && (!read_compdb(root_, proj.cxx_compdb, entries, err) || !usable_compdb(proj, entries, usable, err)))
        throw RpcError(ERR_INVALID_PARAMS, err);

    // 2. Файли: під коренем; ті, що не стосуються жодної мови опису, пропускаються (DR-66).
    Request req;
    req.project = proj.raw;
    std::set<std::string> langs;
    if (a.isMember("files")) {
        const Json::Value& files = a["files"];
        if (!files.isArray()) throw RpcError(ERR_INVALID_PARAMS, "lscode.reindex: files must be an array of URIs");
        if (files.empty()) throw RpcError(ERR_INVALID_PARAMS, "lscode.reindex: files is an empty list");
        req.full = false;
        std::set<std::string> tus;
        for (auto& e : entries) tus.insert(e.file);
        std::vector<std::string> outside;
        for (auto& f : files) {
            if (!f.isString() || !is_file_uri(f.asString()))
                throw RpcError(ERR_INVALID_PARAMS, "lscode.reindex: files must be an array of file:// URIs");
            std::string path = path_of(f.asString());
            if (path.empty() || path == root_) { outside.push_back(uri_to_path(f.asString())); continue; }
            // За symlink у проєкті файл має два шляхи: код Indexer'и ведуть за справжнім (SPEC 3.1, 7.2).
            std::set<std::string> names{path};
            if (std::string r = real_path(path); is_under(r, root_)) names.insert(r);
            for (auto& n : names) {
                auto ls = proj.langs_of(n, tus.count(n) > 0);
                if (ls.empty()) continue;
                langs.insert(ls.begin(), ls.end());
                req.files.push_back(n);
            }
        }
        if (!outside.empty()) {
            std::string s;
            for (auto& x : outside) s += "\n  " + x;
            throw RpcError(ERR_INVALID_PARAMS, "files are outside the project root " + root_ + ":" + s);
        }
        if (req.files.empty()) return Json::Value();   // нічого з цього не індексується — робити нічого
    } else {
        if (a.isMember("changed")) {   // які файли, визначить індексатор (DR-86)
            if (which("git").empty()) throw RpcError(ERR_INVALID_PARAMS, GIT_INSTALL);
            req.full = false;
            req.changed = true;
        }
        if (proj.rust) langs.insert("rust");
        if (proj.cxx) langs.insert("cxx");
        if (proj.text) langs.insert("text");
    }

    // 3. Indexer'и потрібних мов (DR-59).
    if (langs.count("cxx") && !is_executable(scip_clang_path()))
        throw RpcError(ERR_INVALID_PARAMS, std::string("scip-clang is not installed: ") + SCIP_CLANG_INSTALL);
    if (langs.count("rust")) {
        std::string install;
        if (rust_analyzer_path(proj.rust_dir, &install).empty())
            throw RpcError(ERR_INVALID_PARAMS, "rust-analyzer is not installed: " + install);
    }
    std::string indexer = indexer_path();
    if (!is_executable(indexer)) throw RpcError(ERR_INTERNAL, "no indexer " + indexer + ": the lscode installation is damaged");

    // 4. Запит у requests/ і запуск індексатора.
    if (!write_request(sdir_, req, err)) throw RpcError(ERR_INTERNAL, err);
    spawn_indexer(indexer, sdir_);
    return Json::Value();   // 5.
}

// Від'єднаний індексатор (DR-57): власна сесія, stdin/stdout/stderr — /dev/null (лог веде він сам).
void Server::spawn_indexer(const std::string& exe, const std::string& sdir) {
    std::vector<std::string> args = {exe, sdir};
    std::vector<char*> av;
    for (auto& x : args) av.push_back(x.data());
    av.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    sigset_t def;
    sigfillset(&def);
    posix_spawnattr_setsigdefault(&attr, &def);
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_setsigmask(&attr, &none);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);
    pid_t pid;
    int rc = posix_spawn(&pid, exe.c_str(), &fa, &attr, av.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    if (rc != 0) throw RpcError(ERR_INTERNAL, "cannot start " + exe + ": " + std::strerror(rc));
    // Процес-зомбі не лишаємо: дочекатися в окремому потоці. Сервер завершується — індексатор працює далі.
    std::thread([pid] {
        int st;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    }).detach();
}

// ---------- позиції (SPEC 11: лише UTF-8) ----------

Json::Value Server::lsp_range(const Loc& l) {
    Json::Value r;
    r["start"]["line"] = l.line;
    r["start"]["character"] = l.col;
    r["end"]["line"] = l.end_line;
    r["end"]["character"] = l.end_col;
    return r;
}

Json::Value Server::lsp_location(const Loc& l) {
    Json::Value v;
    v["uri"] = path_to_uri(l.path);
    v["range"] = lsp_range(l);
    return v;
}

void Server::request_pos(const Json::Value& params, std::string& path, uint32_t& line, uint32_t& col) const {
    path = path_of(params["textDocument"]["uri"].asString());
    line = params["position"]["line"].asUInt();
    col = params["position"]["character"].asUInt();
}

// ---------- індикація (SPEC 10.8) ----------

void Server::update_progress() {
    IndexStatus st = read_status(sdir_);
    int64_t attempt = st.raw["attempt"].isIntegral() ? st.raw["attempt"].asInt64() : 0;
    // «indexing» між двома подіями можна й не побачити, тому завершення впізнається ще й за номером спроби (SPEC 7.8)
    bool finished = st.state != "indexing" && (attempt != attempt_ || status_state_ == "indexing");
    if (st.state != "indexing" && !finished) { status_state_ = st.state; return; }
    const std::string token = "lscode-index";
    if (st.state == "indexing") {
        if (!progress_open_ && work_done_progress_) {
            Json::Value cp;
            cp["token"] = token;
            io_.request("window/workDoneProgress/create", cp);
            Json::Value p;
            p["token"] = token;
            p["value"]["kind"] = "begin";
            p["value"]["title"] = "lscode: indexing";
            p["value"]["message"] = st.phase;
            io_.notify("$/progress", p);
            progress_open_ = true;
        } else if (progress_open_) {
            Json::Value p;
            p["token"] = token;
            p["value"]["kind"] = "report";
            p["value"]["message"] = st.phase;
            io_.notify("$/progress", p);
        }
    } else if (progress_open_) {
        Json::Value p;
        p["token"] = token;
        p["value"]["kind"] = "end";
        if (st.state == "failed")
            p["value"]["message"] = "indexing failed: " + (st.error.empty() ? std::string("see .lscode/index.log") : st.error);
        io_.notify("$/progress", p);
        progress_open_ = false;
    }
    if (finished) {
        attempt_ = attempt;
        // спершу новий Index, потім звістка про нього (SPEC 10.8)
        reopen_env();
        io_.notify("$/lscode/state", index_state(st));
    }
    status_state_ = st.state;
}

void Server::handle_internal(const Json::Value& msg) {
    std::string what = msg["lscode_internal"].asString();
    if (what == "current") reopen_env();
    else if (what == "status.json") update_progress();
    else if (what == "state_dir") {   // .lscode/ видалили й створили знову: лік спроб почався з початку
        attempt_ = 0;
        status_state_.clear();
        reopen_env();
        update_progress();
    }
}

// ---------- фоновий потік: лише inotify (SPEC 10.1) ----------

static const uint32_t WATCH_STATE_DIR = IN_MOVED_TO | IN_CLOSE_WRITE | IN_CREATE;

// Корінь — теж під наглядом, лише заради .lscode/: його можна видалити при живому сервері, а стеження за видаленим
// каталогом зникає назавжди.
int Server::start_watch(int& root_wd) {
    int ifd = inotify_init1(IN_CLOEXEC);
    if (ifd < 0) return -1;
    root_wd = inotify_add_watch(ifd, root_.c_str(), IN_CREATE | IN_MOVED_TO);
    inotify_add_watch(ifd, sdir_.c_str(), WATCH_STATE_DIR);
    return ifd;
}

void Server::background_loop(int ifd, int root_wd) {
    char buf[8192] __attribute__((aligned(__alignof__(struct inotify_event))));
    while (true) {
        ssize_t n = read(ifd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        for (char* p = buf; p < buf + n;) {
            auto* ev = reinterpret_cast<struct inotify_event*>(p);
            std::string name = ev->len ? ev->name : "";
            if (ev->wd == root_wd) {   // у корені можуть бути й свої current чи status.json — вони не наші
                name = name == basename_of(sdir_) ? "state_dir" : "";
                if (!name.empty()) inotify_add_watch(ifd, sdir_.c_str(), WATCH_STATE_DIR);
            }
            if (name == "current" || name == "status.json" || name == "state_dir") {
                Json::Value m;
                m["lscode_internal"] = name;
                post(m);
            }
            p += sizeof(struct inotify_event) + ev->len;
        }
    }
}

} // namespace lscode
