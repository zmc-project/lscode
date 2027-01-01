#include "indexer/docs.h"
#include "common/fs.h"
#include "common/paths.h"
#include "common/text.h"
#include "indexer/words.h"

#include <algorithm>
#include <map>

namespace lscode {

std::string label_symbol(const std::string& label) { return "docs label " + label; }
std::string section_symbol(const std::string& name, const std::string& number) {
    return "docs section " + name + " " + number;
}
std::string file_symbol(const std::string& rel) { return "docs file " + rel; }
std::string heading_symbol(const std::string& rel, const std::string& anchor) {
    return "docs heading " + rel + "#" + anchor;
}

namespace {

bool upper(char c) { return c >= 'A' && c <= 'Z'; }
bool digit(char c) { return c >= '0' && c <= '9'; }

// Чи стоїть у позиції i символ слова (літера будь-якої абетки, цифра, _).
bool word_at(std::string_view s, size_t i) {
    if (i >= s.size()) return false;
    return is_word_cp(utf8_next(s, i));
}
bool word_before(std::string_view s, size_t i) {
    if (i == 0) return false;
    size_t k = i - 1;
    while (k > 0 && ((unsigned char)s[k] & 0xC0) == 0x80) --k;
    return is_word_cp(utf8_next(s, k));
}

// DR-58 з позиції i: довжина або 0.
size_t label_at(std::string_view s, size_t i) {
    size_t k = i;
    if (k >= s.size() || !upper(s[k])) return 0;
    while (k < s.size() && (upper(s[k]) || digit(s[k]))) ++k;
    if (k >= s.size() || s[k] != '-') return 0;
    size_t d = ++k;
    while (k < s.size() && digit(s[k])) ++k;
    if (k == d || word_at(s, k)) return 0;
    if (k + 1 < s.size() && s[k] == '-' && word_at(s, k + 1)) return 0;   // частина довшого слова
    return k - i;
}

// 7 або 7.2.1 з позиції i: довжина або 0.
size_t number_at(std::string_view s, size_t i) {
    size_t k = i;
    while (k < s.size() && digit(s[k])) ++k;
    if (k == i) return 0;
    while (k + 1 < s.size() && s[k] == '.' && digit(s[k + 1])) {
        ++k;
        while (k < s.size() && digit(s[k])) ++k;
    }
    return word_at(s, k) ? 0 : k - i;
}

constexpr std::string_view SECTION_SIGN = "§";

size_t skip_sign(std::string_view s, size_t i) {
    return s.substr(i, SECTION_SIGN.size()) == SECTION_SIGN ? i + SECTION_SIGN.size() : i;
}

// Блок коду Markdown: ``` чи ~~~ до такої самої чи довшої закривної межі.
struct Fence {
    char ch = 0;
    size_t len = 0;
    // true — рядок належить блоку (разом з межами).
    bool feed(const std::string& l) {
        size_t i = 0;
        while (i < l.size() && i < 3 && l[i] == ' ') ++i;
        size_t k = i;
        while (k < l.size() && (l[k] == '`' || l[k] == '~') && l[k] == l[i]) ++k;
        size_t n = k - i;
        if (!ch) {
            if (n < 3 || (l[i] == '`' && l.find('`', k) != std::string::npos)) return false;
            ch = l[i];
            len = n;
            return true;
        }
        if (n >= len && l[i] == ch && l.find_first_not_of(" \t", k) == std::string::npos) ch = 0;
        return true;
    }
};

// Текст заголовка без розмітки: `код`, **жирне**, [текст](посилання) → текст.
std::string plain_text(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '`' || s[i] == '*' || s[i] == '[') continue;
        if (s[i] == ']') {
            if (i + 1 < s.size() && s[i + 1] == '(') {
                size_t e = s.find(')', i);
                if (e != std::string_view::npos) i = e;
            }
            continue;
        }
        out.push_back(s[i]);
    }
    return trim(out);
}

std::string slug(const std::string& text) {
    std::string out, low = fold_lower(text);
    for (size_t i = 0; i < low.size();) {
        size_t b = i;
        uint32_t cp = utf8_next(low, i);
        if (cp == ' ') out.push_back('-');
        else if (cp == '-' || is_word_cp(cp)) out.append(low, b, i - b);
    }
    return out;
}

bool heading_line(const std::string& l, size_t& from, size_t& to) {
    size_t i = 0;
    while (i < l.size() && i < 3 && l[i] == ' ') ++i;
    size_t h = i;
    while (i < l.size() && l[i] == '#') ++i;
    if (i == h || i - h > 6 || i >= l.size() || (l[i] != ' ' && l[i] != '\t')) return false;
    from = l.find_first_not_of(" \t", i);
    if (from == std::string::npos) return false;
    to = l.find_last_not_of(" \t") + 1;
    // закривні ## у кінці
    size_t k = to;
    while (k > from && l[k - 1] == '#') --k;
    if (k < to && k > from && (l[k - 1] == ' ' || l[k - 1] == '\t')) to = l.find_last_not_of(" \t", k - 1) + 1;
    return to > from;
}

bool doc_ext(std::string_view p) { return ends_with(p, ".md") || ends_with(p, ".markdown"); }

std::string percent_decode(const std::string& s) { return s.find('%') == std::string::npos ? s : uri_to_path(s); }

} // namespace

std::string doc_name(const std::string& path) {
    std::string b = basename_of(path);
    size_t k = 0;
    while (k < b.size() && upper(b[k])) ++k;
    return k >= 2 && k < b.size() && (b[k] == '-' || b[k] == '.') ? b.substr(0, k) : "";
}

std::vector<Heading> parse_headings(const std::vector<std::string>& lines) {
    std::vector<Heading> out;
    std::map<std::string, int> used;
    Fence fence;
    bool open = false;   // збираємо перший абзац останнього заголовка
    for (uint32_t n = 0; n < lines.size(); ++n) {
        const std::string& l = lines[n];
        size_t from = 0, to = 0;
        bool code = fence.feed(l);
        if (code || !heading_line(l, from, to)) {
            if (!open || out.empty()) continue;
            std::string& p = out.back().intro;
            if (l.find_first_not_of(" \t") == std::string::npos) {
                if (!p.empty() && !code) open = false;
            } else if (p.size() < 2000) {
                p += (p.empty() ? "" : "\n") + l;
            }
            continue;
        }
        Heading h;
        h.line = n;
        h.col = uint32_t(from);
        h.end_col = uint32_t(to);
        h.text = plain_text(std::string_view(l).substr(from, to - from));
        std::string a = slug(h.text);
        int k = used[a]++;
        h.anchor = k ? a + "-" + std::to_string(k) : a;
        if (size_t len = label_at(h.text, 0)) h.label = h.text.substr(0, len);
        size_t d = skip_sign(h.text, 0);
        if (size_t len = number_at(h.text, d)) h.number = h.text.substr(d, len);
        out.push_back(std::move(h));
        open = true;
    }
    return out;
}

std::vector<Mention> find_mentions(const std::vector<std::string>& lines, const std::string& doc) {
    std::vector<Mention> out;
    const std::string dir = doc.find('/') == std::string::npos ? "" : dirname_of(doc);
    for (uint32_t n = 0; n < lines.size(); ++n) {
        const std::string& s = lines[n];
        std::vector<std::pair<size_t, size_t>> taken;   // уже розібрані посилання й шляхи
        auto is_taken = [&](size_t i) -> size_t {       // кінець зайнятого проміжку або 0
            for (auto& [a, b] : taken)
                if (i >= a && i < b) return b;
            return 0;
        };
        auto add = [&](size_t a, size_t b, std::string sym) {
            out.push_back({n, uint32_t(a), uint32_t(b), std::move(sym)});
        };
        auto target = [](const std::string& rel, const std::string& anchor) {
            return anchor.empty() ? file_symbol(rel) : heading_symbol(rel, fold_lower(anchor));
        };

        // [текст](шлях#якір) — лише в документах; шлях — від каталогу документа
        if (!doc.empty()) {
            for (size_t p = s.find("]("); p != std::string::npos; p = s.find("](", p + 1)) {
                size_t a = p + 2, b = a;
                while (b < s.size() && s[b] != ')' && s[b] != ' ') ++b;
                std::string link = s.substr(a, b - a);
                if (link.size() > 1 && link.front() == '<' && link.back() == '>') {
                    link = link.substr(1, link.size() - 2);
                    ++a;
                }
                if (link.empty()) continue;
                taken.push_back({a, b});
                if (link.find("://") != std::string::npos || link[0] == '/') continue;
                size_t h = link.find('#');
                std::string path = percent_decode(link.substr(0, h));
                std::string anchor = h == std::string::npos ? "" : percent_decode(link.substr(h + 1));
                if (path.empty() && anchor.empty()) continue;
                std::string rel = path.empty() ? doc : lexically_normal(join(dir, path));
                if (!doc_ext(rel) || starts_with(rel, "../")) continue;
                add(a, a + link.size(), target(rel, anchor));
            }
        }

        // шлях до документа від кореня: doc/x.md або doc/x.md#якір
        if (s.find(".md") != std::string::npos || s.find(".markdown") != std::string::npos) {
            for (size_t i = 0; i < s.size();) {
                size_t a = i;
                while (i < s.size()) {
                    size_t k = i;
                    uint32_t cp = utf8_next(s, k);
                    if (!is_word_cp(cp) && cp != '.' && cp != '-' && cp != '/') break;
                    i = k;
                }
                if (i == a) { utf8_next(s, i); continue; }
                size_t b = i;
                while (b > a && (s[b - 1] == '.' || s[b - 1] == '/' || s[b - 1] == '-')) --b;
                std::string path = s.substr(a, b - a);
                if (is_taken(a) || !doc_ext(path) || path[0] == '/' || path[0] == '.' ||
                    (a > 0 && (s[a - 1] == '~' || s[a - 1] == '*' || s[a - 1] == '$')))
                    continue;
                std::string anchor;
                size_t e = b;
                if (b == i && b < s.size() && s[b] == '#') {
                    size_t k = b + 1;
                    while (k < s.size()) {
                        size_t j = k;
                        uint32_t cp = utf8_next(s, j);
                        if (!is_word_cp(cp) && cp != '-') break;
                        k = j;
                    }
                    anchor = s.substr(b + 1, k - b - 1);
                    if (!anchor.empty()) e = i = k;
                }
                taken.push_back({a, e});
                add(a, e, target(path, anchor));
            }
        }

        // мітки й розділи
        for (size_t i = 0; i < s.size();) {
            if (size_t e = is_taken(i)) { i = e; continue; }
            if (!upper(s[i]) || word_before(s, i) || (i > 0 && s[i - 1] == '-')) { ++i; continue; }
            if (size_t len = label_at(s, i)) {
                add(i, i + len, label_symbol(s.substr(i, len)));
                i += len;
                continue;
            }
            size_t k = i;
            while (k < s.size() && upper(s[k])) ++k;
            if (k - i < 2 || k >= s.size() || s[k] != ' ') { i = k; continue; }
            std::string name = s.substr(i, k - i);
            size_t d = skip_sign(s, k + 1), len = number_at(s, d);
            if (!len) { i = k; continue; }
            add(i, d + len, section_symbol(name, s.substr(d, len)));
            i = d + len;
            // перелік і діапазон: «SPEC 3.3, 7.1.1», «SPEC 8.2–8.3»
            while (true) {
                std::string_view rest = std::string_view(s).substr(i);
                size_t sep = starts_with(rest, ", ") ? 2 : starts_with(rest, "–") ? 3 : starts_with(rest, "-") ? 1 : 0;
                if (!sep) break;
                size_t q = skip_sign(s, i + sep), m = number_at(s, q);
                std::string num = s.substr(q, m);
                if (!m || num.find('.') == std::string::npos) break;
                add(q, q + m, section_symbol(name, num));
                i = q + m;
            }
        }
    }
    return out;
}

namespace {

uint64_t doc_sym(Writer& w, const std::string& scip) {
    bool existed = find_sym_id(w.txn(), scip).has_value();
    uint64_t id = w.intern(scip);
    if (!existed) {
        SymRec r;
        r.scip = scip;
        r.kind = K_HEADING;   // без імені: у пошуку символів — лише самі заголовки
        w.put_sym(id, r);
    }
    return id;
}

bool read_lines(const std::string& path, std::vector<std::string>& lines) {
    FileStat st = stat_file(path);
    if (!st.regular || st.size > MAX_FILE_SIZE) return false;
    auto text = read_file(path);
    if (!text || looks_binary(*text)) return false;
    lines = split_lines(*text);
    return true;
}

} // namespace

bool index_doc(Writer& w, const std::string& path) {
    std::vector<std::string> lines;
    if (!read_lines(path, lines)) return false;
    const std::string rel = to_rel(w.txn().env().root, path);
    uint32_t fid = w.file_id(path);
    w.delete_index_layer(fid);

    auto hs = parse_headings(lines);
    const std::string name = doc_name(path);
    auto def = [&](const std::string& scip, uint32_t line, uint32_t col, uint32_t end) {
        w.add_occ(fid, Occ{line, col, line, end, ROLE_DEF, doc_sym(w, scip)});
    };
    // документ визначено в його першому рядку; якщо це заголовок — на ньому самому
    bool top = !hs.empty() && hs[0].line == 0;
    def(file_symbol(rel), 0, top ? hs[0].col : 0, top ? hs[0].end_col : lines.empty() ? 0 : uint32_t(lines[0].size()));
    for (auto& h : hs) {
        std::string scip = heading_symbol(rel, h.anchor);
        uint64_t id = doc_sym(w, scip);
        SymRec r;
        r.scip = scip;
        r.name = h.text;
        r.kind = K_HEADING;
        r.doc = "**" + h.text + "**" + (h.intro.empty() ? "" : "\n\n" + h.intro);
        w.put_sym(id, r);
        w.add_occ(fid, Occ{h.line, h.col, h.line, h.end_col, ROLE_DEF, id});
        if (!h.label.empty()) def(label_symbol(h.label), h.line, h.col, h.end_col);
        if (!h.number.empty() && !name.empty()) def(section_symbol(name, h.number), h.line, h.col, h.end_col);
    }
    for (auto& m : find_mentions(lines, rel)) {
        bool self = false;
        for (auto& h : hs)
            if (h.line == m.line && !h.label.empty() && m.symbol == label_symbol(h.label)) self = true;
        if (!self) w.add_occ(fid, Occ{m.line, m.col, m.line, m.end_col, 0, doc_sym(w, m.symbol)});
    }

    FileStat st = stat_file(path);
    FileRec f = get_file(w.txn(), fid).value_or(FileRec{});
    f.path = path;
    f.lang = "markdown";
    f.source = SRC_DOCS;
    f.idx_mtime = st.mtime_ns;
    f.idx_size = st.size;
    w.put_file(fid, f);
    return true;
}

size_t add_mentions(Writer& w, const std::string& path) {
    std::vector<std::string> lines;
    auto fid = find_file_id(w.txn(), path);
    if (!fid || !read_lines(path, lines)) return 0;
    auto ms = find_mentions(lines);
    for (auto& m : ms) w.add_occ(*fid, Occ{m.line, m.col, m.line, m.end_col, 0, doc_sym(w, m.symbol)});
    return ms.size();
}

} // namespace lscode
