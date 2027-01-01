#pragma once
#include <json/json.h>
#include <string>

namespace lscode {

// status.json (SPEC 7.8). Читання з перевіркою на завислість (DR-41).
struct IndexStatus {
    std::string state = "idle";   // idle | indexing | failed
    std::string phase;
    std::string error;
    Json::Value raw;
};

IndexStatus read_status(const std::string& state_dir);
void write_status(const std::string& state_dir, const Json::Value& v);

// true — індексатор зараз тримає index.lock.
bool indexer_running(const std::string& state_dir);

} // namespace lscode
