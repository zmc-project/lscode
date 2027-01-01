#include "common/symbol.h"
#include "common/store.h"
#include "common/text.h"

namespace lscode {

static bool simple_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '+' ||
           c == '-' || c == '$';
}

// Ім'я: простий ідентифікатор або `…` з `` для буквального бектика.
static bool read_name(std::string_view s, size_t& i, std::string& out) {
    out.clear();
    if (i < s.size() && s[i] == '`') {
        ++i;
        while (i < s.size()) {
            if (s[i] == '`') {
                if (i + 1 < s.size() && s[i + 1] == '`') { out.push_back('`'); i += 2; continue; }
                ++i;
                return true;
            }
            out.push_back(s[i++]);
        }
        return false;
    }
    size_t st = i;
    while (i < s.size() && simple_char(s[i])) ++i;
    out.assign(s.substr(st, i - st));
    return true;
}

std::optional<ParsedSymbol> parse_symbol(std::string_view s) {
    ParsedSymbol p;
    if (s.substr(0, 6) == "local " || s.substr(0, 6) == "local:") {
        p.local = true;
        return p;
    }
    // чотири поля, розділені одинарним пробілом; подвійний пробіл — екранований пробіл
    size_t i = 0;
    for (int f = 0; f < 4; ++f) {
        while (i < s.size()) {
            if (s[i] == ' ') {
                if (i + 1 < s.size() && s[i + 1] == ' ') { i += 2; continue; }
                break;
            }
            ++i;
        }
        if (i >= s.size()) return std::nullopt;
        ++i;   // пробіл
    }
    p.prefix = std::string(s.substr(0, i));
    while (i < s.size()) {
        Descriptor d;
        if (s[i] == '[') {
            ++i;
            if (!read_name(s, i, d.name) || i >= s.size() || s[i] != ']') return std::nullopt;
            ++i;
            d.suffix = '[';
        } else if (s[i] == '(') {
            ++i;
            if (!read_name(s, i, d.name) || i >= s.size() || s[i] != ')') return std::nullopt;
            ++i;
            d.suffix = '(';
        } else {
            if (!read_name(s, i, d.name) || i >= s.size()) return std::nullopt;
            char c = s[i];
            if (c == '(') {
                auto close = s.find(").", i);
                if (close == std::string_view::npos) return std::nullopt;
                d.disamb = std::string(s.substr(i + 1, close - i - 1));
                i = close + 2;
                d.suffix = 'm';
            } else if (c == '/' || c == '#' || c == '.' || c == ':' || c == '!') {
                d.suffix = c;
                ++i;
            } else {
                return std::nullopt;
            }
        }
        p.desc.push_back(std::move(d));
    }
    return p;
}

static std::string escape_name(const std::string& n) {
    bool simple = !n.empty();
    for (char c : n) if (!simple_char(c)) simple = false;
    if (simple) return n;
    std::string out = "`";
    for (char c : n) { if (c == '`') out += "``"; else out.push_back(c); }
    return out + "`";
}

static void append_desc(std::string& out, const Descriptor& d) {
    switch (d.suffix) {
    case '[': out += "[" + escape_name(d.name) + "]"; break;
    case '(': out += "(" + escape_name(d.name) + ")"; break;
    case 'm': out += escape_name(d.name) + "(" + d.disamb + ")."; break;
    default: out += escape_name(d.name); out.push_back(d.suffix);
    }
}

std::string format_symbol(const ParsedSymbol& p, size_t n) {
    std::string out = p.prefix;
    for (size_t i = 0; i < n && i < p.desc.size(); ++i) append_desc(out, p.desc[i]);
    return out;
}

std::string symbol_name(const ParsedSymbol& p) {
    if (is_rust_crate(p)) return crate_name(p);
    for (size_t i = p.desc.size(); i > 0; --i) {
        const auto& d = p.desc[i - 1];
        if (d.suffix == '[' || d.suffix == '(') continue;
        return d.name;
    }
    return p.desc.empty() ? "" : p.desc.back().name;
}

// `Wrap<T>` → Wrap, `&mut foo::Bar` → Bar
static std::string strip_type(std::string t) {
    auto lt = t.find('<');
    if (lt != std::string::npos) t.erase(lt);
    auto sep = t.rfind("::");
    if (sep != std::string::npos) t.erase(0, sep + 2);
    while (!t.empty() && (t[0] == '&' || t[0] == '*' || t[0] == ' ')) t.erase(0, 1);
    if (t.rfind("mut ", 0) == 0) t.erase(0, 4);
    if (t.rfind("dyn ", 0) == 0) t.erase(0, 4);
    return t;
}

// Позиція дескриптора `impl#` і кількість type-param після нього.
static bool find_impl(const ParsedSymbol& p, size_t& at, size_t& nparams) {
    for (size_t i = 0; i + 1 < p.desc.size(); ++i) {
        if (p.desc[i].suffix == '#' && p.desc[i].name == "impl" && p.desc[i + 1].suffix == '[') {
            at = i;
            nparams = 0;
            while (i + 1 + nparams < p.desc.size() && p.desc[i + 1 + nparams].suffix == '[') ++nparams;
            return true;
        }
    }
    return false;
}

std::optional<RustImpl> rust_impl_of(const ParsedSymbol& p) {
    size_t at, np;
    if (!find_impl(p, at, np)) return std::nullopt;
    RustImpl r;
    std::string base = format_symbol(p, at);
    r.block = format_symbol(p, at + 1 + np);
    for (size_t i = at + 1 + np; i < p.desc.size(); ++i) append_desc(r.member, p.desc[i]);
    r.type_name = strip_type(p.desc[at + 1].name);
    r.type_sym = base + escape_name(r.type_name) + "#";
    if (np >= 2) {
        r.trait_name = strip_type(p.desc[at + 2].name);
        r.trait_sym = base + escape_name(r.trait_name) + "#";
        if (!r.member.empty()) r.trait_member = r.trait_sym + r.member;
    }
    return r;
}

bool is_rust_crate(const ParsedSymbol& p) {
    return !p.local && p.desc.size() == 1 && p.desc[0].suffix == '/' && p.desc[0].name == "crate" &&
           starts_with(p.prefix, "rust-analyzer ");
}

std::string crate_name(const ParsedSymbol& p) {
    // `rust-analyzer cargo <crate> <версія> `: третє поле
    size_t a = p.prefix.find(' ');
    a = a == std::string::npos ? a : p.prefix.find(' ', a + 1);
    if (a == std::string::npos) return "";
    size_t b = p.prefix.find(' ', a + 1);
    std::string n = p.prefix.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
    for (char& c : n) if (c == '-') c = '_';
    return n;
}

std::string parent_symbol(const ParsedSymbol& p) {
    if (p.local || p.desc.empty()) return "";
    if (p.desc.size() == 1)   // верхній рівень crate'а — член символу crate'а (DR-74)
        return starts_with(p.prefix, "rust-analyzer ") && !is_rust_crate(p) ? p.prefix + "crate/" : "";
    size_t at, np;
    if (find_impl(p, at, np) && at + 1 + np == p.desc.size() - 1) return rust_impl_of(p)->type_sym;
    // type-param і param не є членами батька
    char last = p.desc.back().suffix;
    if (last == '[' || last == '(') return "";
    return format_symbol(p, p.desc.size() - 1);
}

uint8_t kind_of(int k, const ParsedSymbol& p) {
    switch (k) {
    case 7: case 11: case 49: case 54: case 55: case 59: case 3: case 75: return K_TYPE;   // Class Enum Struct Type TypeAlias Union AssocType
    case 21: case 42: case 53: case 56: return K_INTERFACE;                             // Interface Protocol Trait TypeClass
    case 17: return K_FUNCTION;
    case 9: case 26: case 66: case 67: case 68: case 69: case 70: case 71: case 74: case 76: case 80: case 18: case 45:
        return K_METHOD;
    case 15: case 41: case 77: case 79: case 81: return K_FIELD;
    case 61: case 82: case 60: return K_VARIABLE;
    case 8: return K_CONSTANT;
    case 12: return K_ENUM_MEMBER;
    case 25: return K_MACRO;
    case 37: case 44: case 52: case 38: return K_PARAMETER;
    case 58: return K_TYPE_PARAM;
    case 29: case 30: case 35: case 36: return K_MODULE;
    default: break;
    }
    if (is_rust_crate(p)) return K_MODULE;
    if (p.local || p.desc.empty()) return K_VARIABLE;
    const auto& d = p.desc.back();
    bool parent_is_type = p.desc.size() >= 2 && p.desc[p.desc.size() - 2].suffix == '#';
    switch (d.suffix) {
    case '/': return K_NAMESPACE;
    case '#': return K_TYPE;
    case 'm': return parent_is_type ? K_METHOD : K_FUNCTION;
    case '.': return parent_is_type ? K_FIELD : K_VARIABLE;
    case '!': return K_MACRO;
    case '[': return K_TYPE_PARAM;
    case '(': return K_PARAMETER;
    default: return K_UNKNOWN;
    }
}

bool is_type_kind(uint8_t k) { return k == K_TYPE || k == K_INTERFACE; }

const char* kind_name(uint8_t k) {
    static const char* n[] = {"unknown", "namespace", "type", "function", "method", "field", "variable",
                              "constant", "enum-member", "macro", "parameter", "type-param", "module", "interface",
                              "impl", "heading"};
    return k < sizeof n / sizeof n[0] ? n[k] : "?";
}

} // namespace lscode
