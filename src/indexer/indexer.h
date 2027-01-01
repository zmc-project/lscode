#pragma once
#include "common/store.h"

#include <functional>
#include <set>
#include <string>
#include <vector>

namespace lscode {

struct ImportStats {
    size_t docs = 0;
    size_t skipped = 0;               // документи, відкинуті accept, і файли поза коренем
    size_t occs = 0;
    bool truncated = false;
    std::string error;
    std::vector<std::string> paths;   // імпортовані документи
};

// Імпорт SCIP у відкриту write-транзакцію (SPEC 8.2–8.3). accept — які документи імпортувати
// (порожній — усі): часткова індексація C/C++ і exclude (SPEC 7.2, 7.7). dir — каталог, у якому працював
// Indexer, яким його видно з кореня: шляхи SCIP — відносно нього (DR-78). merge — документи, які в цій самій
// транзакції вже дав попередній SCIP: до них додається лише те, чого ще нема (DR-84).
ImportStats import_scip(Writer& w, const std::string& scip_path, Source src, int64_t indexer_start,
                        const std::string& dir, const std::function<void(const std::string&)>& log,
                        const std::function<bool(const std::string&)>& accept = {},
                        const std::set<std::string>& merge = {});

// lscode-index <State Dir> (SPEC 7.1.2).
int run_indexer(const std::string& sdir);
// lscode-index dump <State Dir> … (SPEC 9.4).
int run_dump(const std::string& sdir, const std::vector<std::string>& args);

} // namespace lscode
