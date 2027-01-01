#pragma once
// Опис проєкту .lscode.json (SPEC 3.3, DR-55, DR-78) і запити на індексацію (SPEC 7.1.1, DR-54).
#include <json/json.h>

#include <set>
#include <string>
#include <vector>

namespace lscode {

inline constexpr const char* PROJECT_FILE = ".lscode.json";

// Шаблон у семантиці .gitignore: без «/» — ім'я на будь-якій глибині; з «/» — від кореня;
// «*» — у межах каталогу, «**» — будь-яка глибина; «/» в кінці — лише каталог.
// Шаблон, що збігся з каталогом, покриває все під ним.
class Glob {
public:
    explicit Glob(const std::string& pattern);
    // rel — шлях відносно кореня, без «/» на початку; is_dir — rel сам є каталогом.
    bool match(const std::string& rel, bool is_dir = false) const;
    // Каталог (відносно кореня), лише під яким шаблон може щось дати; "" — увесь корінь.
    std::string base_dir() const;

private:
    std::vector<std::string> segs_;
    bool dir_only_ = false;
};

struct Project {
    std::string root;
    Json::Value raw;   // як прочитано: передається індексатору в запиті

    bool rust = false;
    std::string rust_cargo;   // абсолютний шлях Cargo.toml
    std::string rust_dir;     // каталог маніфесту
    bool rust_vendored = false;

    bool cxx = false;
    std::string cxx_compdb;   // абсолютний шлях compdb

    bool docs = false;              // документація (SPEC 7.9, DR-80)
    std::vector<Glob> docs_files;

    bool text = false;
    std::vector<Glob> text_files;

    std::vector<Glob> exclude;

    std::string rel(const std::string& path) const;   // шлях відносно кореня; "" — поза коренем
    bool excluded(const std::string& path) const;
    bool is_text(const std::string& path) const;
    bool is_docs(const std::string& path) const;   // за шаблоном docs і лише Markdown
    bool is_rust(const std::string& path) const;
    // Мови опису, яким належить файл (без перевірки compdb для C/C++: це робить виклик).
    std::vector<std::string> langs_of(const std::string& path, bool in_compdb) const;
    // Файли text і docs за шаблонами мінус exclude (абсолютні шляхи, відсортовані).
    std::vector<std::string> list_text_files(size_t limit = 0) const;
    std::vector<std::string> list_docs_files(size_t limit = 0) const;
};

// Читає <root>/.lscode.json. false — помилка, текст у err.
bool load_project(const std::string& root, Project& out, std::string& err);
// Розбір уже прочитаного JSON; перевіряє шляхи на диску.
bool parse_project(const std::string& root, const Json::Value& v, Project& out, std::string& err);

// compdb: одиниці трансляції.
struct CompdbEntry {
    std::string directory;
    // Справжній шлях, якщо він у проєкті: scip-clang розкриває symlink (SPEC 7.2). Інакше — як назвав compdb.
    std::string file;
    std::vector<std::string> args;    // з "arguments" або розібраного "command"
    Json::Value raw;
};
// Помилки починаються з «cxx.compdb: <шлях від кореня>».
bool read_compdb(const std::string& root, const std::string& path, std::vector<CompdbEntry>& out, std::string& err);

// Що з compdb можна індексувати (SPEC 7.2, DR-79). Вказівники — у entries.
struct CompdbFiles {
    std::vector<const CompdbEntry*> tus;   // файл є і лежить у проєкті; без exclude й повторів
    std::vector<std::string> missing;      // файлу нема на диску
    std::vector<std::string> outside;      // файл є, але поза коренем
    std::vector<std::string> linked;       // у проєкті лише symlink: scip-clang такого файла не індексує
    std::vector<std::string> no_dir;       // нема каталогу, з якого файл компілюють
    std::string dir;                       // перший такий каталог
    size_t total() const {
        return tus.size() + missing.size() + outside.size() + linked.size() + no_dir.size();
    }
    std::vector<std::string> warnings() const;   // про missing, linked і no_dir
    std::string root;
};
// false — жодної одиниці трансляції: compdb не веде до файлів проєкту, текст у err.
bool usable_compdb(const Project& p, const std::vector<CompdbEntry>& entries, CompdbFiles& out, std::string& err);
// Файли TU проєкту; опис без C/C++ — порожньо. false — як в usable_compdb.
bool project_tus(const Project& p, std::set<std::string>& out, std::string& err);
std::vector<std::string> split_command(const std::string& cmd);   // як shell: лапки, «\»

bool is_cxx_header(const std::string& path);
bool is_cxx_source(const std::string& path);
std::string lang_of_path(const std::string& path);

// Запит на індексацію: requests/<час>-<pid>-<n>.json (SPEC 3.2, 7.1.1).
struct Request {
    Json::Value project;
    bool full = true;
    bool changed = false;             // що змінилося після індексації, визначає індексатор (DR-86); тоді full — false
    std::vector<std::string> files;   // абсолютні шляхи
};
bool write_request(const std::string& sdir, const Request& r, std::string& err);
// Забирає всі запити (читає й видаляє), від старших до новіших.
std::vector<Request> take_requests(const std::string& sdir);
bool has_requests(const std::string& sdir);

} // namespace lscode
