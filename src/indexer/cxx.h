#pragma once
// C/C++: одиниці трансляції, залежності від заголовків, compdb для scip-clang (SPEC 7.2).
#include "common/project.h"
#include "common/store.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace lscode {

// TU → заголовки проєкту, які вона включає. Живе в каталозі покоління: index.<N>/cxx-deps.json.
struct CxxDeps {
    std::map<std::string, std::vector<std::string>> tu;
    bool known = false;   // залежності рахувались (є файл)

    // У файлі шляхи — від кореня (DR-78).
    static CxxDeps load(const std::string& path, const std::string& root);
    bool save(const std::string& path, const std::string& root) const;
    std::set<std::string> includers(const std::string& header) const;
};

// Заголовки під root, які включає TU: препроцесор компілятора з compdb (-MM -MG). nullopt — не вдалося.
std::optional<std::vector<std::string>> tu_headers(const CompdbEntry& e, const std::string& root);
// Те саме для набору TU паралельно; результат записується в deps (TU без результату — порожній список).
void compute_deps(const std::vector<const CompdbEntry*>& tus, const std::string& root, CxxDeps& deps, int jobs);

// compdb для scip-clang з обраних записів, як є (SPEC 7.2, DR-58).
bool write_compdb(const std::string& path, const std::vector<const CompdbEntry*>& tus);

// Одиниця C, а не C++ (DR-71, DR-84).
bool is_c_unit(const std::string& path);

// DR-71: посилання на сутності C в документах C++, яких scip-clang не дає (extern "C"). c_files — файли
// одиниць C: самі `.c` і заголовки, які вони включають. Повертає кількість посилань.
size_t link_c_names(Writer& w, const std::vector<std::string>& paths, const std::set<std::string>& c_files);

} // namespace lscode
