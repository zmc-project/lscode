#include "common/snapshot.h"
#include "common/fs.h"
#include "common/paths.h"
#include "common/text.h"
#include "common/tools.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

extern char** environ;

namespace lscode {
namespace {

std::vector<std::string> split_z(const std::string& s) {
    std::vector<std::string> out;
    size_t b = 0, e;
    while ((e = s.find('\0', b)) != std::string::npos) {
        if (e > b) out.push_back(s.substr(b, e - b));
        b = e + 1;
    }
    return out;
}

// Звичайний файл, до якого git дійде: ні сам шлях, ні каталоги над ним — не symlink. Інакше update-index
// завершується помилкою «beyond a symbolic link» і не записує нічого.
bool plain_file(const std::string& path) {
    struct stat st;
    return ::lstat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && ::access(path.c_str(), R_OK) == 0 &&
           real_path(path) == path;
}

uint64_t count_lines(const std::string& path) {
    auto text = read_file(path);
    if (!text || text->empty()) return 0;
    return uint64_t(std::count(text->begin(), text->end(), '\n')) + (text->back() != '\n');
}

// Копія з тим самим mtime: за часом index git вирішує, чи вірити часу файлів у ньому. З новішим часом правка
// в ту саму секунду, що й попередній знімок, лишилася б непоміченою.
bool copy_index(const std::string& from, const std::string& to) {
    std::error_code ec;
    std::filesystem::copy_file(from, to, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) return false;
    struct stat st;
    if (::stat(from.c_str(), &st) != 0) return false;
    struct timespec ts[2] = {st.st_atim, st.st_mtim};
    return ::utimensat(AT_FDCWD, to.c_str(), ts, 0) == 0;
}

} // namespace

Snapshot::Snapshot(const Project& p, std::set<std::string> tus, const std::string& gen_dir)
    : p_(p), tus_(std::move(tus)), dir_(gen_dir + "/snapshot"), index_(dir_ + "/index"), next_(dir_ + "/index.new") {}

bool Snapshot::git(const std::vector<std::string>& args, const std::string& index, const std::string* in,
                   std::string& out, std::string& err) const {
    std::string exe = which("git");
    if (exe.empty()) { err = GIT_INSTALL; return false; }
    // Налаштування користувача й успадковані GIT_* (клієнт міг запуститися з git hook) міняли б результат.
    std::vector<std::string> env;
    for (char** e = environ; *e; ++e)
        if (!starts_with(*e, "GIT_") && !starts_with(*e, "LC_ALL=")) env.push_back(*e);
    for (const char* e : {"LC_ALL=C", "GIT_CONFIG_NOSYSTEM=1", "GIT_CONFIG_GLOBAL=/dev/null",
                          "GIT_OPTIONAL_LOCKS=0"})   // git diff інакше переписав би index, а сервер лише читає
        env.push_back(e);
    env.push_back("GIT_DIR=" + dir_);
    if (args[0] != "init") env.push_back("GIT_WORK_TREE=" + p_.root);   // init --bare з ним — помилка
    env.push_back("GIT_INDEX_FILE=" + index);
    std::vector<std::string> argv = {exe, "-c", "core.fileMode=false", "-c", "core.excludesFile=/dev/null",
                                     "-c", "core.attributesFile=/dev/null"};
    argv.insert(argv.end(), args.begin(), args.end());
    // stderr git — у index.log індексатора чи в stderr сервера: з коду виходу причини не видно.
    if (run_capture(argv, p_.root, out, in, &env, true)) return true;
    err = "git " + args[0] + " failed";
    return false;
}

bool Snapshot::covered(const std::string& path) const { return !p_.langs_of(path, tus_.count(path) > 0).empty(); }

bool Snapshot::known() const {
    if (!file_exists(index_)) return false;
    auto data = read_file(dir_ + "/project.json");
    if (!data) return false;
    Json::Value v;
    std::string e;
    std::istringstream in(*data);
    return Json::parseFromStream(Json::CharReaderBuilder{}, in, &v, &e) && v == p_.raw;
}

bool Snapshot::untracked(const std::string& index, std::vector<std::string>& out, std::string& err) const {
    std::string names;
    if (!git({"ls-files", "-z", "--others", "--exclude-standard"}, index, nullptr, names, err)) return false;
    for (auto& rel : split_z(names)) {
        if (rel.back() == '/') continue;   // вкладений репозиторій: git усередину не заходить
        std::string path = join(p_.root, rel);
        if (covered(path) && plain_file(path)) out.push_back(path);
    }
    return true;
}

bool Snapshot::changes(Changes& out, std::string& err) const {
    out = {};
    if (!known()) return true;
    std::string stat;
    if (!git({"diff", "--numstat", "-z", "--no-renames"}, index_, nullptr,
             stat, err))
        return false;
    for (auto& rec : split_z(stat)) {   // <додано>\t<видалено>\t<шлях>
        size_t a = rec.find('\t'), b = a == std::string::npos ? a : rec.find('\t', a + 1);
        if (b == std::string::npos) continue;
        std::string path = join(p_.root, rec.substr(b + 1));
        // TU, якої вже нема в compdb. Видалений файл рахується завжди: у знімку лише файли покриття.
        if (file_exists(path) && !covered(path)) continue;
        out.lines += std::strtoull(rec.c_str(), nullptr, 10) + std::strtoull(rec.c_str() + a + 1, nullptr, 10);
        out.files.push_back(path);
    }
    std::vector<std::string> fresh;
    if (!untracked(index_, fresh, err)) return false;
    for (auto& f : fresh) {
        out.lines += count_lines(f);
        out.files.push_back(f);
    }
    out.known = true;
    return true;
}

bool Snapshot::prepare(bool full, const std::set<std::string>& files, std::string& err) {
    prepared_ = false;
    full_ = full;
    pass_.clear();
    std::string out;
    std::vector<std::string> add, gone;
    // Лишився від убитого індексатора; пише лише той, хто тримає index.lock, тож чужим він бути не може.
    std::remove((next_ + ".lock").c_str());
    if (full) {
        remove_tree(dir_);
        if (!git({"init", "-q", "--bare", "--template=", dir_}, next_, nullptr, out, err)) return false;
        // Перекриває .gitattributes проєкту: вміст — як на диску, рядки рахуються і в «binary» (git diff --text
        // на --numstat не діє).
        make_dirs(dir_ + "/info");
        if (!write_file_atomic(dir_ + "/info/attributes", "* diff -text !eol !filter !ident !working-tree-encoding\n")) {
            err = "cannot write " + dir_ + "/info/attributes";
            return false;
        }
        if (!untracked(next_, add, err)) return false;
    } else {
        if (!known()) return true;   // оновлювати нема чого: знімок з'явиться з індексацією всього проєкту
        if (!copy_index(index_, next_)) { err = "cannot write " + next_; return false; }
        std::set<std::string> have;
        if (!git({"ls-files", "-z"}, next_, nullptr, out, err)) return false;
        for (auto& rel : split_z(out)) have.insert(join(p_.root, rel));
        std::vector<std::string> fresh;
        if (!untracked(next_, fresh, err)) return false;
        std::set<std::string> on_disk(fresh.begin(), fresh.end());
        for (auto& f : files) {
            if (on_disk.count(f) || (have.count(f) && plain_file(f))) add.push_back(f);
            else if (have.count(f)) gone.push_back(f);
        }
    }
    auto feed = [&](const std::vector<std::string>& paths, std::vector<std::string> args) {
        std::string in;
        for (auto& f : paths) (in += p_.rel(f)) += '\0';
        pass_.insert(paths.begin(), paths.end());
        return git(args, next_, &in, out, err);
    };
    if (!feed(add, {"update-index", "--add", "--remove", "--replace", "-z", "--stdin"})) return false;
    if (!gone.empty() && !feed(gone, {"update-index", "--force-remove", "-z", "--stdin"})) return false;
    prepared_ = true;
    return true;
}

bool Snapshot::commit(const std::set<std::string>& failed, std::string& err) {
    if (!prepared_) return true;
    prepared_ = false;
    std::set<std::string> back;   // не проіндексовано: повернути попередній запис знімка
    if (!failed.empty())
        for (auto& f : pass_)
            for (auto& l : p_.langs_of(f, tus_.count(f) > 0))
                if (failed.count(l)) back.insert(p_.rel(f));
    if (!back.empty()) {
        std::map<std::string, std::string> old;   // шлях → запис `<mode> <sha> <stage>\t<шлях>`
        std::string out, in;
        if (!full_) {
            if (!git({"ls-files", "-s", "-z"}, index_, nullptr, out, err)) return false;
            for (auto& rec : split_z(out)) old[rec.substr(rec.find('\t') + 1)] = rec;
        }
        for (auto& f : back) {
            auto it = old.find(f);
            in += it != old.end() ? it->second : "0 " + std::string(40, '0') + "\t" + f;   // режим 0 — прибрати
            in += '\0';
        }
        if (!git({"update-index", "-z", "--index-info"}, next_, &in, out, err)) return false;
    }
    if (full_) {
        Json::StreamWriterBuilder w;
        w["indentation"] = "";
        if (!write_file_atomic(dir_ + "/project.json", Json::writeString(w, p_.raw) + "\n")) {
            err = "cannot write " + dir_ + "/project.json";
            return false;
        }
    }
    if (std::rename(next_.c_str(), index_.c_str()) != 0) { err = "cannot write " + index_; return false; }
    return true;
}

} // namespace lscode
