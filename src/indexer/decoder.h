#pragma once
// Потоковий декодер SCIP (Protobuf wire format) поверх mmap — без libprotobuf (SPEC 8.1, DR-17).
#include "common/paths.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace lscode {

struct ScipOcc {
    int sl = 0, sc = 0, el = 0, ec = 0;
    std::string symbol;
    uint32_t roles = 0;
};

struct ScipRel {
    std::string symbol;
    bool is_reference = false, is_implementation = false, is_type_definition = false, is_definition = false;
};

struct ScipSym {
    std::string symbol;
    std::vector<std::string> docs;
    int kind = 0;
    std::string display;
    std::string sig;        // signature_documentation.text
    std::string sig_lang;   // signature_documentation.language
    std::string enclosing;
    std::vector<ScipRel> rels;
};

struct ScipDoc {
    std::string relative_path;
    std::string language;
    int position_encoding = 0;   // 1 = UTF-8 байти, 2 = UTF-16, 3 = UTF-32
    std::vector<ScipOcc> occs;
    std::vector<ScipSym> syms;
};

struct ScipMeta {
    std::string project_root;   // file:// URI
    std::string tool;
    int text_encoding = 0;
};

struct ScipResult {
    size_t docs = 0;
    bool truncated = false;     // файл обірвано або пошкоджено; цілі документи до цього місця віддано
    std::string error;
};

// Читає файл; кожен документ віддається лише після повного успішного розбору (DR-33).
ScipResult read_scip(const std::string& path,
                     const std::function<void(const ScipMeta&)>& on_meta,
                     const std::function<void(ScipDoc&&)>& on_doc,
                     const std::function<void(ScipSym&&)>& on_external = {});

} // namespace lscode
