#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace lscode {

bool file_exists(const std::string& p);
std::optional<std::string> read_file(const std::string& p);
// Атомарний запис: <p>.tmp.<pid> поруч, потім rename (SPEC 3.2, DR-41).
bool write_file_atomic(const std::string& p, const std::string& data);

struct FileStat {
    int64_t mtime_ns = 0;
    uint64_t size = 0;
    bool exists = false;
    bool regular = false;
};
FileStat stat_file(const std::string& p);
int64_t now_ns();
std::string iso_time(int64_t ns);   // 2026-11-17T10:12:03+02:00

// Розбиття тексту на рядки: \n або \r\n; \r не входить у рядок (SPEC 11).
std::vector<std::string> split_lines(const std::string& text);
// Читає один рядок файлу (0-базовий) — для перерахунку колонок.
std::optional<std::string> read_line(const std::string& path, int line);

void remove_tree(const std::string& p);
void make_dirs(const std::string& p);

} // namespace lscode
