// Імпорт SCIP (SPEC 8).
#include "indexer/indexer.h"
#include "common/fs.h"
#include "common/paths.h"
#include "common/project.h"
#include "common/symbol.h"
#include "common/text.h"
#include "indexer/decoder.h"

#include <algorithm>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>

namespace lscode {

// scip-clang пише заглушки замість документації: «No documentation available.», «File: src/x.cpp».
static bool is_placeholder_doc(const std::string& d) {
    return d == "No documentation available." || d.rfind("File: ", 0) == 0;
}
// ---------- імпорт SCIP ----------

namespace {

int col_to_utf8(const std::vector<std::string>& lines, int line, int col, int enc) {
    if (enc != 2 && enc != 3) return col;   // 1 = UTF-8; 0 = не вказано — вважаємо UTF-8
    if (line < 0 || size_t(line) >= lines.size()) return col;
    const std::string& l = lines[line];
    if (enc == 2) return int(utf16_to_byte(l, col));
    return int(char_col_to_byte(l, col));
}

// Заголовок блоку impl: рядок починається з `impl` (після пробілів і `unsafe `); col — позиція слова.
bool impl_header(const std::string& line, uint32_t& col) {
    size_t i = 0;
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
    if (line.compare(i, 7, "unsafe ") == 0) {
        i += 7;
        while (i < line.size() && line[i] == ' ') ++i;
    }
    if (line.compare(i, 4, "impl") != 0) return false;
    if (i + 4 < line.size() && line[i + 4] != ' ' && line[i + 4] != '<') return false;
    col = uint32_t(i);
    return true;
}

// Текст заголовка від `impl` до `{` (до 5 рядків), пробіли згорнуто: «impl Area for Circle».
std::string header_text(const std::vector<std::string>& lines, uint32_t line, uint32_t col) {
    std::string out;
    for (uint32_t l = line; l < lines.size() && l < line + 5; ++l) {
        std::string_view t(lines[l]);
        if (l == line) t.remove_prefix(std::min<size_t>(col, t.size()));
        auto br = t.find('{');
        bool last = br != std::string_view::npos;
        if (last) t = t.substr(0, br);
        for (char c : t) {
            if (c == '\t' || c == '\r') c = ' ';
            if (c == ' ' && (out.empty() || out.back() == ' ')) continue;
            out.push_back(c);
        }
        if (!out.empty() && out.back() != ' ') out.push_back(' ');
        if (last) break;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

struct LocOcc {
    uint32_t sl, sc, el, ec, roles;
    std::string sym;   // уже з областю для local
};

// Блок impl Rust (DR-72).
struct ImplBlock {
    std::string type_sym, trait_sym;                     // розв'язані; порожньо — нема
    bool resolved = false;                               // заголовок знайдено
    std::string header;                                  // «impl Area for Circle»
    std::set<std::pair<uint32_t, uint32_t>> kw;          // позиції слова impl
    std::vector<std::pair<std::string, std::string>> members;   // (символ члена, частина після блоку)
};

struct DocImporter {
    Writer& w;
    Source src;
    int64_t start;
    std::unordered_map<std::string, uint64_t> cache;   // символ → id (у межах імпорту)

    uint64_t sym_id(const std::string& scip) {
        auto it = cache.find(scip);
        if (it != cache.end()) return it->second;
        bool existed = find_sym_id(w.txn(), scip).has_value();
        uint64_t id = w.intern(scip);
        if (!existed) {
            // мінімальний запис для символів, які лише згадуються (ім'я, вид, батько)
            if (auto p = parse_symbol(scip)) {
                SymRec r;
                r.scip = scip;
                r.name = symbol_name(*p);
                r.kind = kind_of(0, *p);
                std::string parent = parent_symbol(*p);
                if (!parent.empty()) r.parent = sym_id(parent);
                w.put_sym(id, r);
            }
        }
        cache.emplace(scip, id);
        return id;
    }

    // Нумерація local у кожного SCIP своя, тож у доданих до документа — окремий простір імен (DR-84).
    static std::string scoped(const std::string& s, uint32_t fid, bool added) {
        if (s.rfind("local ", 0) == 0)
            return "local:" + std::to_string(fid) + (added ? ":+" : ":") + s.substr(6);
        return s;
    }

    bool known(const std::string& scip, const std::set<std::string>& doc_syms) {
        return doc_syms.count(scip) || cache.count(scip) || find_sym_id(w.txn(), scip).has_value();
    }

    // DR-72: трейт і тип кожного блоку impl — з входжень його заголовка в цьому документі.
    std::unordered_map<std::string, ImplBlock> impl_blocks(const std::vector<LocOcc>& occs,
                                                           const std::vector<std::string>& lines,
                                                           const std::set<std::string>& doc_syms) {
        std::unordered_map<std::string, ImplBlock> blocks;
        std::unordered_map<std::string, std::pair<std::string, char>> names;   // символ → (ім'я, суфікс)
        auto name_of = [&](const std::string& sym) -> const std::pair<std::string, char>& {
            auto it = names.find(sym);
            if (it != names.end()) return it->second;
            std::pair<std::string, char> v{"", 0};
            if (auto p = parse_symbol(sym); p && !p->local && !p->desc.empty()) v = {p->desc.back().name, p->desc.back().suffix};
            return names.emplace(sym, v).first->second;
        };
        std::vector<size_t> order(occs.size());
        for (size_t i = 0; i < occs.size(); ++i) order[i] = i;
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return std::tie(occs[a].sl, occs[a].sc) < std::tie(occs[b].sl, occs[b].sc);
        });
        for (size_t i : order) {
            const LocOcc& o = occs[i];
            if (!(o.roles & ROLE_DEF)) continue;
            auto p = parse_symbol(o.sym);
            if (!p || p->local) continue;
            auto ri = rust_impl_of(*p);
            if (!ri || ri->member.empty()) continue;
            ImplBlock& b = blocks[ri->block];
            b.members.push_back({o.sym, ri->member});
            // заголовок: найближчий рядок над визначенням члена, що починається з impl
            uint32_t h = 0, kc = 0;
            bool found = false;
            for (uint32_t l = o.sl + 1, n = 0; l-- > 0 && n < 400; ++n)
                if (l < lines.size() && impl_header(lines[l], kc)) { h = l; found = true; break; }
            if (!found) continue;
            b.kw.insert({h, kc});
            if (b.header.empty()) b.header = header_text(lines, h, kc);
            if (b.resolved) continue;
            b.resolved = true;
            // входження від слова impl до визначення члена
            bool need_trait = !ri->trait_name.empty();
            for (size_t j : order) {
                const LocOcc& x = occs[j];
                if (std::tie(x.sl, x.sc) < std::tie(h, kc)) continue;
                if (std::tie(x.sl, x.sc) >= std::tie(o.sl, o.sc)) break;
                const auto& [nm, suf] = name_of(x.sym);
                if (suf != '#') continue;
                if (need_trait && b.trait_sym.empty()) {
                    if (nm == ri->trait_name) b.trait_sym = x.sym;
                    continue;
                }
                if (nm == ri->type_name) { b.type_sym = x.sym; break; }
            }
        }
        // заголовка нема (impl з макросу) — символи з префікса модуля, якщо вони вже є (DR-42)
        for (auto& [block, b] : blocks) {
            if (b.resolved) continue;
            auto ri = rust_impl_of(*parse_symbol(b.members.front().first));
            if (known(ri->type_sym, doc_syms)) b.type_sym = ri->type_sym;
            if (!ri->trait_sym.empty() && known(ri->trait_sym, doc_syms)) b.trait_sym = ri->trait_sym;
        }
        return blocks;
    }

    // add — документ уже є в цій транзакції, доповнити його (DR-84).
    void import(ScipDoc& d, const std::string& path, bool add, size_t& occ_count) {
        uint32_t fid = w.file_id(path);
        if (!add) w.delete_index_layer(fid);
        FileStat st = stat_file(path);
        auto text = read_file(path);
        std::vector<std::string> lines = text ? split_lines(*text) : std::vector<std::string>{};

        std::vector<LocOcc> occs;
        occs.reserve(d.occs.size());
        for (auto& o : d.occs) {
            if (o.symbol.empty()) continue;
            occs.push_back({uint32_t(o.sl), uint32_t(col_to_utf8(lines, o.sl, o.sc, d.position_encoding)),
                            uint32_t(o.el), uint32_t(col_to_utf8(lines, o.el, o.ec, d.position_encoding)), o.roles,
                            scoped(o.symbol, fid, add)});
        }
        std::set<std::string> doc_syms;
        for (auto& s : d.syms) if (!s.symbol.empty()) doc_syms.insert(scoped(s.symbol, fid, add));
        auto blocks = src == SRC_RUST_ANALYZER ? impl_blocks(occs, lines, doc_syms)
                                               : std::unordered_map<std::string, ImplBlock>{};
        // член блоку → розв'язаний тип (батько, DR-72)
        std::unordered_map<std::string, std::string> member_parent;
        for (auto& [block, b] : blocks)
            if (!b.type_sym.empty())
                for (auto& m : b.members) member_parent[m.first] = b.type_sym;

        for (auto& s : d.syms) {
            if (s.symbol.empty()) continue;
            std::string scip = scoped(s.symbol, fid, add);
            uint64_t id = sym_id(scip);
            auto p = parse_symbol(scip);
            SymRec r;
            r.scip = scip;
            r.name = !s.display.empty() ? s.display : (p ? symbol_name(*p) : "");
            if (p && is_rust_crate(*p)) r.name = crate_name(*p);   // DR-74
            r.kind = p ? kind_of(s.kind, *p) : uint8_t(K_UNKNOWN);
            if (p && !p->local) {
                auto mp = member_parent.find(scip);
                std::string parent = mp != member_parent.end() ? mp->second : parent_symbol(*p);
                if (!parent.empty()) r.parent = sym_id(parent);
            }
            r.sig = s.sig;
            r.sig_lang = s.sig_lang;
            for (auto& doc : s.docs) {
                if (is_placeholder_doc(doc)) continue;
                if (!r.doc.empty()) r.doc += "\n\n";
                r.doc += doc;
            }
            if (blocks.count(scip)) continue;   // сам блок impl — нижче
            if (auto old = add ? get_sym(w.txn(), id) : std::nullopt) {
                if (r.kind == K_UNKNOWN) r.kind = old->kind;
                if (!r.parent) r.parent = old->parent;
                if (r.sig.empty()) { r.sig = old->sig; r.sig_lang = old->sig_lang; }
                if (r.doc.empty()) r.doc = old->doc;
            }
            w.put_sym(id, r);
            for (auto& rel : s.rels) {
                if (!rel.is_implementation || rel.symbol.empty()) continue;
                uint64_t other = sym_id(rel.symbol);
                w.add_pair(DB_IMPLS, other, id);
                if (is_type_kind(r.kind)) w.add_pair(DB_BASES, id, other);   // DR-43
            }
        }
        std::map<uint32_t, std::vector<Occ>> before;   // рядок → що вже дав попередній SCIP
        if (add)
            for (auto& o : occs)
                if (!before.count(o.sl)) before[o.sl] = occ_on_line(w.txn(), fid, o.sl);
        for (auto& o : occs) {
            Occ x;
            x.sym = sym_id(o.sym);
            x.line = o.sl;
            x.col = o.sc;
            x.end_line = o.el;
            x.end_col = o.ec;
            x.roles = o.roles;
            if (add) {
                bool local = starts_with(o.sym, "local:"), known = false;
                for (auto& b : before[o.sl])
                    if (b.line == x.line && b.col == x.col && (local || b.sym == x.sym)) known = true;
                if (known) continue;
            }
            w.add_occ(fid, x);
            ++occ_count;
        }
        // Блоки impl (DR-72): символ з визначенням на слові impl; трейт → блок, тип → блок, метод трейту → метод.
        for (auto& [block, b] : blocks) {
            if (!b.kw.empty()) {
                uint64_t bid = sym_id(block);
                SymRec r;
                r.scip = block;
                r.name = b.header;
                r.kind = K_IMPL;
                r.sig = b.header;
                r.sig_lang = "rust";
                w.put_sym(bid, r);
                for (auto& [l, c] : b.kw) {
                    w.add_occ(fid, Occ{l, c, l, c + 4, ROLE_DEF, bid});
                    ++occ_count;
                }
                if (!b.trait_sym.empty()) w.add_pair(DB_IMPLS, sym_id(b.trait_sym), bid);
                if (!b.type_sym.empty()) w.add_pair(DB_IMPLS, sym_id(b.type_sym), bid);
            } else if (!b.trait_sym.empty() && !b.type_sym.empty()) {
                w.add_pair(DB_IMPLS, sym_id(b.trait_sym), sym_id(b.type_sym));   // без заголовка — як DR-42
            }
            if (!b.trait_sym.empty())
                for (auto& [m, rest] : b.members) w.add_pair(DB_IMPLS, sym_id(b.trait_sym + rest), sym_id(m));
        }

        FileRec f = get_file(w.txn(), fid).value_or(FileRec{});
        f.path = path;
        f.lang = d.language.empty() ? lang_of_path(path) : d.language;
        f.source = src;
        f.idx_mtime = st.mtime_ns;
        f.idx_size = st.size;
        w.put_file(fid, f);
    }
};

} // namespace

ImportStats import_scip(Writer& w, const std::string& scip_path, Source src, int64_t indexer_start,
                        const std::string& dir, const std::function<void(const std::string&)>& log,
                        const std::function<bool(const std::string&)>& accept,
                        const std::set<std::string>& merge) {
    ImportStats stats;
    DocImporter imp{w, src, indexer_start, {}};
    const std::string root = w.txn().env().root;
    std::string base = dir;
    size_t batch = 0;
    ScipResult res = read_scip(
        scip_path,
        [&](const ScipMeta& m) {
            if (m.project_root.empty()) return;
            base = uri_to_path(m.project_root);
            if (base != dir && real_path(base) == real_path(dir)) base = dir;   // каталог за symlink
        },
        [&](ScipDoc&& d) {
            std::string path = project_path(root, join(base, d.relative_path));
            if (path.empty() || path == root || (accept && !accept(path))) { ++stats.skipped; return; }
            imp.import(d, path, merge.count(path) > 0, stats.occs);
            ++stats.docs;
            stats.paths.push_back(path);
            if (++batch >= 200) {   // DR-35: лічильники застосовуються пачками
                w.apply_deltas();
                batch = 0;
            }
        },
        [&](ScipSym&& s) {   // external_symbols: документація символів залежностей
            if (s.symbol.empty()) return;
            uint64_t id = imp.sym_id(s.symbol);
            auto cur = get_sym(w.txn(), id);
            if (!cur) return;
            if (cur->sig.empty()) cur->sig = s.sig;
            if (cur->sig_lang.empty()) cur->sig_lang = s.sig_lang;
            if (cur->doc.empty())
                for (auto& doc : s.docs)
                    if (!is_placeholder_doc(doc)) cur->doc += (cur->doc.empty() ? "" : "\n\n") + doc;
            w.put_sym(id, *cur);
        });
    w.apply_deltas();
    stats.truncated = res.truncated;
    stats.error = res.error;
    if (res.truncated && log) log("SCIP: " + res.error);
    return stats;
}

} // namespace lscode
