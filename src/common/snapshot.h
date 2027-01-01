#pragma once
// Знімок файлів на момент індексації і те, що змінилося після неї (SPEC 7.10, DR-85, DR-86).
#include "common/project.h"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace lscode {

inline constexpr const char* GIT_INSTALL = "git is not installed: sudo apt install git";

struct Changes {
    bool known = false;               // false — порівнювати нема з чим: знімка нема або опис відтоді змінився
    uint64_t lines = 0;               // додані плюс видалені
    std::vector<std::string> files;   // абсолютні шляхи, разом із новими й видаленими
};

// Знімок одного покоління Index: власний каталог git у index.<N>/snapshot. `.git` проєкту не чіпати:
// прибрати звідти лише своє git не вміє (DR-85).
class Snapshot {
public:
    // tus — файли compdb (Project не знає, які .c/.cpp належать проєкту).
    Snapshot(const Project& p, std::set<std::string> tus, const std::string& gen_dir);

    // Лише читає: сервер викликає це поруч з індексатором, що пише.
    bool changes(Changes& out, std::string& err) const;

    // Індексатор. prepare — до запуску Indexer'ів, commit — після імпорту: файл, змінений під час індексації,
    // має лишитися зміненим. Файли видів із failed зостаються, якими були в попередньому знімку.
    bool prepare(bool full, const std::set<std::string>& files, std::string& err);
    bool commit(const std::set<std::string>& failed, std::string& err);

private:
    bool git(const std::vector<std::string>& args, const std::string& index, const std::string* in, std::string& out,
             std::string& err) const;
    bool covered(const std::string& path) const;
    bool known() const;
    // Файли покриття на диску, яких нема в index; порожній index — усі.
    bool untracked(const std::string& index, std::vector<std::string>& out, std::string& err) const;

    const Project& p_;
    std::set<std::string> tus_;
    std::string dir_, index_, next_;
    std::set<std::string> pass_;   // файли, які оновлює prepare
    bool prepared_ = false, full_ = false;
};

} // namespace lscode
