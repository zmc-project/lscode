#include "indexer/cxx.h"
#include "common/fs.h"
#include "common/paths.h"
#include "common/text.h"
#include "common/tools.h"
#include "common/symbol.h"

#include <algorithm>
#include <atomic>
#include <json/json.h>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>

namespace lscode {

CxxDeps CxxDeps::load(const std::string& path, const std::string& root) {
    CxxDeps d;
    auto data = read_file(path);
    if (!data) return d;
    Json::CharReaderBuilder b;
    Json::Value v;
    std::string err;
    std::istringstream in(*data);
    if (!Json::parseFromStream(b, in, &v, &err) || !v.isObject()) return d;
    for (auto& tu : v.getMemberNames()) {
        auto& list = d.tu[from_rel(root, tu)];
        for (auto& h : v[tu]) list.push_back(from_rel(root, h.asString()));
    }
    d.known = true;
    return d;
}

bool CxxDeps::save(const std::string& path, const std::string& root) const {
    Json::Value v(Json::objectValue);
    for (auto& [tu, hs] : tu) {
        Json::Value a(Json::arrayValue);
        for (auto& h : hs) a.append(to_rel(root, h));
        v[to_rel(root, tu)] = a;
    }
    Json::StreamWriterBuilder w;
    w["indentation"] = "";
    return write_file_atomic(path, Json::writeString(w, v) + "\n");
}

std::set<std::string> CxxDeps::includers(const std::string& header) const {
    std::set<std::string> out;
    for (auto& [t, hs] : tu)
        for (auto& h : hs)
            if (h == header) { out.insert(t); break; }
    return out;
}

// Команда препроцесора: та сама, що в compdb, без виходу й прапорців залежностей, з -MM -MG.
static std::vector<std::string> deps_command(const CompdbEntry& e) {
    std::vector<std::string> a;
    std::string cc = e.args[0];
    if (cc.find('/') != std::string::npos) cc = join(e.directory, cc);
    else cc = which(cc);
    if (cc.empty()) return a;
    a.push_back(cc);
    for (size_t i = 1; i < e.args.size(); ++i) {
        const std::string& s = e.args[i];
        if (s == "-o" || s == "-MF" || s == "-MT" || s == "-MQ") { ++i; continue; }
        if (s == "-c" || s == "-S" || s == "-E" || s == "-M" || s == "-MM" || s == "-MD" || s == "-MMD" ||
            s == "-MP" || s == "-MG")
            continue;
        if ((starts_with(s, "-o") || starts_with(s, "-MF") || starts_with(s, "-MT") || starts_with(s, "-MQ")) &&
            s.size() > 3)
            continue;
        a.push_back(s);
    }
    a.push_back("-MM");
    a.push_back("-MG");
    a.push_back("-w");
    return a;
}

// Правило make: «ціль: залежність залежність \ ...».
static std::vector<std::string> parse_make_rule(const std::string& out) {
    std::string s;
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i] == '\\' && i + 1 < out.size() && out[i + 1] == '\n') { s.push_back(' '); ++i; continue; }
        s.push_back(out[i]);
    }
    size_t colon = std::string::npos;
    for (size_t i = 0; i < s.size(); ++i)
        if (s[i] == ':' && (i + 1 == s.size() || s[i + 1] == ' ' || s[i + 1] == '\n')) { colon = i; break; }
    std::vector<std::string> deps;
    if (colon == std::string::npos) return deps;
    std::string cur;
    for (size_t i = colon + 1; i < s.size(); ++i) {
        char c = s[i];
        if (c == '\\' && i + 1 < s.size() && s[i + 1] == ' ') { cur.push_back(' '); ++i; }
        else if (c == '$' && i + 1 < s.size() && s[i + 1] == '$') { cur.push_back('$'); ++i; }
        else if (c == ' ' || c == '\n' || c == '\t' || c == '\r') {
            if (!cur.empty()) deps.push_back(cur);
            cur.clear();
        } else cur.push_back(c);
    }
    if (!cur.empty()) deps.push_back(cur);
    return deps;
}

std::optional<std::vector<std::string>> tu_headers(const CompdbEntry& e, const std::string& root) {
    auto cmd = deps_command(e);
    if (cmd.empty()) return std::nullopt;
    std::string out;
    if (!run_capture(cmd, e.directory, out)) return std::nullopt;
    std::vector<std::string> hs;
    for (auto& d : parse_make_rule(out)) {
        std::string p = real_path(join(e.directory, d));   // як scip-clang (SPEC 7.2)
        if (p == e.file || !is_under(p, root)) continue;
        hs.push_back(p);
    }
    std::sort(hs.begin(), hs.end());
    hs.erase(std::unique(hs.begin(), hs.end()), hs.end());
    return hs;
}

void compute_deps(const std::vector<const CompdbEntry*>& tus, const std::string& root, CxxDeps& deps, int jobs) {
    std::atomic<size_t> next{0};
    std::mutex mu;
    auto work = [&] {
        while (true) {
            size_t i = next++;
            if (i >= tus.size()) return;
            auto hs = tu_headers(*tus[i], root);
            std::lock_guard<std::mutex> lk(mu);
            deps.tu[tus[i]->file] = hs ? std::move(*hs) : std::vector<std::string>{};
        }
    };
    std::vector<std::thread> th;
    for (int k = 0; k < std::max(1, jobs); ++k) th.emplace_back(work);
    for (auto& t : th) t.join();
    deps.known = true;
}

bool write_compdb(const std::string& path, const std::vector<const CompdbEntry*>& tus) {
    Json::Value v(Json::arrayValue);
    for (auto* e : tus) v.append(e->raw);
    Json::StreamWriterBuilder w;
    w["indentation"] = " ";
    return write_file_atomic(path, Json::writeString(w, v) + "\n");
}

// ---------- DR-71: C-зв'язування в C++ ----------

namespace {

bool ident_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
bool ident_char(char c) { return ident_start(c) || (c >= '0' && c <= '9'); }

// Ідентифікатори коду C/C++ з позиціями: поза коментарями, рядками, символьними літералами й рядками
// препроцесора; без тих, що стоять після `.`, `->`, `::` (лексично, SPEC 7.2).
struct Ident {
    uint32_t line, col;
    std::string name;
};

std::vector<Ident> code_idents(const std::vector<std::string>& lines) {
    std::vector<Ident> out;
    bool block = false, pp = false;
    std::string raw;   // роздільник сирого рядка, що триває: `)delim"`
    bool in_raw = false;
    for (uint32_t l = 0; l < lines.size(); ++l) {
        const std::string& s = lines[l];
        size_t n = s.size();
        while (n > 0 && s[n - 1] == '\r') --n;
        size_t i = 0;
        if (pp) {   // продовження рядка препроцесора
            pp = n > 0 && s[n - 1] == '\\';
            continue;
        }
        if (!block && !in_raw) {
            size_t k = 0;
            while (k < n && (s[k] == ' ' || s[k] == '\t')) ++k;
            if (k < n && s[k] == '#') {
                pp = n > 0 && s[n - 1] == '\\';
                continue;
            }
        }
        // останній значущий токен перед ідентифікатором: '.', '>' від `->`, ':' від `::`
        char prev = 0, prev2 = 0;
        while (i < n) {
            char c = s[i];
            if (in_raw) {
                auto e = s.find(raw, i);
                if (e == std::string::npos || e >= n) { i = n; break; }
                i = e + raw.size();
                in_raw = false;
                prev = '"';
                continue;
            }
            if (block) {
                auto e = s.find("*/", i);
                if (e == std::string::npos || e >= n) { i = n; break; }
                i = e + 2;
                block = false;
                continue;
            }
            if (c == '/' && i + 1 < n && s[i + 1] == '/') break;
            if (c == '/' && i + 1 < n && s[i + 1] == '*') { block = true; i += 2; continue; }
            if (c == '"') {
                size_t j = i + 1;
                while (j < n && s[j] != '"') j += s[j] == '\\' ? 2 : 1;
                i = std::min(j + 1, n);
                prev2 = prev;
                prev = '"';
                continue;
            }
            if (c == '\'') {
                size_t j = i + 1;
                while (j < n && s[j] != '\'') j += s[j] == '\\' ? 2 : 1;
                i = std::min(j + 1, n);
                prev2 = prev;
                prev = '\'';
                continue;
            }
            if (c >= '0' && c <= '9') {   // число, зокрема з роздільником 1'000 і суфіксами
                while (i < n && (ident_char(s[i]) || s[i] == '.' || s[i] == '\'')) ++i;
                prev2 = prev;
                prev = '0';
                continue;
            }
            if (ident_start(c)) {
                size_t j = i;
                while (j < n && ident_char(s[j])) ++j;
                std::string name = s.substr(i, j - i);
                // сирий рядок: R"delim(…)delim", також LR, uR, UR, u8R
                if (j < n && s[j] == '"' && !name.empty() && name.back() == 'R' &&
                    (name == "R" || name == "LR" || name == "uR" || name == "UR" || name == "u8R")) {
                    auto open = s.find('(', j);
                    if (open != std::string::npos && open < n) {
                        raw = ")" + s.substr(j + 1, open - j - 1) + "\"";
                        in_raw = true;
                        i = open + 1;
                        continue;
                    }
                }
                bool member = prev == '.' || (prev == '>' && prev2 == '-') || (prev == ':' && prev2 == ':');
                if (!member) out.push_back({l, uint32_t(i), std::move(name)});
                i = j;
                prev2 = prev;
                prev = 'a';
                continue;
            }
            if (c != ' ' && c != '\t') {
                prev2 = prev;
                prev = c;
                // `->`, `::` — два символи поспіль
            }
            ++i;
        }
    }
    return out;
}

} // namespace

bool is_c_unit(const std::string& path) { return ends_with(path, ".c"); }

size_t link_c_names(Writer& w, const std::vector<std::string>& paths, const std::set<std::string>& c_files) {
    Txn& t = w.txn();
    std::unordered_map<uint32_t, bool> c_file;
    auto is_c_file = [&](uint32_t f) {
        auto it = c_file.find(f);
        if (it != c_file.end()) return it->second;
        auto r = get_file(t, f);
        return c_file[f] = r && c_files.count(r->path);
    };
    // ім'я → символ: рівно один глобальний символ scip-clang з входженням у файлі одиниці C (0 — нема чи кілька)
    std::unordered_map<std::string, uint64_t> cand;
    auto lookup = [&](const std::string& name) -> uint64_t {
        auto it = cand.find(name);
        if (it != cand.end()) return it->second;
        std::string lower = fold_lower(name);
        uint64_t found = 0;
        int count = 0;
        names_prefix(t, DB_NAMES, lower, 1000, [&](std::string_view nm, uint64_t id, uint32_t) {
            if (nm != lower) return false;
            auto s = get_sym(t, id);
            if (!s || s->name != name) return true;
            auto p = parse_symbol(s->scip);
            if (!p || p->local || p->desc.size() != 1 || !starts_with(p->prefix, "cxx ")) return true;
            char suf = p->desc[0].suffix;
            if (suf != 'm' && suf != '#' && suf != '.') return true;
            for (auto& r : refs_of(t, id))
                if (is_c_file(r.file)) { ++count; found = id; break; }
            return true;
        });
        return cand[name] = count == 1 ? found : 0;
    };

    size_t added = 0;
    for (auto& path : paths) {
        if (is_c_unit(path)) continue;   // одиниці C scip-clang описує повністю
        auto fid = find_file_id(t, path);
        if (!fid) continue;
        auto text = read_file(path);
        if (!text) continue;
        auto lines = split_lines(*text);
        uint32_t cur_line = UINT32_MAX;
        std::vector<Occ> occs;
        for (auto& id : code_idents(lines)) {
            uint64_t sym = lookup(id.name);
            if (!sym) continue;
            if (id.line != cur_line) { occs = occ_on_line(t, *fid, id.line); cur_line = id.line; }
            bool covered = false;
            for (auto& o : occs)
                if (o.col <= id.col && (o.end_line > id.line || id.col < o.end_col)) { covered = true; break; }
            if (covered) continue;
            w.add_occ(*fid, Occ{id.line, id.col, id.line, uint32_t(id.col + id.name.size()), 0, sym});
            ++added;
        }
    }
    return added;
}

} // namespace lscode
