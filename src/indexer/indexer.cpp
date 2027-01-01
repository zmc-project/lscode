// lscode-index: запити на індексацію → Indexer'и → Index (SPEC 7.1.2, DR-57).
#include "indexer/indexer.h"
#include "common/fs.h"
#include "common/paths.h"
#include "common/project.h"
#include "common/snapshot.h"
#include "common/status.h"
#include "common/text.h"
#include "common/tools.h"
#include "indexer/cxx.h"
#include "indexer/docs.h"
#include "indexer/rust.h"
#include "indexer/words.h"

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <set>
#include <spawn.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_map>

extern char** environ;

namespace lscode {
namespace {

struct Ctx {
    std::string root, sdir;
    Project proj;
    Json::Value status;        // status.json: стан спроби і підсумок Index (SPEC 7.8)
    Json::Value summary;       // підсумок Index: updated, duration, kinds, warnings — від останнього вдалого проходу
    int64_t attempt = 0;       // скільки спроб завершено (SPEC 7.8)
    std::string lang_errors;   // збої мов цього проходу
    std::set<std::string> failed;   // їхні назви: файли цих мов лишаються зміненими (SPEC 7.10)
    std::vector<std::string> warnings;   // цього проходу

    void set_state(const char* state, const Json::Value& error) {
        status = summary;
        status["state"] = state;
        status["error"] = error;
        status["phase"] = "";
        status["attempt"] = Json::Int64(attempt);
    }

    void say(const std::string& s) {
        std::printf("%s\n", s.c_str());
        std::fflush(stdout);
    }
    void phase(const std::string& p) {
        status["phase"] = p;
        write_status(sdir, status);
        say("· " + p);
    }
};

// Вивід Indexer'а в index.log без повторів (DR-76): текст рядка без позначки часу й полів `ключ=значення`
// пишеться до трьох разів; решта — підсумком у кінці.
struct LogFilter {
    std::unordered_map<std::string, size_t> seen;
    std::vector<std::string> order;

    static std::string key(const std::string& l) {
        size_t i = 0;
        if (l.size() > 11 && std::isdigit((unsigned char)l[0]) && l[4] == '-' && l[7] == '-' && l[10] == 'T') {
            i = l.find(' ');
            i = i == std::string::npos ? l.size() : i + 1;
        }
        std::string k = l.substr(i);
        for (size_t j = 0; j < k.size(); ++j) {
            if (k[j] != ' ') continue;
            size_t e = j + 1;
            while (e < k.size() && (std::isalnum((unsigned char)k[e]) || k[e] == '_')) ++e;
            if (e > j + 1 && e < k.size() && k[e] == '=') { k.erase(j); break; }
        }
        return k;
    }
    void line(const std::string& l) {
        std::string k = key(l);
        if (k.find_first_not_of(" \t\r") == std::string::npos) { std::printf("%s\n", l.c_str()); return; }
        size_t n = ++seen[k];
        if (n == 1) order.push_back(k);
        if (n <= 3) std::printf("%s\n", l.c_str());
    }
    void finish() {
        for (auto& k : order)
            if (seen[k] > 3) std::printf("  … ×%zu more: %s\n", seen[k] - 3, k.c_str());
        std::fflush(stdout);
    }
};

// Indexer: stdout/stderr — через LogFilter у index.log (наш stdout), stdin — /dev/null.
int run_cmd(const std::vector<std::string>& args, const std::string& cwd) {
    std::vector<char*> av;
    std::vector<std::string> copy = args;
    for (auto& a : copy) av.push_back(a.data());
    av.push_back(nullptr);
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) return -1;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 1);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 2);
    if (!cwd.empty()) posix_spawn_file_actions_addchdir_np(&fa, cwd.c_str());
    std::fflush(stdout);
    pid_t pid;
    int rc = posix_spawn(&pid, args[0].c_str(), &fa, nullptr, av.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    ::close(fds[1]);
    if (rc != 0) { ::close(fds[0]); return -1; }
    LogFilter lf;
    std::string buf;
    char chunk[65536];
    while (true) {
        ssize_t n = ::read(fds[0], chunk, sizeof chunk);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        buf.append(chunk, size_t(n));
        size_t b = 0, e;
        while ((e = buf.find('\n', b)) != std::string::npos) {
            lf.line(buf.substr(b, e - b));
            b = e + 1;
        }
        buf.erase(0, b);
    }
    if (!buf.empty()) lf.line(buf);
    ::close(fds[0]);
    lf.finish();
    int st;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

struct ToolRun {
    std::string result = "ok";   // ok | partial | failed (DR-33)
    std::string error;
    size_t docs = 0;
};

// Один запуск Indexer'а і імпорт його SCIP однією транзакцією (DR-33, DR-44).
struct ToolCmd {
    std::vector<std::string> cmd;
    std::string out;   // SCIP, який вона пише
};

// Кілька команд — один результат: імпортуються разом, спільні документи об'єднуються (DR-84).
ToolRun run_tool(Ctx& c, Env& env, const std::string& lang, Source src, const std::vector<ToolCmd>& cmds,
                 const std::string& cwd, const std::function<bool(const std::string&)>& accept,
                 std::set<std::string>& imported, const std::function<void(Writer&, const ImportStats&)>& after = {}) {
    ToolRun r;
    int64_t start = now_ns();
    auto drop = [&] { for (auto& t : cmds) std::remove(t.out.c_str()); };   // SCIP уже в Index або непотрібний (DR-76)
    c.phase(basename_of(cmds[0].cmd[0]) + " (" + lang + ")");
    for (auto& t : cmds) {
        int rc = run_cmd(t.cmd, cwd);
        auto st = stat_file(t.out);
        if (rc < 0) r.error = "cannot start " + t.cmd[0];
        else if (!st.exists || st.size == 0)
            r.error = basename_of(t.cmd[0]) + " produced no SCIP (exit code " + std::to_string(rc) + "), see .lscode/index.log";
        if (!r.error.empty()) { drop(); r.result = "failed"; return r; }
        if (rc != 0) r.result = "partial";
    }
    c.phase("importing " + lang);
    Txn t(env, true);
    Writer w(t);
    ImportStats all;
    std::set<std::string> paths;
    for (auto& x : cmds) {
        ImportStats s = import_scip(w, x.out, src, start, cwd, [&](const std::string& m) { c.say("  " + m); }, accept, paths);
        paths.insert(s.paths.begin(), s.paths.end());
        all.occs += s.occs;
        all.skipped += s.skipped;
        if (s.truncated) r.result = "partial";
    }
    all.paths.assign(paths.begin(), paths.end());
    all.docs = paths.size();
    if (after) after(w, all);
    t.commit();
    drop();
    c.say("  " + std::to_string(all.docs) + " documents, " + std::to_string(all.occs) + " occurrences" +
          (all.skipped ? ", skipped " + std::to_string(all.skipped) : ""));
    imported.insert(paths.begin(), paths.end());
    r.docs = all.docs;
    return r;
}

void update_words(Ctx& c, Env& env, const std::set<std::string>& files) {
    Txn t(env, true);
    Writer w(t);
    size_t updated = 0;
    for (auto& p : files) {
        FileStat st = stat_file(p);
        if (!st.regular) continue;
        auto fid = find_file_id(t, p);
        FileRec f;
        if (fid) {
            f = *get_file(t, *fid);
            if (f.words_mtime == st.mtime_ns && f.words_size == st.size) continue;
        }
        uint32_t id = fid ? *fid : w.file_id(p);
        if (fid) w.delete_words_layer(id);
        else f = *get_file(t, id);
        std::unordered_map<std::string, uint32_t> words;
        if (st.size <= MAX_FILE_SIZE)
            if (auto text = read_file(p)) file_words(*text, words);
        w.add_words(id, words);
        f.path = p;
        if (f.lang.empty()) f.lang = lang_of_path(p);
        f.words_mtime = st.mtime_ns;
        f.words_size = st.size;
        w.put_file(id, f);
        ++updated;
    }
    t.commit();
    c.say("  words: updated " + std::to_string(updated) + " files");
}

// Підсумок мови — в index.log; збій — також у помилку проходу.
void set_lang(Ctx& c, const std::string& lang, const std::string& result, size_t files, const std::string& error) {
    c.say("  " + lang + ": " + result + ", files " + std::to_string(files) + (error.empty() ? "" : " — " + error));
    if (result != "failed") return;
    c.failed.insert(lang);
    c.lang_errors += (c.lang_errors.empty() ? "" : "; ") + lang + ": " + error;
}

std::string merge_result(const std::string& a, const std::string& b) {
    if (a == "failed" || b == "failed") return "failed";
    if (a == "partial" || b == "partial") return "partial";
    return "ok";
}

// Згадки документації в щойно імпортованих файлах коду (SPEC 7.9).
void code_mentions(Ctx& c, Writer& w, const ImportStats& s) {
    if (!c.proj.docs) return;
    size_t n = 0;
    for (auto& p : s.paths) n += add_mentions(w, p);
    if (n) c.say("  documentation mentions: " + std::to_string(n));
}

// Документація (SPEC 7.9, DR-80).
void index_docs(Ctx& c, Env& env, bool full, const std::set<std::string>& changed, std::set<std::string>& imported) {
    std::vector<std::string> files;
    if (full) files = c.proj.list_docs_files();
    else
        for (auto& f : changed)
            if (c.proj.is_docs(f) && !c.proj.excluded(f) && file_exists(f)) files.push_back(f);
    if (files.empty()) return;
    c.phase("documentation");
    Txn t(env, true);
    Writer w(t);
    size_t n = 0;
    for (auto& f : files)
        if (index_doc(w, f)) { ++n; imported.insert(f); }
    w.apply_deltas();
    t.commit();
    set_lang(c, "docs", "ok", n, "");
}

// C/C++ (SPEC 7.2).
void index_cxx(Ctx& c, Env& env, const std::string& gdir, bool fresh, bool full, const std::set<std::string>& changed,
               std::set<std::string>& imported) {
    std::vector<CompdbEntry> entries;
    CompdbFiles usable;
    std::string err;
    // Сервер це вже перевірив (SPEC 3.3); файли могли зникнути після запиту.
    if (!read_compdb(c.root, c.proj.cxx_compdb, entries, err) || !usable_compdb(c.proj, entries, usable, err)) {
        set_lang(c, "cxx", "failed", 0, err);
        return;
    }
    for (auto& w : usable.warnings()) c.warnings.push_back(w);
    if (!usable.outside.empty())
        c.say("  cxx.compdb: " + std::to_string(usable.outside.size()) + " files outside the project are skipped, e.g. " +
              usable.outside.front());
    const auto& all = usable.tus;
    std::unordered_map<std::string, const CompdbEntry*> by_file;
    for (auto* e : all) by_file[e->file] = e;
    std::string deps_path = gdir + "/cxx-deps.json";
    CxxDeps deps = fresh ? CxxDeps{} : CxxDeps::load(deps_path, c.root);

    std::set<std::string> sel;   // TU цього проходу
    if (full) {
        for (auto* e : all) sel.insert(e->file);
    } else {
        bool everything = false;
        for (auto& f : changed) {
            if (c.proj.excluded(f)) continue;
            bool exists = file_exists(f);
            if (by_file.count(f)) {
                if (exists) sel.insert(f);
            } else if (deps.tu.count(f)) {
                deps.tu.erase(f);   // TU зникла з compdb
            }
            if (!exists) deps.tu.erase(f);
            if (is_cxx_header(f)) {
                if (!deps.known) everything = true;   // залежностей ще нема — усі TU
                for (auto& t : deps.includers(f))
                    if (by_file.count(t)) sel.insert(t);
            }
        }
        if (everything)
            for (auto* e : all) sel.insert(e->file);
    }
    if (sel.empty()) {
        if (!fresh) deps.save(deps_path, c.root);
        set_lang(c, "cxx", "ok", 0, "");
        return;
    }
    std::string exe = scip_clang_path();   // лише з пакета (DR-50)
    if (!is_executable(exe)) {
        set_lang(c, "cxx", "failed", 0, std::string("scip-clang is not installed: ") + SCIP_CLANG_INSTALL);
        return;
    }
    std::vector<const CompdbEntry*> tus;
    for (auto& f : sel) tus.push_back(by_file[f]);
    long nproc = sysconf(_SC_NPROCESSORS_ONLN);
    int jobs = nproc > 0 ? int(nproc) : 1;

    c.phase("C/C++ dependencies (" + std::to_string(tus.size()) + " TU)");
    compute_deps(tus, c.root, deps, jobs);

    // C і C++ — окремо: спільний заголовок scip-clang описує лише за однією TU запуску (DR-84).
    const std::string tmp = c.sdir + "/tmp";
    std::vector<ToolCmd> cmds;
    std::vector<std::string> compdbs;
    for (bool c_units : {true, false}) {
        std::vector<const CompdbEntry*> part;
        for (auto* e : tus)
            if (is_c_unit(e->file) == c_units) part.push_back(e);
        if (part.empty()) continue;
        const std::string name = tmp + (c_units ? "/c" : "/cxx");
        write_compdb(name + ".json", part);
        compdbs.push_back(name + ".json");
        cmds.push_back({{exe, "--compdb-path=" + name + ".json", "--index-output-path=" + name + ".scip", "-j",
                         std::to_string(jobs)}, name + ".scip"});
    }
    // Заголовок імпортується, лише якщо в прохід потрапили всі TU, що його включають: документ заголовка
    // в SCIP — сума TU прогону, і неповний замінив би повний (SPEC 7.2).
    auto accept = [&](const std::string& p) {
        if (c.proj.excluded(p)) return false;
        if (full || sel.count(p)) return true;
        for (auto& t : deps.includers(p))
            if (!sel.count(t)) return false;
        return true;
    };
    ToolRun r = run_tool(c, env, "cxx", SRC_SCIP_CLANG,
                         cmds, c.root, accept, imported, [&](Writer& w, const ImportStats& s) {
                             std::set<std::string> c_files;   // одиниці C і їхні заголовки
                             for (auto& [tu, hs] : deps.tu)
                                 if (is_c_unit(tu)) {
                                     c_files.insert(tu);
                                     c_files.insert(hs.begin(), hs.end());
                                 }
                             size_t n = link_c_names(w, s.paths, c_files);   // DR-71
                             code_mentions(c, w, s);
                             w.apply_deltas();
                             if (n) c.say("  C in C++: " + std::to_string(n) + " references");
                         });
    for (auto& f : compdbs) std::remove(f.c_str());
    if (full && r.result != "failed" && !r.docs) {   // scip-clang і тоді завершується успішно
        r.result = "failed";
        r.error = "scip-clang indexed none of the " + std::to_string(tus.size()) + " files, see .lscode/index.log";
    }
    if (r.result != "failed") deps.save(deps_path, c.root);
    set_lang(c, "cxx", r.result, r.docs, r.error);
}

// Rust (SPEC 7.3).
void index_rust(Ctx& c, Env& env, bool full, const std::set<std::string>& changed, std::set<std::string>& imported) {
    std::vector<std::string> mine;
    for (auto& f : changed)
        if (c.proj.is_rust(f) && !c.proj.excluded(f)) mine.push_back(f);
    if (!full && mine.empty()) return;

    std::string install, exe = rust_analyzer_path(c.proj.rust_dir, &install);   // DR-51
    if (exe.empty()) { set_lang(c, "rust", "failed", 0, "rust-analyzer is not installed: " + install); return; }

    std::set<std::string> dirs;
    if (full) {
        dirs.insert(c.proj.rust_dir);
    } else {
        std::vector<Crate> crates;
        std::string err;
        bool whole = !cargo_crates(exe, c.proj.rust_cargo, crates, err);
        if (whole) c.say("  " + err + "; indexing the whole workspace");
        for (auto& cr : crates)
            if (std::string d = project_path(c.root, cr.dir); !d.empty()) cr.dir = d;   // DR-78
        for (auto& f : mine) {
            if (whole) break;
            const Crate* cr = f == c.proj.rust_cargo ? nullptr : crate_of(crates, f);
            if (!cr) whole = true;
            else dirs.insert(cr->dir);
        }
        if (whole) dirs = {c.proj.rust_dir};
    }

    std::string tmp = c.sdir + "/tmp", cfg = tmp + "/ra.json";
    write_file_atomic(cfg, "{\"cargo\": {\"targetDir\": true}}\n");   // DR-15
    std::string result = "ok", error;
    size_t docs = 0;
    int i = 0;
    for (auto& dir : dirs) {
        std::string out = tmp + "/rust-" + std::to_string(i++) + ".scip";
        c.say("  " + (dir == c.proj.rust_dir ? std::string("workspace ") : std::string("crate ")) + dir);
        std::vector<std::string> cmd = {exe, "scip", dir, "--output", out, "--config-path", cfg};
        if (!c.proj.rust_vendored) cmd.push_back("--exclude-vendored-libraries");   // DR-46
        ToolRun r = run_tool(c, env, "rust", SRC_RUST_ANALYZER, {{cmd, out}}, dir,
                             [&](const std::string& p) { return !c.proj.excluded(p); }, imported,
                             [&](Writer& w, const ImportStats& s) { code_mentions(c, w, s); w.apply_deltas(); });
        result = merge_result(result, r.result);
        if (!r.error.empty()) error += (error.empty() ? "" : "; ") + r.error;
        docs += r.docs;
    }
    std::remove(cfg.c_str());
    set_lang(c, "rust", result, docs, error);
}

void remove_old_generations(const std::string& sdir, int keep) {
    std::error_code ec;
    for (auto& e : std::filesystem::directory_iterator(sdir, ec)) {
        std::string n = e.path().filename().string();
        if (n.rfind("index.", 0) != 0 || n == "index.lock" || n == "index.log") continue;
        if (n == "index." + std::to_string(keep)) continue;
        remove_tree(e.path().string());
    }
}

// Скільки файлів кожного виду опису в Index (SPEC 7.8, DR-81).
Json::Value count_kinds(Ctx& c, Env& env) {
    size_t rust = 0, cxx = 0, docs = 0, text = 0;
    Txn t(env, false);
    all_files(t, [&](uint32_t, const FileRec& f) {
        if (f.source == SRC_RUST_ANALYZER) ++rust;
        else if (f.source == SRC_SCIP_CLANG) ++cxx;
        else if (f.source == SRC_DOCS) ++docs;
        else if (c.proj.is_text(f.path)) ++text;
    });
    Json::Value out(Json::arrayValue);
    auto add = [&](bool on, const char* name, size_t n) {
        if (!on) return;
        Json::Value k;
        k["name"] = name;
        k["files"] = Json::UInt64(n);
        out.append(k);
    };
    add(c.proj.rust, "rust", rust);
    add(c.proj.cxx, "cxx", cxx);
    add(c.proj.docs, "docs", docs);
    add(c.proj.text, "text", text);
    return out;
}

// Що змінилося після індексації (SPEC 7.10, DR-86). full — порівнювати нема з чим, індексувати все.
bool find_changed(Ctx& c, bool& full, std::set<std::string>& files, std::string& err) {
    int cur = read_current_gen(c.sdir);
    auto env = cur ? Env::open(gen_dir(c.sdir, cur), c.root, false) : nullptr;
    if (!env || !env->schema_ok) { full = true; return true; }
    std::set<std::string> tus;
    if (!project_tus(c.proj, tus, err)) return false;
    Changes ch;
    if (!Snapshot(c.proj, tus, gen_dir(c.sdir, cur)).changes(ch, err)) return false;
    full = !ch.known;
    files.insert(ch.files.begin(), ch.files.end());
    return true;
}

// Один прохід (SPEC 7.1.2, кроки 3–7). Повертає текст помилки; порожній — успіх.
std::string one_pass(Ctx& c, int pass, bool full, const std::set<std::string>& changed) {
    const int64_t started = now_ns();
    c.set_state("indexing", Json::nullValue);
    c.lang_errors.clear();
    c.failed.clear();
    c.warnings.clear();
    c.say(std::string("pass ") + std::to_string(pass) + ": " +
          (full ? "the whole project" : "changed files: " + std::to_string(changed.size())));
    c.phase("preparing");
    std::string tmp = c.sdir + "/tmp";
    remove_tree(tmp);
    make_dirs(tmp);

    // Крок 4: покоління (DR-32).
    int cur = read_current_gen(c.sdir);
    bool fresh = full || cur == 0;
    if (!fresh) {
        auto old = Env::open(gen_dir(c.sdir, cur), c.root, false);
        if (!old || !old->schema_ok) fresh = true;
    }
    int gen = fresh ? cur + 1 : cur;
    if (fresh) remove_tree(gen_dir(c.sdir, gen));
    std::string gdir = gen_dir(c.sdir, gen);
    auto env = Env::open(gdir, c.root, true);
    if (fresh) c.say("  new Index generation: " + std::to_string(gen));

    // Знімок — до Indexer'ів: правка під час індексації має лишитися зміною (SPEC 7.10, DR-85).
    // Без нього Index такий самий повноцінний, тому збій знімка — лише попередження.
    std::set<std::string> tus;
    std::string serr;
    project_tus(c.proj, tus, serr);   // про помилку compdb скаже index_cxx
    Snapshot snap(c.proj, tus, gdir);
    auto snap_failed = [&] {
        c.warnings.push_back("changes after indexing are not tracked: " + serr);
        c.say("  " + c.warnings.back());
    };
    serr.clear();
    // full, а не fresh: нове покоління з самих лише files — ще не весь проєкт, і знімка в нього нема.
    if (!snap.prepare(full, changed, serr)) snap_failed();

    // Крок 5: файли, яких нема на диску, — з усіх шарів.
    if (!full) {
        Txn t(*env, true);
        Writer w(t);
        size_t gone = 0;
        for (auto& f : changed) {
            if (file_exists(f)) continue;
            if (auto id = find_file_id(t, f)) { w.delete_file(*id); ++gone; }
        }
        w.apply_deltas();
        t.commit();
        if (gone) c.say("  removed from the Index: " + std::to_string(gone));
    }

    std::set<std::string> imported;
    if (c.proj.cxx) index_cxx(c, *env, gdir, fresh, full, changed, imported);
    if (c.proj.rust) index_rust(c, *env, full, changed, imported);
    if (c.proj.docs) index_docs(c, *env, full, changed, imported);

    // Крок 6: слова (SPEC 7.6) — для всього, що проіндексовано, і файлів text.
    std::set<std::string> words = imported;
    if (full) {
        for (auto& f : c.proj.list_text_files()) words.insert(f);
    } else {
        for (auto& f : changed)
            if (file_exists(f) && !c.proj.langs_of(f, true).empty()) words.insert(f);
    }
    c.phase("words");
    update_words(c, *env, words);
    if (c.proj.text) {
        size_t n = 0;
        for (auto& f : words) n += c.proj.is_text(f);
        set_lang(c, "text", "ok", n, "");
    }

    std::string error = c.lang_errors;
    Json::Value kinds = count_kinds(c, *env);

    if (!snap.commit(c.failed, serr)) snap_failed();

    // Крок 7. Нове покоління зі збоєм мови не заміняє старе: Index мови лишається попереднім (DR-33).
    if (fresh) {
        env.reset();
        if (!error.empty() && cur > 0) {
            auto old = Env::open(gen_dir(c.sdir, cur), c.root, false);
            if (old && old->schema_ok) {
                old.reset();
                remove_tree(gdir);
                c.say("  the new generation is dropped: the Index stays as it was");
                return error;
            }
        }
        write_current_gen(c.sdir, gen);
        remove_old_generations(c.sdir, gen);
    }
    const int64_t ended = now_ns();
    c.summary["updated"] = iso_time(ended);
    c.summary["duration"] = Json::Int64((ended - started + 999999999) / 1000000000);
    c.summary["kinds"] = kinds;
    c.summary["warnings"] = Json::Value(Json::arrayValue);
    for (auto& w : c.warnings) c.summary["warnings"].append(w);
    return error;
}

} // namespace

int run_indexer(const std::string& sdir) {
    // Корінь — каталог над State Dir (DR-69).
    if (basename_of(sdir) != ".lscode") {
        std::fprintf(stderr, "lscode-index: %s is not a State Dir of lscode (must be <root>/.lscode)\n", sdir.c_str());
        return 2;
    }
    std::string root = dirname_of(sdir);
    int lfd = ::open((sdir + "/index.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (lfd < 0) { std::perror("lscode-index: index.lock"); return 1; }

    Ctx c;
    c.root = root;
    c.sdir = sdir;
    c.summary = Json::Value(Json::objectValue);
    const Json::Value before = read_status(sdir).raw;
    if (before.isObject()) {
        for (auto k : {"updated", "duration", "kinds", "warnings"})
            if (before.isMember(k)) c.summary[k] = before[k];
        if (before["attempt"].isIntegral()) c.attempt = before["attempt"].asInt64();
    }
    int rc = 0;
    bool log_open = false;
    while (true) {
        // Крок 1: зайнято — запущений індексатор забере й наші запити (DR-12).
        if (::flock(lfd, LOCK_EX | LOCK_NB) != 0) break;
        if (!log_open) {
            int fd = ::open((sdir + "/index.log").c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); ::close(fd); }
            log_open = true;
        }
        int pass = 0;
        std::string error;
        while (true) {
            // Крок 2: забрати й злити запити.
            auto reqs = take_requests(sdir);
            if (reqs.empty()) break;
            bool full = false, find = false;
            std::set<std::string> changed;
            for (auto& r : reqs) {
                full |= r.full;
                find |= r.changed;
                for (auto& f : r.files) changed.insert(f);
            }
            ++pass;
            c.say(iso_time(now_ns()) + " requests: " + std::to_string(reqs.size()));
            std::string perr;
            if (!parse_project(root, reqs.back().project, c.proj, perr)) {
                error = perr;
                c.say("error: " + perr);
                continue;
            }
            try {
                if (find && !full && !find_changed(c, full, changed, perr)) {
                    error = perr;
                    c.say("error: " + perr);
                    continue;
                }
                if (full) changed.clear();
                else if (changed.empty()) {   // відтоді нічого не змінилося
                    c.say("nothing has changed");
                    --pass;
                    continue;
                }
                error = one_pass(c, pass, full, changed);
            } catch (const std::exception& e) {
                error = e.what();
                c.say(std::string("error: ") + e.what());
            }
        }
        if (pass > 0) {
            // Крок 9.
            ++c.attempt;
            c.set_state(error.empty() ? "idle" : "failed", error.empty() ? Json::Value() : Json::Value(error));
            write_status(sdir, c.status);
            c.say(error.empty() ? "done" : "failed: " + error);
            rc = error.empty() ? 0 : 1;
        }
        ::flock(lfd, LOCK_UN);
        // Запит міг з'явитися між останньою перевіркою і зняттям lock (DR-41).
        if (!has_requests(sdir)) break;
    }
    ::close(lfd);
    return rc;
}

} // namespace lscode
