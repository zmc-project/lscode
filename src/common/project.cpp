#include "common/project.h"
#include "common/fs.h"
#include "common/paths.h"
#include "common/text.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <functional>
#include <set>
#include <utility>
#include <dirent.h>
#include <fnmatch.h>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace lscode {

// ---------- шаблони ----------

static std::vector<std::string> split_path(const std::string& s) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= s.size()) {
        size_t e = s.find('/', start);
        if (e == std::string::npos) e = s.size();
        if (e > start) out.push_back(s.substr(start, e - start));
        start = e + 1;
    }
    return out;
}

static bool has_glob(const std::string& s) { return s.find_first_of("*?[") != std::string::npos; }

Glob::Glob(const std::string& pattern) {
    std::string p = pattern;
    if (p.rfind("./", 0) == 0) p = p.substr(2);
    while (p.size() > 1 && p.back() == '/') { dir_only_ = true; p.pop_back(); }
    bool anchored = p.find('/') != std::string::npos;   // і «/a», і «a/b» — від кореня
    segs_ = split_path(p);
    if (!anchored) segs_.insert(segs_.begin(), "**");
}

static bool match_segs(const std::vector<std::string>& p, size_t pi, const std::vector<std::string>& s, size_t si) {
    while (pi < p.size()) {
        if (p[pi] == "**") {
            while (pi + 1 < p.size() && p[pi + 1] == "**") ++pi;
            if (pi + 1 == p.size()) return si < s.size();   // «a/**» — усе під a, але не сам a
            for (size_t k = si; k <= s.size(); ++k)
                if (match_segs(p, pi + 1, s, k)) return true;
            return false;
        }
        if (si >= s.size()) return false;
        if (fnmatch(p[pi].c_str(), s[si].c_str(), 0) != 0) return false;
        ++pi;
        ++si;
    }
    return si == s.size();
}

static bool glob_match_path(const std::vector<std::string>& pat, bool dir_only, const std::vector<std::string>& segs,
                            bool is_dir) {
    // Шаблон, що збігся з каталогом-предком, покриває все під ним (.gitignore).
    for (size_t n = segs.size(); n >= 1; --n) {
        bool dir = n < segs.size() || is_dir;
        if (dir_only && !dir) continue;
        std::vector<std::string> prefix(segs.begin(), segs.begin() + long(n));
        if (match_segs(pat, 0, prefix, 0)) return true;
    }
    return false;
}

bool Glob::match(const std::string& rel, bool is_dir) const {
    return glob_match_path(segs_, dir_only_, split_path(rel), is_dir);
}

std::string Glob::base_dir() const {
    std::string out;
    for (size_t i = 0; i + 1 < segs_.size(); ++i) {
        if (has_glob(segs_[i])) break;
        out += (out.empty() ? "" : "/") + segs_[i];
    }
    return out;
}

// ---------- мови за розширенням ----------

static std::string ext_of(const std::string& path) {
    std::string b = basename_of(path);
    auto dot = b.rfind('.');
    return dot == std::string::npos || dot == 0 ? "" : b.substr(dot + 1);
}

bool is_cxx_header(const std::string& path) {
    std::string e = ext_of(path);
    return e == "h" || e == "hh" || e == "hpp" || e == "hxx" || e == "h++" || e == "H" || e == "inl" || e == "ipp" ||
           e == "tpp" || e == "tcc";
}

bool is_cxx_source(const std::string& path) {
    std::string e = ext_of(path);
    return e == "c" || e == "cc" || e == "cpp" || e == "cxx" || e == "c++" || e == "C" || e == "m" || e == "mm";
}

std::string lang_of_path(const std::string& path) {
    std::string ext = ext_of(path);
    if (ext == "c" || ext == "h") return "c";
    if (is_cxx_source(path) || is_cxx_header(path)) return "cpp";
    if (ext == "rs") return "rust";
    if (ext == "py") return "python";
    if (ext == "sh" || ext == "bash") return "bash";
    if (ext == "md") return "markdown";
    if (ext == "html" || ext == "htm") return "html";
    if (ext == "xml" || ext == "svg" || ext == "xsl") return "xml";
    return "text";
}

// ---------- Project ----------

std::string Project::rel(const std::string& path) const {
    return to_rel(root, path);
}

bool Project::excluded(const std::string& path) const {
    std::string r = rel(path);
    if (r.empty()) return false;
    if (r == ".lscode" || r.rfind(".lscode/", 0) == 0) return true;   // State Dir (SPEC 7.7, DR-69)
    for (auto& g : exclude)
        if (g.match(r)) return true;
    return false;
}

static bool match_any(const std::vector<Glob>& globs, const std::string& rel) {
    if (rel.empty()) return false;
    for (auto& g : globs)
        if (g.match(rel)) return true;
    return false;
}

bool Project::is_text(const std::string& path) const { return text && match_any(text_files, rel(path)); }

bool Project::is_docs(const std::string& path) const {
    if (!docs) return false;
    std::string e = ext_of(path);
    return (e == "md" || e == "markdown") && match_any(docs_files, rel(path));
}

bool Project::is_rust(const std::string& path) const {
    if (!rust || !is_under(path, rust_dir)) return false;
    return ext_of(path) == "rs" || basename_of(path) == "Cargo.toml";
}

std::vector<std::string> Project::langs_of(const std::string& path, bool in_compdb) const {
    std::vector<std::string> out;
    if (rel(path).empty() || excluded(path)) return out;
    if (is_rust(path)) out.push_back("rust");
    if (cxx && (in_compdb || is_cxx_header(path))) out.push_back("cxx");
    if (is_docs(path)) out.push_back("docs");
    if (is_text(path)) out.push_back("text");
    return out;
}

namespace {

struct Walker {
    const Project& p;
    std::function<bool(const std::string&)> want;
    size_t limit;
    std::vector<std::string>& out;
    std::vector<std::pair<dev_t, ino_t>> above;   // каталоги, у яких обхід зараз перебуває

    bool excluded_dir(const std::string& rel) const {
        if (rel == ".lscode") return true;   // State Dir (DR-69)
        for (auto& g : p.exclude)
            if (g.match(rel, true)) return true;
        return false;
    }

    bool full() const { return limit && out.size() >= limit; }

    void walk(const std::string& dir) {
        if (full()) return;
        struct stat ds;
        if (::stat(dir.c_str(), &ds) != 0 || !S_ISDIR(ds.st_mode)) return;
        std::pair<dev_t, ino_t> id{ds.st_dev, ds.st_ino};
        // symlink на каталог, у якому вже перебуваємо, — петля (SPEC 3.3)
        if (std::find(above.begin(), above.end(), id) != above.end()) return;
        DIR* d = opendir(dir.c_str());
        if (!d) return;
        std::vector<std::string> names;
        while (dirent* e = readdir(d)) {
            std::string n = e->d_name;
            if (n == "." || n == "..") continue;
            names.push_back(n);
        }
        closedir(d);
        above.push_back(id);
        std::sort(names.begin(), names.end());
        for (auto& n : names) {
            if (full()) break;
            std::string path = join(dir, n);
            struct stat st;
            if (::stat(path.c_str(), &st) != 0) continue;   // зокрема symlink у нікуди
            if (S_ISDIR(st.st_mode)) {
                if (!excluded_dir(p.rel(path))) walk(path);
            } else if (S_ISREG(st.st_mode)) {
                if (want(path) && !p.excluded(path)) out.push_back(path);
            }
        }
        above.pop_back();
    }
};

std::vector<std::string> list_files(const Project& p, const std::vector<Glob>& globs,
                                    const std::function<bool(const std::string&)>& want, size_t limit) {
    std::vector<std::string> out;
    std::vector<std::string> bases;
    for (auto& g : globs) bases.push_back(g.base_dir());
    std::sort(bases.begin(), bases.end());
    // каталог, вкладений в інший базовий, обходити окремо не треба
    std::vector<std::string> roots;
    for (auto& b : bases) {
        bool nested = false;
        for (auto& r : roots)
            if (r.empty() || b == r || starts_with(b, r + "/")) nested = true;
        if (!nested) roots.push_back(b);
    }
    for (auto& b : roots) {
        Walker w{p, want, limit, out, {}};
        if (!b.empty() && w.excluded_dir(b)) continue;
        // каталоги від кореня до базового — теж «над» обходом
        std::string dir = p.root;
        for (auto& seg : split_path(b)) {
            struct stat st;
            if (::stat(dir.c_str(), &st) == 0) w.above.push_back({st.st_dev, st.st_ino});
            dir = join(dir, seg);
        }
        w.walk(dir);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

} // namespace

std::vector<std::string> Project::list_text_files(size_t limit) const {
    if (!text) return {};
    return list_files(*this, text_files, [this](const std::string& f) { return is_text(f); }, limit);
}

std::vector<std::string> Project::list_docs_files(size_t limit) const {
    if (!docs) return {};
    return list_files(*this, docs_files, [this](const std::string& f) { return is_docs(f); }, limit);
}

// ---------- читання опису ----------

static bool parse_json(const std::string& data, Json::Value& v, std::string& err) {
    Json::CharReaderBuilder b;
    b["collectComments"] = false;
    b["allowComments"] = false;
    b["rejectDupKeys"] = true;
    b["failIfExtra"] = true;
    std::istringstream in(data);
    std::string e;
    if (!Json::parseFromStream(b, in, &v, &e)) {
        err = trim(e);
        return false;
    }
    return true;
}

static bool string_list(const Json::Value& v, const std::string& key, std::vector<std::string>& out, std::string& err) {
    if (!v.isArray()) { err = key + ": must be an array of strings"; return false; }
    for (auto& e : v) {
        if (!e.isString() || e.asString().empty()) { err = key + ": must be an array of non-empty strings"; return false; }
        out.push_back(e.asString());
    }
    return true;
}

static bool only_keys(const Json::Value& obj, const std::string& where, std::initializer_list<const char*> allowed,
                      std::string& err) {
    for (auto& k : obj.getMemberNames()) {
        bool ok = false;
        for (auto a : allowed) ok |= k == a;
        if (!ok) { err = "unknown key \"" + (where.empty() ? k : where + "." + k) + "\""; return false; }
    }
    return true;
}

// Шлях чи шаблон опису лежить у межах кореня (DR-78).
static bool inside_root(const std::string& root, const std::string& v, const std::string& key, bool pattern,
                        std::string& err) {
    // «/» на початку шаблона — корінь проєкту, як у .gitignore; абсолютний шлях у шаблоні видно за самим коренем
    if (pattern ? is_under(v, root) && root != "/" : v[0] == '/') {
        err = key + ": absolute path " + v + "; use a path relative to the project root, and a symlink in the project "
              "for anything outside it";
        return false;
    }
    int depth = 0;
    for (auto& seg : split_path(v)) {
        if (seg == "..") --depth;
        else if (seg != ".") ++depth;
        if (depth < 0) {
            err = key + ": " + v + " leads outside the project root; make a symlink in the project instead";
            return false;
        }
    }
    return true;
}

static bool existing_file(const std::string& root, const Json::Value& v, const std::string& key, std::string& out,
                          std::string& err) {
    if (!v.isString() || v.asString().empty()) { err = key + ": must be a non-empty string"; return false; }
    if (!inside_root(root, v.asString(), key, false, err)) return false;
    std::string p = lexically_normal(join(root, v.asString()));
    FileStat st = stat_file(p);
    if (!st.exists) { err = key + ": no such file: " + v.asString(); return false; }
    if (!st.regular) { err = key + ": not a file: " + v.asString(); return false; }
    out = p;
    return true;
}

static bool pattern_list(const std::string& root, const Json::Value& v, const std::string& key, std::vector<Glob>& out,
                         std::string& err) {
    std::vector<std::string> pats;
    if (!string_list(v, key, pats, err)) return false;
    for (auto& p : pats) {
        if (!inside_root(root, p, key, true, err)) return false;
        out.emplace_back(p);
    }
    return true;
}

bool parse_project(const std::string& root, const Json::Value& v, Project& out, std::string& err) {
    std::string e;
    auto fail = [&](const std::string& m) { err = std::string(PROJECT_FILE) + ": " + m; return false; };
    out = Project{};
    out.root = root;
    out.raw = v;
    if (!v.isObject()) return fail("must be a JSON object");
    for (auto& k : v.getMemberNames())
        if (k == "python" || k == "bash" || k == "html")
            return fail("\"" + k + "\" is not supported by this version of lscode (supported: rust, cxx, docs, text)");
    if (!only_keys(v, "", {"version", "rust", "cxx", "docs", "text", "exclude"}, e)) return fail(e);
    if (!v.isMember("version")) return fail("missing key \"version\"");
    if (!v["version"].isIntegral() || v["version"].asLargestInt() != 1)
        return fail("unknown version " + Json::writeString(Json::StreamWriterBuilder(), v["version"]) +
                    " (this version of lscode knows only 1)");

    if (v.isMember("exclude")) {
        if (!pattern_list(root, v["exclude"], "exclude", out.exclude, e)) return fail(e);
    }
    if (v.isMember("rust")) {
        const Json::Value& r = v["rust"];
        if (!r.isObject()) return fail("rust: must be an object");
        if (!only_keys(r, "rust", {"cargo", "vendored"}, e)) return fail(e);
        if (!r.isMember("cargo")) return fail("rust: missing key \"cargo\"");
        if (!existing_file(root, r["cargo"], "rust.cargo", out.rust_cargo, e)) return fail(e);
        if (r.isMember("vendored")) {
            if (!r["vendored"].isBool()) return fail("rust.vendored: must be true or false");
            out.rust_vendored = r["vendored"].asBool();
        }
        out.rust_dir = dirname_of(out.rust_cargo);
        out.rust = true;
    }
    if (v.isMember("cxx")) {
        const Json::Value& c = v["cxx"];
        if (!c.isObject()) return fail("cxx: must be an object");
        if (!only_keys(c, "cxx", {"compdb"}, e)) return fail(e);
        if (!c.isMember("compdb")) return fail("cxx: missing key \"compdb\"");
        if (!existing_file(root, c["compdb"], "cxx.compdb", out.cxx_compdb, e)) return fail(e);
        out.cxx = true;
    }
    auto files = [&](const char* kind, std::vector<Glob>& globs) {
        const Json::Value& t = v[kind];
        std::string key = std::string(kind) + ".files";
        if (!t.isObject()) { e = std::string(kind) + ": must be an object"; return false; }
        if (!only_keys(t, kind, {"files"}, e)) return false;
        if (!t.isMember("files")) { e = std::string(kind) + ": missing key \"files\""; return false; }
        if (!pattern_list(root, t["files"], key, globs, e)) return false;
        if (globs.empty()) { e = key + ": empty list"; return false; }
        return true;
    };
    if (v.isMember("docs")) {
        if (!files("docs", out.docs_files)) return fail(e);
        out.docs = true;
        if (out.list_docs_files(1).empty()) return fail("docs.files: the patterns match no Markdown files");
    }
    if (v.isMember("text")) {
        if (!files("text", out.text_files)) return fail(e);
        out.text = true;
        if (out.list_text_files(1).empty()) return fail("text.files: the patterns match no files");
    }
    if (!out.rust && !out.cxx && !out.docs && !out.text) return fail("nothing to index (add rust, cxx or docs)");
    return true;
}

bool load_project(const std::string& root, Project& out, std::string& err) {
    std::string path = join(root, PROJECT_FILE);
    auto data = read_file(path);
    if (!data) {
        err = file_exists(path) ? std::string(PROJECT_FILE) + ": cannot be read" : "no project description: " + path + " does not exist";
        return false;
    }
    Json::Value v;
    std::string e;
    if (!parse_json(*data, v, e)) { err = std::string(PROJECT_FILE) + ": not valid JSON: " + e; return false; }
    return parse_project(root, v, out, err);
}

// ---------- compdb ----------

std::vector<std::string> split_command(const std::string& cmd) {
    std::vector<std::string> out;
    std::string cur;
    bool have = false;
    char quote = 0;
    for (size_t i = 0; i < cmd.size(); ++i) {
        char c = cmd[i];
        if (quote == '\'') {
            if (c == '\'') quote = 0;
            else cur.push_back(c);
        } else if (quote == '"') {
            if (c == '"') quote = 0;
            else if (c == '\\' && i + 1 < cmd.size() && (cmd[i + 1] == '"' || cmd[i + 1] == '\\' || cmd[i + 1] == '$'))
                cur.push_back(cmd[++i]);
            else cur.push_back(c);
        } else if (c == '\'' || c == '"') {
            quote = c;
            have = true;
        } else if (c == '\\' && i + 1 < cmd.size()) {
            cur.push_back(cmd[++i]);
            have = true;
        } else if (c == ' ' || c == '\t' || c == '\n') {
            if (have || !cur.empty()) out.push_back(cur);
            cur.clear();
            have = false;
        } else {
            cur.push_back(c);
        }
    }
    if (have || !cur.empty()) out.push_back(cur);
    return out;
}

static std::string shown(const std::string& root, const std::string& path) {
    std::string r = to_rel(root, path);
    return r.empty() ? path : r;
}

bool read_compdb(const std::string& root, const std::string& path, std::vector<CompdbEntry>& out, std::string& err) {
    const std::string where = "cxx.compdb: " + shown(root, path);
    auto data = read_file(path);
    if (!data) { err = where + " cannot be read"; return false; }
    Json::Value v;
    std::string e;
    if (!parse_json(*data, v, e)) { err = where + " is not valid JSON: " + e; return false; }
    if (!v.isArray()) { err = where + " must be a JSON array"; return false; }
    for (Json::ArrayIndex i = 0; i < v.size(); ++i) {
        const Json::Value& x = v[i];
        auto bad = [&](const std::string& m) {
            err = where + ", entry " + std::to_string(i) + ": " + m;
            return false;
        };
        if (!x.isObject() || !x["directory"].isString() || !x["file"].isString())
            return bad("\"directory\" and \"file\" are required");
        CompdbEntry c;
        c.directory = x["directory"].asString();
        c.file = lexically_normal(join(c.directory, x["file"].asString()));
        if (std::string p = project_path(root, c.file); !p.empty()) c.file = p;
        if (std::string r = real_path(c.file); is_under(r, root)) c.file = r;
        if (x["arguments"].isArray()) {
            for (auto& a : x["arguments"]) c.args.push_back(a.asString());
        } else if (x["command"].isString()) {
            c.args = split_command(x["command"].asString());
        } else {
            return bad("\"arguments\" or \"command\" is required");
        }
        if (c.args.empty()) return bad("empty command");
        c.raw = x;
        out.push_back(std::move(c));
    }
    return true;
}

std::vector<std::string> CompdbFiles::warnings() const {
    std::vector<std::string> out;
    auto add = [&](const std::vector<std::string>& files, const std::string& what) {
        if (files.empty()) return;
        std::string s = "cxx.compdb: " + std::to_string(files.size()) + " of " + std::to_string(total()) + " files " +
                        what + ": ";
        for (size_t i = 0; i < files.size() && i < 3; ++i) s += (i ? ", " : "") + shown(root, files[i]);
        out.push_back(files.size() > 3 ? s + ", …" : s);
    };
    add(missing, "are missing");
    add(no_dir, "are skipped, there is no build directory " + dir);
    add(linked, "are skipped, they are outside the project behind a symlink");
    return out;
}

bool usable_compdb(const Project& p, const std::vector<CompdbEntry>& entries, CompdbFiles& out, std::string& err) {
    out = CompdbFiles{};
    out.root = p.root;
    std::set<std::string> seen;
    for (auto& e : entries) {
        if (p.excluded(e.file) || !seen.insert(e.file).second) continue;
        if (!stat_file(e.file).regular) out.missing.push_back(e.file);
        else if (p.rel(e.file).empty()) out.outside.push_back(e.file);
        else if (!is_under(real_path(e.file), p.root)) out.linked.push_back(e.file);
        else if (!stat_file(e.directory).exists) {
            if (out.dir.empty()) out.dir = e.directory;
            out.no_dir.push_back(e.file);
        }
        else out.tus.push_back(&e);
    }
    if (!out.tus.empty()) return true;

    const std::string where = "cxx.compdb: " + shown(p.root, p.cxx_compdb);
    const std::string again = "; regenerate it with the project's build system";
    if (out.total() == 0) {
        err = where + (entries.empty() ? " lists no files" + again : " lists only files that \"exclude\" leaves out");
        return false;
    }
    std::string n = std::to_string(out.total());
    if (!out.no_dir.empty()) {
        err = where + " is out of date: none of its " + n + " files can be compiled, there is no directory " + out.dir + again;
        return false;
    }
    if (!out.linked.empty()) {
        err = where + ": none of its " + n + " files can be indexed: " + shown(p.root, out.linked.front()) +
              " is outside the project behind a symlink, and scip-clang skips such files";
        return false;
    }
    if (out.missing.empty()) {
        err = where + " belongs to another directory: none of its " + n + " files is in the project, they are in " +
              dirname_of(out.outside.front()) + again;
        return false;
    }
    // найвищий каталог, якого нема, — саме він і пояснює, що сталося
    std::string gone;
    for (std::string d = dirname_of(out.missing.front()); d.size() > 1 && !stat_file(d).exists; d = dirname_of(d)) gone = d;
    err = where + " is out of date: none of its " + n + " files exists" + (out.outside.empty() ? "" : " in the project") +
          (gone.empty() ? ", for example " + out.missing.front() : ", there is no directory " + gone) + again;
    return false;
}

// ---------- запити ----------

bool project_tus(const Project& p, std::set<std::string>& out, std::string& err) {
    out.clear();
    if (!p.cxx) return true;
    std::vector<CompdbEntry> entries;
    CompdbFiles usable;
    if (!read_compdb(p.root, p.cxx_compdb, entries, err) || !usable_compdb(p, entries, usable, err)) return false;
    for (auto* e : usable.tus) out.insert(e->file);
    return true;
}

bool write_request(const std::string& sdir, const Request& r, std::string& err) {
    static std::atomic<int> seq{0};
    std::string dir = sdir + "/requests";
    make_dirs(dir);
    char name[96];
    std::snprintf(name, sizeof name, "%020lld-%d-%d.json", (long long)now_ns(), int(getpid()), seq++);
    Json::Value v;
    v["project"] = r.project;
    if (r.changed) {
        v["changed"] = true;
    } else if (!r.full) {
        v["files"] = Json::Value(Json::arrayValue);
        for (auto& f : r.files) v["files"].append(f);
    }
    Json::StreamWriterBuilder w;
    w["indentation"] = "";
    if (!write_file_atomic(dir + "/" + name, Json::writeString(w, v) + "\n")) {
        err = "cannot write the request to " + dir;
        return false;
    }
    return true;
}

static std::vector<std::string> request_names(const std::string& dir) {
    std::vector<std::string> names;
    DIR* d = opendir(dir.c_str());
    if (!d) return names;
    while (dirent* e = readdir(d)) {
        std::string n = e->d_name;
        if (ends_with(n, ".json")) names.push_back(n);   // *.json.tmp.<pid> — ще пишеться
    }
    closedir(d);
    std::sort(names.begin(), names.end());
    return names;
}

bool has_requests(const std::string& sdir) { return !request_names(sdir + "/requests").empty(); }

std::vector<Request> take_requests(const std::string& sdir) {
    std::string dir = sdir + "/requests";
    std::vector<Request> out;
    for (auto& n : request_names(dir)) {
        std::string p = dir + "/" + n;
        auto data = read_file(p);
        ::unlink(p.c_str());
        if (!data) continue;
        Json::Value v;
        std::string e;
        if (!parse_json(*data, v, e) || !v.isObject()) continue;
        Request r;
        r.project = v["project"];
        r.changed = v["changed"].isBool() && v["changed"].asBool();
        r.full = !r.changed && !v.isMember("files");
        for (auto& f : v["files"]) r.files.push_back(f.asString());
        out.push_back(std::move(r));
    }
    return out;
}

} // namespace lscode
