#include "common/paths.h"
#include "common/fs.h"

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace lscode {

std::string real_path(const std::string& p) {
    char buf[PATH_MAX];
    if (::realpath(p.c_str(), buf)) return buf;
    std::error_code ec;
    auto abs = fs::absolute(p, ec);
    return ec ? p : abs.lexically_normal().string();
}

std::string join(const std::string& a, const std::string& b) {
    if (b.empty()) return a;
    if (b[0] == '/' || a.empty()) return b;
    if (a.back() == '/') return a + b;
    return a + "/" + b;
}

std::string dirname_of(const std::string& p) {
    auto pos = p.find_last_of('/');
    if (pos == std::string::npos) return ".";
    if (pos == 0) return "/";
    return p.substr(0, pos);
}

std::string basename_of(const std::string& p) {
    auto pos = p.find_last_of('/');
    return pos == std::string::npos ? p : p.substr(pos + 1);
}

std::string lexically_normal(const std::string& p) {
    auto s = fs::path(p).lexically_normal().string();
    if (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

bool is_under(const std::string& path, const std::string& dir) {
    if (dir == "/") return true;
    return path.size() >= dir.size() && path.compare(0, dir.size(), dir) == 0 &&
           (path.size() == dir.size() || path[dir.size()] == '/');
}

std::string project_path(const std::string& root, const std::string& path) {
    std::string p = lexically_normal(path);
    if (is_under(p, root)) return p;
    // той самий корінь, відкритий через symlink
    for (std::string d = dirname_of(p); d != "/" && d != "."; d = dirname_of(d))
        if (real_path(d) == root) return lexically_normal(root + p.substr(d.size()));
    std::string r = real_path(p);
    return is_under(r, root) ? r : "";
}

std::string to_rel(const std::string& root, const std::string& path) {
    if (!is_under(path, root) || path.size() == root.size()) return "";
    return root == "/" ? path.substr(1) : path.substr(root.size() + 1);
}

std::string from_rel(const std::string& root, const std::string& rel) { return join(root, rel); }

std::string state_dir(const std::string& root) {
    std::string dir = join(root, ".lscode");
    std::error_code ec;
    fs::create_directories(dir, ec);
    std::string ignore = dir + "/.gitignore";
    if (!file_exists(ignore)) write_file_atomic(ignore, "*\n");   // git ігнорує весь каталог (DR-69)
    return dir;
}

std::string self_exe() {
    char buf[PATH_MAX];
    ssize_t n = ::readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return "lscode";
    buf[n] = 0;
    return buf;
}

static int hexv(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool is_file_uri(const std::string& uri) { return uri.rfind("file:///", 0) == 0; }

std::string uri_to_path(const std::string& uri) {
    std::string s = uri;
    if (s.rfind("file://", 0) == 0) s = s.substr(7);
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && hexv(s[i + 1]) >= 0 && hexv(s[i + 2]) >= 0) {
            out.push_back(char(hexv(s[i + 1]) * 16 + hexv(s[i + 2])));
            i += 2;
        } else out.push_back(s[i]);
    }
    if (out.size() > 1 && out.back() == '/') out.pop_back();
    return out;
}

std::string path_to_uri(const std::string& path) {
    static const char* hex = "0123456789ABCDEF";
    std::string out = "file://";
    for (unsigned char c : path) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/' || c == '-' ||
            c == '_' || c == '.' || c == '~' || c >= 0x80) out.push_back(char(c));
        else { out.push_back('%'); out.push_back(hex[c >> 4]); out.push_back(hex[c & 15]); }
    }
    return out;
}

} // namespace lscode
