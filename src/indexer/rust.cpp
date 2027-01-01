#include "indexer/rust.h"
#include "common/paths.h"
#include "common/tools.h"

#include <json/json.h>
#include <sstream>

namespace lscode {

bool cargo_crates(const std::string& rust_analyzer, const std::string& manifest, std::vector<Crate>& out,
                  std::string& err) {
    std::string cargo = dirname_of(rust_analyzer) + "/cargo";
    if (!is_executable(cargo)) { err = "no cargo next to " + rust_analyzer; return false; }
    std::string data;
    if (!run_capture({cargo, "metadata", "--no-deps", "--format-version", "1", "--offline", "--manifest-path", manifest},
                     dirname_of(manifest), data)) {
        err = "cargo metadata failed";
        return false;
    }
    Json::CharReaderBuilder b;
    Json::Value v;
    std::string e;
    std::istringstream in(data);
    if (!Json::parseFromStream(b, in, &v, &e) || !v["packages"].isArray()) {
        err = "cargo metadata: not valid JSON";
        return false;
    }
    for (auto& p : v["packages"]) {
        Crate c;
        c.name = p["name"].asString();
        c.dir = lexically_normal(dirname_of(p["manifest_path"].asString()));
        out.push_back(c);
    }
    return true;
}

const Crate* crate_of(const std::vector<Crate>& crates, const std::string& path) {
    const Crate* best = nullptr;
    for (auto& c : crates)
        if (is_under(path, c.dir) && (!best || c.dir.size() > best->dir.size())) best = &c;
    return best;
}

} // namespace lscode
