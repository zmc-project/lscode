#include "common/text.h"

namespace lscode {

std::string trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return std::string(s.substr(a, b - a));
}

bool starts_with(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }
bool ends_with(std::string_view s, std::string_view p) {
    return s.size() >= p.size() && s.substr(s.size() - p.size()) == p;
}

uint32_t utf8_next(std::string_view s, size_t& i) {
    unsigned char c = s[i];
    if (c < 0x80) { ++i; return c; }
    int len = (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : (c >= 0xC0) ? 2 : 1;
    if (len == 1 || i + len > s.size()) { ++i; return 0xFFFD; }
    uint32_t cp = c & (0x7F >> len);
    for (int k = 1; k < len; ++k) {
        unsigned char cc = s[i + k];
        if ((cc & 0xC0) != 0x80) { ++i; return 0xFFFD; }
        cp = (cp << 6) | (cc & 0x3F);
    }
    i += len;
    return cp;
}

void utf8_append(std::string& out, uint32_t cp) {
    if (cp < 0x80) out.push_back(char(cp));
    else if (cp < 0x800) { out.push_back(char(0xC0 | (cp >> 6))); out.push_back(char(0x80 | (cp & 0x3F))); }
    else if (cp < 0x10000) {
        out.push_back(char(0xE0 | (cp >> 12))); out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(char(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(char(0xF0 | (cp >> 18))); out.push_back(char(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(char(0x80 | ((cp >> 6) & 0x3F))); out.push_back(char(0x80 | (cp & 0x3F)));
    }
}

size_t char_col_to_byte(std::string_view line, size_t chars) {
    size_t i = 0;
    for (size_t c = 0; c < chars && i < line.size(); ++c) utf8_next(line, i);
    return i;
}

size_t utf16_to_byte(std::string_view line, size_t units) {
    size_t i = 0, u = 0;
    while (i < line.size() && u < units) {
        uint32_t cp = utf8_next(line, i);
        u += cp >= 0x10000 ? 2 : 1;
    }
    return i;
}

size_t byte_to_utf16(std::string_view line, size_t bytes) {
    size_t i = 0, u = 0;
    while (i < line.size() && i < bytes) {
        uint32_t cp = utf8_next(line, i);
        u += cp >= 0x10000 ? 2 : 1;
    }
    return u;
}

size_t byte_to_char(std::string_view line, size_t bytes) {
    size_t i = 0, c = 0;
    while (i < line.size() && i < bytes) { utf8_next(line, i); ++c; }
    return c;
}

static uint32_t lower_cp(uint32_t cp) {
    if (cp >= 'A' && cp <= 'Z') return cp + 32;
    if (cp < 0x80) return cp;
    if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) return cp + 32;
    if (cp >= 0x410 && cp <= 0x42F) return cp + 32;
    if (cp >= 0x400 && cp <= 0x40F) return cp + 80;
    if (cp == 0x490) return 0x491;
    return cp;
}

static bool is_upper_cp(uint32_t cp) { return lower_cp(cp) != cp; }

std::string fold_lower(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = s[i];
        if (c < 0x80) { out.push_back((c >= 'A' && c <= 'Z') ? char(c + 32) : char(c)); ++i; continue; }
        utf8_append(out, lower_cp(utf8_next(s, i)));
    }
    return out;
}

bool has_upper(std::string_view s) {
    size_t i = 0;
    while (i < s.size())
        if (is_upper_cp(utf8_next(s, i))) return true;
    return false;
}

bool is_word_cp(uint32_t cp) {
    if (cp < 0x80) return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') || (cp >= '0' && cp <= '9') || cp == '_';
    if (cp == 0xFFFD || cp == 0xD7 || cp == 0xF7) return false;
    if (cp < 0xC0) return false;                      // Latin-1 символи, NBSP
    if (cp >= 0x2000 && cp <= 0x2BFF) return false;   // пунктуація, стрілки, математика, рамки
    if (cp >= 0x3000 && cp <= 0x303F) return false;   // CJK пунктуація
    if (cp >= 0xFE00 && cp <= 0xFE0F) return false;
    if (cp >= 0x1F000) return false;                  // емодзі
    return true;
}

bool is_ident_start_cp(uint32_t cp) { return !(cp >= '0' && cp <= '9'); }

std::vector<std::string> name_parts(std::string_view name) {
    std::vector<uint32_t> cps;
    for (size_t i = 0; i < name.size();) cps.push_back(utf8_next(name, i));
    std::vector<std::string> parts;
    std::string cur;
    auto flush = [&] {
        if (!cur.empty()) parts.push_back(fold_lower(cur));
        cur.clear();
    };
    auto digit = [](uint32_t c) { return c >= '0' && c <= '9'; };
    for (size_t k = 0; k < cps.size(); ++k) {
        uint32_t c = cps[k];
        if (c == '_' || !is_word_cp(c)) { flush(); continue; }
        if (!cur.empty()) {
            uint32_t p = cps[k - 1];
            bool next_lower = k + 1 < cps.size() && is_word_cp(cps[k + 1]) && !digit(cps[k + 1]) &&
                              cps[k + 1] != '_' && !is_upper_cp(cps[k + 1]);
            if (digit(c) != digit(p)) flush();                                  // abc12 → abc, 12
            else if (is_upper_cp(c) && !is_upper_cp(p)) flush();                // getType → get, Type
            else if (is_upper_cp(c) && is_upper_cp(p) && next_lower) flush();   // HTTPServer → HTTP, Server
        }
        utf8_append(cur, c);
    }
    flush();
    return parts;
}

} // namespace lscode
