// Completion (SPEC 10.5–10.6): ≤5 варіантів, лише префікс, порядок «члени → файл → проєкт → текст».
// Набране — лише рядок з останнього didChange (DR-64); усе інше — Index і диск (DR-62).
#include "server/server.h"
#include "common/fs.h"
#include "common/paths.h"
#include "common/symbol.h"
#include "common/text.h"
#include "common/store.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <unordered_map>

namespace lscode {

namespace {

enum Tier { T_MEMBER = 1, T_FILE = 2, T_PROJECT = 3, T_TEXT = 4 };

struct Cand {
    std::string text;
    int tier;
    uint32_t freq;
    int kind;            // CompletionItemKind
    std::string detail;
};

int completion_kind(uint8_t k) {
    switch (k) {
    case K_METHOD: return 2;
    case K_FUNCTION: return 3;
    case K_FIELD: return 5;
    case K_VARIABLE: case K_PARAMETER: return 6;
    case K_TYPE: return 7;
    case K_INTERFACE: return 8;
    case K_MODULE: case K_NAMESPACE: return 9;
    case K_ENUM_MEMBER: return 20;
    case K_CONSTANT: return 21;
    case K_TYPE_PARAM: return 25;
    case K_MACRO: return 3;
    default: return 1;
    }
}

size_t char_len(std::string_view s) { return byte_to_char(s, s.size()); }

bool prefix_match(const std::string& cand, const std::string& prefix, const std::string& prefix_lower, bool cs) {
    if (cs) return starts_with(cand, prefix);
    return starts_with(fold_lower(cand), prefix_lower);
}

bool ident_byte(char c) { return std::isalnum((unsigned char)c) || c == '_' || ((unsigned char)c & 0x80); }

// Тип значення з сигнатури: `pub fn get(&self) -> &T` → `&T`, `pub inner: T` → `T`, `let w: Wrap<C>` → `Wrap<C>`.
std::string type_from_sig(const SymRec& s) {
    const std::string& g = s.sig;
    if (g.empty()) return {};
    if (s.kind == K_METHOD || s.kind == K_FUNCTION) {
        auto arrow = g.rfind("->");
        if (arrow != std::string::npos) {
            std::string t = g.substr(arrow + 2);
            auto w = t.find(" where ");
            if (w != std::string::npos) t.erase(w);
            auto br = t.find('{');
            if (br != std::string::npos) t.erase(br);
            return trim(t);
        }
        auto pos = g.find(s.name + "(");
        if (pos != std::string::npos && pos > 0) return trim(g.substr(0, pos));
        return {};
    }
    // `name: Type` (Rust) — перша одиночна двокрапка
    for (size_t i = 0; i + 1 < g.size(); ++i) {
        if (g[i] == ':' && g[i + 1] != ':' && (i == 0 || g[i - 1] != ':')) return trim(g.substr(i + 1));
        if (g[i] == ':' && g[i + 1] == ':') ++i;
    }
    // C/C++: `Type name`
    auto pos = g.rfind(s.name);
    if (pos != std::string::npos && pos > 0) return trim(g.substr(0, pos));
    return {};
}

// C/C++: тип з тексту оголошення перед іменем: `    const Foo& x` → `Foo`, `for (ns::Bar* p` → `ns::Bar`.
std::string type_before(std::string_view s) {
    size_t e = s.size();
    while (e > 0 && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '*' || s[e - 1] == '&')) --e;
    size_t b = e;
    while (b > 0) {
        char c = s[b - 1];
        if (ident_byte(c) || c == ':') { --b; continue; }
        if (c == '>') {   // template-аргументи
            int depth = 0;
            size_t k = b;
            while (k > 0) {
                char x = s[--k];
                if (x == '>') ++depth;
                else if (x == '<' && --depth == 0) break;
            }
            if (depth != 0) break;
            b = k;
            continue;
        }
        break;
    }
    return std::string(s.substr(b, e - b));
}

// Коментар або рядок на позиції end (лексично, в межах рядка; SPEC 10.5).
bool in_comment_or_string(std::string_view s, const std::string& lang) {
    char quote = 0;
    bool block = false;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (block) {
            if (c == '*' && i + 1 < s.size() && s[i + 1] == '/') { block = false; ++i; }
            continue;
        }
        if (quote) {
            if (c == '\\') { ++i; continue; }
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '"' || (c == '\'' && lang != "rust")) { quote = c; continue; }
        if (c == '/' && i + 1 < s.size() && s[i + 1] == '/') return true;
        if (c == '/' && i + 1 < s.size() && s[i + 1] == '*') { block = true; ++i; }
    }
    return quote || block;
}

// Ланцюжок-отримувач перед оператором доступу: `a.b().c` → [a, b(), c] (SPEC 10.5).
struct Seg {
    std::string name;
    uint32_t col;        // байтова колонка імені в рядку
    bool call = false;   // за іменем — (…)
    std::string op;      // оператор перед сегментом: "", ".", "::", "->"
};

std::vector<Seg> receiver_chain(std::string_view s, size_t end, bool arrow) {
    std::vector<Seg> segs;
    size_t pos = end;
    while (true) {
        bool call = false;
        while (pos > 0 && s[pos - 1] == '?') --pos;   // Rust: f()?.
        if (pos > 0 && (s[pos - 1] == ')' || s[pos - 1] == ']')) {
            if (s[pos - 1] == ']') return {};   // індексація — тип невідомий
            int depth = 0;
            size_t k = pos;
            while (k > 0) {
                char x = s[--k];
                if (x == ')') ++depth;
                else if (x == '(' && --depth == 0) break;
            }
            if (depth != 0) return {};
            pos = k;
            call = true;
        }
        size_t a = pos;
        while (a > 0 && ident_byte(s[a - 1])) --a;
        if (a == pos || std::isdigit((unsigned char)s[a])) return {};
        Seg g{std::string(s.substr(a, pos - a)), uint32_t(a), call, ""};
        pos = a;
        if (pos >= 2 && s.compare(pos - 2, 2, "::") == 0) { g.op = "::"; pos -= 2; }
        else if (arrow && pos >= 2 && s.compare(pos - 2, 2, "->") == 0) { g.op = "->"; pos -= 2; }
        else if (pos >= 1 && s[pos - 1] == '.' && !(pos >= 2 && s[pos - 2] == '.')) { g.op = "."; pos -= 1; }
        segs.push_back(std::move(g));
        if (segs.back().op.empty() || segs.size() > 16) break;
    }
    std::reverse(segs.begin(), segs.end());
    return segs;
}

// Символ crate'а поточного файлу: префікс будь-якого визначення rust-analyzer у файлі (DR-74).
uint64_t crate_of_file(Txn& t, uint32_t fid) {
    for (uint32_t l = 0; l < 5000; ++l) {
        for (auto& o : occ_on_line(t, fid, l)) {
            if (!(o.roles & ROLE_DEF)) continue;
            auto s = get_sym(t, o.sym);
            if (!s) continue;
            auto p = parse_symbol(s->scip);
            if (p && !p->local && starts_with(p->prefix, "rust-analyzer "))
                return find_sym_id(t, p->prefix + "crate/").value_or(0);
        }
    }
    return 0;
}

// DR-73: найближче вище (line, col) визначення локального символу з іменем name у межах функції.
// Ім'я локального — із запису (rust-analyzer) або з тексту файлу на місці входження (scip-clang).
uint64_t local_def(Txn& t, uint32_t fid, const std::string& path, uint32_t line, uint32_t col,
                   const std::string& name) {
    for (uint32_t l = line + 1, n = 0; l-- > 0 && n < 3000; ++n) {
        auto occs = occ_on_line(t, fid, l);
        std::sort(occs.begin(), occs.end(), [](const Occ& a, const Occ& b) { return a.col > b.col; });
        std::string disk;
        bool disk_read = false;
        for (auto& o : occs) {
            if (l == line && o.col >= col) continue;
            if (!(o.roles & ROLE_DEF)) continue;
            auto s = get_sym(t, o.sym);
            if (!s) continue;
            if (starts_with(s->scip, "local")) {
                std::string nm = s->name;
                if (nm.empty() && o.end_line == l && o.end_col > o.col) {
                    if (!disk_read) { disk = disk_line(path, l); disk_read = true; }
                    if (o.end_col <= disk.size()) nm = disk.substr(o.col, o.end_col - o.col);
                }
                if (nm == name) return o.sym;
            } else if (s->kind == K_FUNCTION || s->kind == K_METHOD) {
                return 0;   // визначення охоплюючої функції: вище — інша область
            }
        }
    }
    return 0;
}

} // namespace

Json::Value Server::on_completion(const Json::Value& p) {
    Json::Value empty;
    empty["isIncomplete"] = true;
    empty["items"] = Json::Value(Json::arrayValue);
    std::string uri = p["textDocument"]["uri"].asString();
    std::string path = path_of(uri);
    uint32_t line = p["position"]["line"].asUInt();
    uint32_t col = p["position"]["character"].asUInt();

    // Набране — рядок з останнього didChange; курсор має стояти в його кінці (DR-64).
    auto tl = typed_.find(uri);
    if (tl == typed_.end() || tl->second.line != line || tl->second.text.size() != col)
        throw RpcError(ERR_INVALID_PARAMS, "no typed line for this position");
    const std::string& text = tl->second.text;
    const std::string lang = lang_of_file(path);
    const uint32_t off = col;

    // префікс: символи слова перед курсором
    uint32_t ps = off;
    while (ps > 0 && ident_byte(text[ps - 1])) --ps;
    std::string prefix = text.substr(ps, off - ps);
    if (!prefix.empty() && prefix[0] >= '0' && prefix[0] <= '9') return empty;
    std::string prefix_lower = fold_lower(prefix);
    bool cs = has_upper(prefix);
    size_t plen = char_len(prefix);

    bool code = lang == "c" || lang == "cpp" || lang == "rust";
    bool in_text = !code || in_comment_or_string(std::string_view(text).substr(0, ps), lang);
    // оператор доступу (DR-39)
    std::string op;
    uint32_t op_start = ps;
    if (!in_text && ps >= 1) {
        char c1 = text[ps - 1], c0 = ps >= 2 ? text[ps - 2] : 0;
        auto ident_end = [&](char c) { return ident_byte(c) || c == ')' || c == ']' || c == '>' || c == '?'; };
        if (c1 == '.' && ident_end(c0) && c0 != '.') { op = "."; op_start = ps - 1; }
        else if (c1 == ':' && c0 == ':') { op = "::"; op_start = ps - 2; }
        else if (c1 == '>' && c0 == '-' && lang != "rust") { op = "->"; op_start = ps - 2; }
    }
    if (op.empty() && prefix.empty()) return empty;

    std::vector<Cand> cands;
    auto add = [&](const std::string& t, int tier, uint32_t freq, int kind, const std::string& detail) {
        if (t.empty() || !prefix_match(t, prefix, prefix_lower, cs)) return;
        if (char_len(t) < plen + 2) return;   // DR-25: економія ≥ 2 символи
        cands.push_back({t, tier, freq, kind, detail});
    };

    auto env = this->env();
    std::optional<Txn> txn;
    if (env) txn.emplace(*env, false);
    std::optional<uint32_t> fid;
    if (txn) fid = find_file_id(*txn, path);

    // Імена поточного файлу — його слова з Index (SPEC 10.5).
    auto add_file_words = [&] {
        if (!txn || !fid || prefix.empty()) return;
        file_words(*txn, *fid, [&](std::string_view w, uint32_t n) {
            add(std::string(w), T_FILE, n, 1, "");
            return true;
        });
    };
    auto add_text_words = [&] {
        if (plen < 2 || !txn) return;
        std::vector<std::pair<std::string, uint32_t>> words;
        words_prefix(*txn, prefix_lower, 20000, [&](std::string_view w, uint32_t n) {
            words.push_back({std::string(w), n});
            return true;
        });
        std::partial_sort(words.begin(), words.begin() + std::min<size_t>(words.size(), 20), words.end(),
                          [](auto& a, auto& b) { return a.second > b.second; });
        for (size_t i = 0; i < words.size() && i < 20; ++i) add(words[i].first, T_TEXT, words[i].second, 1, "");
    };

    if (!op.empty()) {
        uint64_t ty = 0;
        if (txn) {
            Txn& t = *txn;
            auto rtype = [&](const std::string& tt, bool ns) -> uint64_t {
                return tt.empty() ? 0 : resolve_type(t, tt, ns);
            };
            auto member = [&](uint64_t owner, const std::string& name) -> uint64_t {
                uint64_t found = 0;
                std::vector<uint64_t> owners = {owner};
                for (size_t i = 0; i < owners.size() && i < 16 && !found; ++i) {
                    members_of(t, owners[i], fold_lower(name), [&](uint64_t m) {
                        auto ms = get_sym(t, m);
                        if (ms && ms->name == name) { found = m; return false; }
                        return true;
                    });
                    for (uint64_t b : pairs_of(t, DB_BASES, owners[i])) owners.push_back(b);
                }
                return found;
            };
            auto chain = receiver_chain(text, op_start, lang != "rust");
            if (op == "::") {
                if (!chain.empty()) {
                    const std::string& n = chain.back().name;
                    if (n == "Self" && lang == "rust") ty = enclosing_type(t, path, line);   // DR-74
                    else if (n == "crate" && lang == "rust") ty = fid ? crate_of_file(t, *fid) : 0;
                    else ty = rtype(n, true);
                }
            } else if (!chain.empty()) {
                // перший сегмент
                const Seg& s0 = chain[0];
                if (s0.name == "self" || s0.name == "this" || s0.name == "Self") {
                    ty = enclosing_type(t, path, line);
                } else if (chain.size() > 1 && chain[1].op == "::") {
                    ty = rtype(s0.name, true);
                } else {
                    // символ у Index за позицією на рядку (як є, SPEC 10.6)
                    std::optional<SymRec> sym;
                    uint64_t sid = 0;
                    // символ за позицією — лише з тим самим іменем: інакше на цьому місці в Index старий текст
                    std::string disk;
                    bool disk_read = false;
                    for (uint64_t x : syms_at(t, path, line, s0.col)) {
                        auto rec = get_sym(t, x);
                        if (!rec) continue;
                        std::string nm = rec->name;
                        if (nm.empty()) {   // локальні scip-clang без імені — текст файлу на цьому місці
                            if (!disk_read) { disk = disk_line(path, line); disk_read = true; }
                            size_t e = s0.col;
                            while (e < disk.size() && ident_byte(disk[e])) ++e;
                            if (s0.col < disk.size()) nm = disk.substr(s0.col, e - s0.col);
                        }
                        if (nm == s0.name) { sym = rec; sid = x; break; }
                    }
                    if (!sym && !s0.call && fid) {   // новий код: визначення вище у функції (DR-73)
                        sid = local_def(t, *fid, path, line, s0.col, s0.name);
                        if (sid) sym = get_sym(t, sid);
                    }
                    if (sym) {
                        std::string tt = type_from_sig(*sym);
                        if (tt.empty() && lang != "rust" && !s0.call) {
                            // C/C++: тип з рядка оголошення на диску
                            for (auto& d : definitions_of(t, sid)) {
                                std::string ln = disk_line(d.path, d.line);
                                if (d.col <= ln.size()) tt = type_before(std::string_view(ln).substr(0, d.col));
                                if (!tt.empty()) break;
                            }
                        }
                        ty = rtype(tt, false);
                    } else if (s0.call && lang != "rust") {
                        ty = rtype(s0.name, false);   // C++: Foo(...) — конструктор
                    }
                }
                // решта сегментів: член → тип із сигнатури
                for (size_t i = 1; i < chain.size() && ty; ++i) {
                    if (chain[i].op == "::" && i + 1 < chain.size() && chain[i + 1].op == "::") {
                        ty = rtype(chain[i].name, true);
                        continue;
                    }
                    uint64_t m = member(ty, chain[i].name);
                    auto ms = m ? get_sym(t, m) : std::nullopt;
                    ty = ms ? rtype(type_from_sig(*ms), false) : 0;
                }
            }
            if (ty) {
                std::vector<uint64_t> owners = {ty};
                std::unordered_set<uint64_t> seen_owner = {ty};
                for (size_t i = 0; i < owners.size() && i < 16; ++i) {   // тип і бази, до 8 рівнів (DR-43)
                    auto owner = get_sym(t, owners[i]);
                    std::string owner_name = owner ? owner->name : "";
                    members_of(t, owners[i], prefix_lower, [&](uint64_t m) {
                        auto ms = get_sym(t, m);
                        if (!ms || ms->defs == 0 || ms->kind == K_PARAMETER || ms->kind == K_TYPE_PARAM) return true;
                        // C++: конструктор і деструктор через `.`/`->` не викликають (DR-52)
                        if (op != "::" && (ms->name == owner_name || (!ms->name.empty() && ms->name[0] == '~')))
                            return true;
                        // Rust: після `.` — лише методи з self; асоційовані функції (new) — після `::`
                        if (op == "." && lang == "rust" && ms->kind == K_METHOD && !ms->sig.empty() &&
                            ms->sig.find("self") == std::string::npos)
                            return true;
                        add(ms->name, T_MEMBER, ms->refs, completion_kind(ms->kind), ms->sig);
                        return true;
                    });
                    for (uint64_t b : pairs_of(t, DB_BASES, owners[i]))
                        if (seen_owner.insert(b).second && owners.size() < 9) owners.push_back(b);
                }
            }
        }
        // Тип невідомий — порожньо: lscode не вгадує (DR-67).
    } else if (in_text) {
        add_file_words();
        add_text_words();
    } else {
        add_file_words();
        if (plen >= 2 && txn) {
            // DR-35: популярність — у значенні запису names, без додаткових читань
            std::vector<std::pair<uint64_t, uint32_t>> top;
            names_prefix(*txn, DB_NAMES, prefix_lower, 50000, [&](std::string_view, uint64_t id, uint32_t refs) {
                top.push_back({id, refs});
                return true;
            });
            std::partial_sort(top.begin(), top.begin() + std::min<size_t>(top.size(), 40), top.end(),
                              [](auto& a, auto& b) { return a.second > b.second; });
            for (size_t i = 0; i < top.size() && i < 40; ++i) {
                auto s = get_sym(*txn, top[i].first);
                if (s && s->kind != K_PARAMETER && s->kind != K_TYPE_PARAM && s->kind != K_HEADING)   // DR-80
                    add(s->name, T_PROJECT, top[i].second, completion_kind(s->kind), s->sig);
            }
        }
        add_text_words();
    }

    // без дублікатів: найкраща група для кожного тексту
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) {
        if (a.tier != b.tier) return a.tier < b.tier;
        if (a.freq != b.freq) return a.freq > b.freq;
        if (a.text.size() != b.text.size()) return a.text.size() < b.text.size();
        return a.text < b.text;
    });
    std::vector<Cand> out;
    std::unordered_set<std::string> seen;
    for (auto& c : cands) {
        if (!seen.insert(c.text).second) continue;
        out.push_back(c);
        if (out.size() == 5) break;
    }
    Json::Value res;
    res["isIncomplete"] = true;   // список обрізано — клієнт перепитує на кожному символі
    res["items"] = Json::Value(Json::arrayValue);
    for (size_t i = 0; i < out.size(); ++i) {
        Json::Value it;
        it["label"] = out[i].text;
        it["kind"] = out[i].kind;
        if (!out[i].detail.empty()) it["detail"] = out[i].detail;
        it["sortText"] = std::to_string(i);
        it["filterText"] = out[i].text;
        it["textEdit"]["range"] = lsp_range(Loc{path, line, ps, line, off});
        it["textEdit"]["newText"] = out[i].text;
        res["items"].append(it);
    }
    return res;
}

} // namespace lscode
