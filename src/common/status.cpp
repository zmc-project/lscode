#include "common/status.h"
#include "common/fs.h"

#include <fcntl.h>
#include <sstream>
#include <sys/file.h>
#include <unistd.h>

namespace lscode {

bool indexer_running(const std::string& state_dir) {
    int fd = ::open((state_dir + "/index.lock").c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    bool running = ::flock(fd, LOCK_SH | LOCK_NB) != 0;
    if (!running) ::flock(fd, LOCK_UN);
    ::close(fd);
    return running;
}

static IndexStatus parse_status(const std::optional<std::string>& data) {
    IndexStatus st;
    if (!data) return st;
    Json::CharReaderBuilder b;
    std::string err;
    std::istringstream in(*data);
    if (!Json::parseFromStream(b, in, &st.raw, &err) || !st.raw.isObject()) return st;
    st.state = st.raw.get("state", "idle").asString();
    st.phase = st.raw.get("phase", "").asString();
    st.error = st.raw["error"].isString() ? st.raw["error"].asString() : "";
    return st;
}

IndexStatus read_status(const std::string& state_dir) {
    auto data = read_file(state_dir + "/status.json");
    // «indexing» без індексатора — ще не збій: він міг дописати кінцевий стан і вийти вже після нашого читання.
    // Збій — лише коли й після цього файл той самий; інакше клієнт дістане хибну помилку (SPEC 7.8).
    while (true) {
        IndexStatus st = parse_status(data);
        if (st.state != "indexing" || indexer_running(state_dir)) return st;
        auto again = read_file(state_dir + "/status.json");
        if (again == data) {
            st.state = "failed";
            st.error = "interrupted: the indexer exited without updating the state";
            return st;
        }
        data = std::move(again);
    }
}

void write_status(const std::string& state_dir, const Json::Value& v) {
    Json::StreamWriterBuilder w;
    w["indentation"] = "  ";
    write_file_atomic(state_dir + "/status.json", Json::writeString(w, v) + "\n");
}

} // namespace lscode
