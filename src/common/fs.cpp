#include "common/fs.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace lscode {

bool file_exists(const std::string& p) {
    struct stat st;
    return ::stat(p.c_str(), &st) == 0;
}

std::optional<std::string> read_file(const std::string& p) {
    int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return std::nullopt;
    std::string out;
    char buf[65536];
    while (true) {
        ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0) { ::close(fd); return std::nullopt; }
        if (n == 0) break;
        out.append(buf, n);
    }
    ::close(fd);
    return out;
}

bool write_file_atomic(const std::string& p, const std::string& data) {
    std::string tmp = p + ".tmp." + std::to_string(::getpid());
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    size_t off = 0;
    while (off < data.size()) {
        ssize_t n = ::write(fd, data.data() + off, data.size() - off);
        if (n <= 0) { ::close(fd); ::unlink(tmp.c_str()); return false; }
        off += n;
    }
    ::close(fd);
    if (::rename(tmp.c_str(), p.c_str()) != 0) { ::unlink(tmp.c_str()); return false; }
    return true;
}

FileStat stat_file(const std::string& p) {
    FileStat fs;
    struct stat st;
    if (::stat(p.c_str(), &st) != 0) return fs;
    fs.exists = true;
    fs.regular = S_ISREG(st.st_mode);
    fs.size = st.st_size;
    fs.mtime_ns = int64_t(st.st_mtim.tv_sec) * 1000000000LL + st.st_mtim.tv_nsec;
    return fs;
}

int64_t now_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return int64_t(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

std::string iso_time(int64_t ns) {
    time_t t = ns / 1000000000LL;
    struct tm tm;
    localtime_r(&t, &tm);
    char buf[64];
    strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S%z", &tm);
    std::string s = buf;
    if (s.size() >= 5) s.insert(s.size() - 2, ":");
    return s;
}

std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    size_t start = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\n') {
            size_t end = i;
            if (end > start && text[end - 1] == '\r') --end;
            lines.emplace_back(text, start, end - start);
            start = i + 1;
        }
    }
    size_t end = text.size();
    if (end > start && text[end - 1] == '\r') --end;
    lines.emplace_back(text, start, end - start);
    return lines;
}

std::optional<std::string> read_line(const std::string& path, int line) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::string s;
    for (int i = 0; std::getline(in, s); ++i) {
        if (i == line) {
            if (!s.empty() && s.back() == '\r') s.pop_back();
            return s;
        }
    }
    return std::nullopt;
}

void remove_tree(const std::string& p) {
    std::error_code ec;
    std::filesystem::remove_all(p, ec);
}

void make_dirs(const std::string& p) {
    std::error_code ec;
    std::filesystem::create_directories(p, ec);
}

} // namespace lscode
