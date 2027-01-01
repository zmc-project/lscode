#include "common/tools.h"
#include "common/paths.h"
#include "lscode_config.h"

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace lscode {

bool is_executable(const std::string& path) {
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && ::access(path.c_str(), X_OK) == 0;
}

std::string scip_clang_path() {
    return std::string(LSCODE_LIBEXECDIR) + "/scip-clang";
}

std::string indexer_path() {
    std::string near = dirname_of(self_exe()) + "/lscode-index";
    if (is_executable(near)) return near;
    return std::string(LSCODE_LIBEXECDIR) + "/lscode-index";
}

// stdin — файл у пам'яті, а не pipe: програма, що пише, не дочитавши, не заблокує нас.
static int stdin_file(const std::string& data) {
    int fd = memfd_create("lscode-stdin", MFD_CLOEXEC);
    size_t done = 0;
    while (fd >= 0 && done < data.size()) {
        ssize_t n = ::write(fd, data.data() + done, data.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(fd); return -1; }
        done += size_t(n);
    }
    if (fd >= 0) lseek(fd, 0, SEEK_SET);
    return fd;
}

bool run_capture(const std::vector<std::string>& argv, const std::string& cwd, std::string& out, const std::string* in,
                 const std::vector<std::string>* env, bool keep_stderr) {
    // Усе, що виділяє пам'ять, — до fork: сервер багатопотоковий (DR-57).
    std::vector<char*> a;
    for (auto& s : argv) a.push_back(const_cast<char*>(s.c_str()));
    a.push_back(nullptr);
    std::vector<char*> e;
    if (env) {
        for (auto& s : *env) e.push_back(const_cast<char*>(s.c_str()));
        e.push_back(nullptr);
    }
    char** envp = env ? e.data() : environ;
    out.clear();
    int ifd = -1;
    if (in && (ifd = stdin_file(*in)) < 0) return false;
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) { if (ifd >= 0) close(ifd); return false; }
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); if (ifd >= 0) close(ifd); return false; }
    if (pid == 0) {
        dup2(fds[1], 1);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) { dup2(devnull, 0); if (!keep_stderr) dup2(devnull, 2); }
        if (ifd >= 0) dup2(ifd, 0);
        if (!cwd.empty() && chdir(cwd.c_str()) != 0) _exit(127);
        execve(a[0], a.data(), envp);
        _exit(127);
    }
    close(fds[1]);
    if (ifd >= 0) close(ifd);
    char buf[65536];
    ssize_t n;
    while ((n = read(fds[0], buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR))
        if (n > 0) out.append(buf, size_t(n));
    close(fds[0]);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

static std::string find_rustup() {
    std::string p = which("rustup");
    if (!p.empty()) return p;
    // клієнт може бути запущений без ~/.cargo/bin у PATH
    const char* ch = std::getenv("CARGO_HOME");
    const char* home = std::getenv("HOME");
    std::string cand = ch && *ch ? std::string(ch) + "/bin/rustup" : home ? std::string(home) + "/.cargo/bin/rustup" : "";
    return !cand.empty() && is_executable(cand) ? cand : "";
}

std::string rust_analyzer_path(const std::string& manifest_dir, std::string* install) {
    std::string rustup = find_rustup();
    if (!rustup.empty()) {
        std::string out;
        if (run_capture({rustup, "which", "rust-analyzer"}, manifest_dir, out)) {
            while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.pop_back();
            if (!out.empty() && is_executable(out)) return out;
        }
        if (install) *install = "rustup component add rust-analyzer";
        return "";
    }
    const char* sys = "/usr/bin/rust-analyzer";
    if (is_executable(sys)) return sys;
    if (install) *install = "sudo apt install rust-analyzer";
    return "";
}

std::string which(const std::string& name) {
    if (name.find('/') != std::string::npos) return is_executable(name) ? name : "";
    const char* path = std::getenv("PATH");
    if (!path) return "";
    std::string p = path;
    size_t start = 0;
    while (start <= p.size()) {
        size_t end = p.find(':', start);
        if (end == std::string::npos) end = p.size();
        std::string dir = p.substr(start, end - start);
        if (!dir.empty()) {
            std::string cand = dir + "/" + name;
            if (is_executable(cand)) return cand;
        }
        start = end + 1;
    }
    return "";
}

} // namespace lscode
