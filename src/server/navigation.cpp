// Navigation (SPEC 10.4): definition, references, hover, implementation, workspace symbol.
#include "server/server.h"
#include "common/symbol.h"
#include "common/fs.h"
#include "common/text.h"

#include <algorithm>
#include <cstring>
#include <set>
#include <tuple>
#include <optional>

namespace lscode {

namespace {

int lsp_symbol_kind(uint8_t k) {
    switch (k) {
    case K_NAMESPACE: return 3;
    case K_MODULE: return 2;
    case K_TYPE: return 5;
    case K_INTERFACE: return 11;
    case K_FUNCTION: return 12;
    case K_METHOD: return 6;
    case K_FIELD: return 8;
    case K_VARIABLE: return 13;
    case K_CONSTANT: return 14;
    case K_ENUM_MEMBER: return 22;
    case K_MACRO: return 12;
    case K_PARAMETER: return 13;
    case K_TYPE_PARAM: return 26;
    case K_HEADING: return 15;
    default: return 13;
    }
}

std::string code_fence_lang(const std::string& path) {
    std::string l = lang_of_file(path);
    return l == "text" ? "" : l;
}

} // namespace

std::string bare_type(std::string t) {
    // прибрати посилання, вказівники, кваліфікатори, generics, шлях
    auto strip_word = [&](const char* w) {
        size_t n = std::strlen(w);
        size_t p;
        while ((p = t.find(w)) != std::string::npos) t.erase(p, n);
    };
    for (auto w : {"const ", "volatile ", "mut ", "dyn ", "impl ", "struct ", "class ", "enum ", "typename ",
                   "unsigned "})
        strip_word(w);
    auto lt = t.find('<');
    if (lt != std::string::npos) t.erase(lt);
    auto lb = t.find('[');
    if (lb != std::string::npos) t.erase(lb);
    std::string out;
    for (char c : t) if (c != '&' && c != '*' && c != ' ' && c != '\'' && c != '(' && c != ')') out.push_back(c);
    auto sep = out.rfind("::");
    if (sep != std::string::npos) out.erase(0, sep + 2);
    return out;
}

std::vector<uint64_t> Server::syms_at(Txn& t, const std::string& path, uint32_t line, uint32_t col) {
    std::vector<uint64_t> out;
    auto fid = find_file_id(t, path);
    if (!fid) return out;
    uint32_t idx_line = line;   // позиція як є (SPEC 10.3)
    auto occs = occ_on_line(t, *fid, idx_line);
    uint32_t best_w = UINT32_MAX;
    for (auto& o : occs) {
        bool contains = o.col <= col && (o.end_line > idx_line || o.end_col > col || (o.end_col == col && o.col == col));
        if (!contains || o.end_line != idx_line) continue;
        uint32_t w = o.end_col - o.col;
        if (w < best_w) { best_w = w; out.clear(); }
        if (w == best_w && std::find(out.begin(), out.end(), o.sym) == out.end()) out.push_back(o.sym);
    }
    if (out.empty()) {   // багаторядкові входження (рідко)
        for (auto& o : occs)
            if (o.col <= col && o.end_line > idx_line) out.push_back(o.sym);
    }
    return out;
}

std::vector<Loc> Server::definitions_of(Txn& t, uint64_t sym) {
    std::vector<Loc> defs, fwd;
    for (auto& r : refs_of(t, sym)) {
        if (!is_def_role(r.roles)) continue;
        auto f = get_file(t, r.file);
        if (!f) continue;
        Loc l{f->path, r.line, r.col, r.end_line, r.end_col};
        ((r.roles & ROLE_DEF) ? defs : fwd).push_back(l);
    }
    return defs.empty() ? fwd : defs;   // DR-23
}

uint64_t Server::resolve_type(Txn& t, const std::string& type_text, bool allow_namespace) {
    std::string name = bare_type(type_text);
    if (name.empty()) return 0;
    std::string lower = fold_lower(name);
    uint64_t best = 0;
    uint32_t best_refs = 0;
    names_prefix(t, DB_NAMES, lower, 5000, [&](std::string_view nm, uint64_t id, uint32_t refs) {
        if (nm != lower) return false;
        auto s = get_sym(t, id);
        if (!s || s->name != name) return true;
        bool ok = is_type_kind(s->kind) || (allow_namespace && (s->kind == K_NAMESPACE || s->kind == K_MODULE));
        if (ok && (!best || refs > best_refs)) { best = id; best_refs = refs; }
        return true;
    });
    return best;
}

uint64_t Server::enclosing_type(Txn& t, const std::string& path, uint32_t line) {
    auto fid = find_file_id(t, path);
    if (!fid) return 0;
    for (uint32_t l = line + 1, n = 0; l-- > 0 && n < 5000; ++n) {
        for (auto& o : occ_on_line(t, *fid, l)) {
            if (!(o.roles & ROLE_DEF)) continue;
            auto s = get_sym(t, o.sym);
            if (!s || !(s->kind == K_METHOD || s->kind == K_FUNCTION) || !s->parent) continue;
            auto ps = get_sym(t, s->parent);
            if (ps && is_type_kind(ps->kind)) return s->parent;
        }
    }
    return 0;
}

Json::Value Server::on_definition(const Json::Value& p) {
    std::string path;
    uint32_t line, col;
    request_pos(p, path, line, col);
    Json::Value res(Json::arrayValue);
    auto env = this->env();
    if (!env) return res;
    std::vector<Loc> locs;
    Txn t(*env, false);
    for (uint64_t s : syms_at(t, path, line, col))
        for (auto& l : definitions_of(t, s)) locs.push_back(l);
    // без дублікатів
    std::sort(locs.begin(), locs.end(), [](const Loc& x, const Loc& y) {
        return std::tie(x.path, x.line, x.col) < std::tie(y.path, y.line, y.col);
    });
    locs.erase(std::unique(locs.begin(), locs.end(),
                           [](const Loc& x, const Loc& y) { return x.path == y.path && x.line == y.line && x.col == y.col; }),
               locs.end());
    for (auto& l : locs) res.append(lsp_location(l));
    return res;
}

Json::Value Server::on_references(const Json::Value& p) {
    std::string path;
    uint32_t line, col;
    request_pos(p, path, line, col);
    bool include_decl = p["context"]["includeDeclaration"].asBool();
    Json::Value res(Json::arrayValue);
    auto env = this->env();
    if (!env) return res;
    Txn t(*env, false);
    std::unordered_map<uint32_t, std::string> paths;
    // заголовок документа має кілька символів (мітка, розділ, сам заголовок) з тим самим місцем
    std::set<std::tuple<uint32_t, uint32_t, uint32_t>> seen;
    for (uint64_t s : syms_at(t, path, line, col)) {
        for (auto& ref : refs_of(t, s)) {
            if (!include_decl && is_def_role(ref.roles)) continue;
            if (!seen.insert({ref.file, ref.line, ref.col}).second) continue;
            auto it = paths.find(ref.file);
            if (it == paths.end()) {
                auto f = get_file(t, ref.file);
                it = paths.emplace(ref.file, f ? f->path : "").first;
            }
            if (it->second.empty()) continue;
            res.append(lsp_location(Loc{it->second, ref.line, ref.col, ref.end_line, ref.end_col}));
        }
    }
    return res;
}

// Рядок оголошення символу: спершу ForwardDefinition (оголошення в заголовку), інакше Definition;
// тіло після `{` відрізається.
std::string Server::declaration_line(Txn& t, uint64_t sym) {
    std::optional<Ref> best;
    for (auto& r : refs_of(t, sym)) {
        if (!is_def_role(r.roles)) continue;
        if (!best || ((r.roles & ROLE_FWD_DEF) && !(best->roles & ROLE_FWD_DEF))) best = r;
    }
    if (!best) return "";
    auto f = get_file(t, best->file);
    if (!f) return "";
    std::string ln = disk_line(f->path, best->line);
    if (size_t b = ln.find('{'); b != std::string::npos) ln.resize(b);
    size_t a = ln.find_first_not_of(" \t"), e = ln.find_last_not_of(" \t;\r");
    if (a == std::string::npos || e == std::string::npos || e < a) return "";
    ln = ln.substr(a, e - a + 1);
    if (ln.size() > 200) ln.resize(200);
    return ln;
}

// Документація (SPEC 10.4): текст кожного заголовка, який визначає символ, — з символу самого заголовка.
static std::string heading_hover(Txn& t, uint64_t sym) {
    std::string md;
    for (auto& r : refs_of(t, sym)) {
        if (!(r.roles & ROLE_DEF)) continue;
        for (auto& o : occ_on_line(t, r.file, r.line)) {
            if (!(o.roles & ROLE_DEF) || o.col != r.col) continue;
            auto h = get_sym(t, o.sym);
            if (!h || h->kind != K_HEADING || h->doc.empty()) continue;
            md += (md.empty() ? "" : "\n\n---\n\n") + h->doc;
        }
    }
    return md;
}

Json::Value Server::on_hover(const Json::Value& p) {
    std::string path;
    uint32_t line, col;
    request_pos(p, path, line, col);
    auto env = this->env();
    if (!env) return Json::Value();
    Txn t(*env, false);
    auto syms = syms_at(t, path, line, col);
    for (uint64_t sid : syms) {
        auto s = get_sym(t, sid);
        if (!s) continue;
        if (s->kind == K_HEADING) {
            std::string md = heading_hover(t, sid);
            if (md.empty()) continue;
            Json::Value h;
            h["contents"]["kind"] = "markdown";
            h["contents"]["value"] = md;
            return h;
        }
        // Сигнатури немає (scip-clang її не дає) — рядок оголошення з коду (DR-52)
        std::string sig = !s->sig.empty() ? s->sig : declaration_line(t, sid);
        if (sig.empty() && s->doc.empty()) continue;
        std::string md;
        if (!sig.empty()) {
            std::string lang = !s->sig_lang.empty() ? s->sig_lang : code_fence_lang(path);
            md += "```" + lang + "\n" + sig + "\n```";
        }
        if (!s->doc.empty()) md += (md.empty() ? "" : "\n\n---\n\n") + s->doc;
        Json::Value h;
        h["contents"]["kind"] = "markdown";
        h["contents"]["value"] = md;
        return h;
    }
    return Json::Value();   // немає символу — нічого, не порожній hover
}

Json::Value Server::on_implementation(const Json::Value& p) {
    std::string path;
    uint32_t line, col;
    request_pos(p, path, line, col);
    Json::Value res(Json::arrayValue);
    auto env = this->env();
    if (!env) return res;
    Txn t(*env, false);
    for (uint64_t s : syms_at(t, path, line, col))
        for (uint64_t impl : pairs_of(t, DB_IMPLS, s))
            for (auto& l : definitions_of(t, impl)) res.append(lsp_location(l));
    return res;
}

Json::Value Server::on_workspace_symbol(const Json::Value& p) {
    Json::Value res(Json::arrayValue);
    std::string q = p["query"].asString();
    std::string lower = fold_lower(q);
    if (lower.empty()) return res;
    auto env = this->env();
    if (!env) return res;
    Txn t(*env, false);
    struct Hit { uint64_t sym; int tier; uint32_t refs; };
    std::vector<Hit> hits;
    std::unordered_set<uint64_t> seen;
    names_prefix(t, DB_NAMES, lower, 20000, [&](std::string_view nm, uint64_t id, uint32_t refs) {
        if (seen.insert(id).second) hits.push_back({id, nm == lower ? 0 : 1, refs});
        return true;
    });
    names_prefix(t, DB_NAME_PARTS, lower, 20000, [&](std::string_view, uint64_t id, uint32_t refs) {
        if (seen.insert(id).second) hits.push_back({id, 2, refs});
        return true;
    });
    std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
        return a.tier != b.tier ? a.tier < b.tier : a.refs > b.refs;
    });
    for (auto& h : hits) {
        if (res.size() >= 100) break;
        auto s = get_sym(t, h.sym);
        if (!s) continue;
        auto defs = definitions_of(t, h.sym);
        if (defs.empty()) continue;
        Json::Value si;
        si["name"] = s->name;
        si["kind"] = lsp_symbol_kind(s->kind);
        si["location"] = lsp_location(defs.front());
        if (s->parent)
            if (auto ps = get_sym(t, s->parent)) si["containerName"] = ps->name;
        res.append(si);
    }
    return res;
}

} // namespace lscode
