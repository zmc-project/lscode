#pragma once
// Storage на LMDB (SPEC 9). Одне покоління Index = одне LMDB-середовище index.<N>/ (DR-32).
#include <lmdb.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace lscode {

// 2: без file_lines (DR-62); 3: блоки impl, crate, extern "C" (DR-71, 72, 74); 4: шляхи від кореня, документація (DR-78, 80)
constexpr const char* SCHEMA_VERSION = "4";

struct StoreError : std::runtime_error {
    int rc;
    StoreError(const std::string& what, int rc_) : std::runtime_error(what + ": " + mdb_strerror(rc_)), rc(rc_) {}
};

enum Db : int {
    DB_META, DB_FILES, DB_PATHS, DB_SYMS, DB_SYM_IDS, DB_OCC, DB_REFS,
    DB_NAMES, DB_NAME_PARTS, DB_MEMBERS, DB_IMPLS, DB_BASES, DB_WORDS, DB_FILE_WORDS, DB_COUNT
};

// Ролі SCIP.
enum Role : uint32_t { ROLE_DEF = 1, ROLE_IMPORT = 2, ROLE_WRITE = 4, ROLE_READ = 8, ROLE_GENERATED = 16,
                       ROLE_TEST = 32, ROLE_FWD_DEF = 64 };
inline bool is_def_role(uint32_t r) { return r & (ROLE_DEF | ROLE_FWD_DEF); }

enum Source : uint8_t { SRC_NONE = 0, SRC_SCIP_CLANG = 1, SRC_RUST_ANALYZER = 2, SRC_DOCS = 3 };

// Укрупнені види символів (з SCIP Kind або суфікса дескриптора).
enum Kind : uint8_t { K_UNKNOWN = 0, K_NAMESPACE, K_TYPE, K_FUNCTION, K_METHOD, K_FIELD, K_VARIABLE,
                      K_CONSTANT, K_ENUM_MEMBER, K_MACRO, K_PARAMETER, K_TYPE_PARAM, K_MODULE, K_INTERFACE,
                      K_IMPL,       // блок impl Rust (DR-72): без імені в names
                      K_HEADING };  // документація: заголовок, мітка, розділ, документ (DR-80)

struct SymRec {
    std::string scip;
    std::string name;
    uint8_t kind = K_UNKNOWN;
    uint64_t parent = 0;
    uint64_t type_sym = 0;
    std::string sig;
    std::string sig_lang;
    std::string doc;
    uint32_t defs = 0;
    uint32_t refs = 0;
};

struct FileRec {
    std::string path;   // у сховищі — від кореня, тут — абсолютний (DR-78)
    std::string lang;
    uint8_t source = SRC_NONE;
    int64_t idx_mtime = 0;
    uint64_t idx_size = 0;
    int64_t words_mtime = 0;
    uint64_t words_size = 0;
    uint32_t flags = 0;
};

struct Occ {
    uint32_t line, col, end_line, end_col, roles;
    uint64_t sym;
};

struct Ref {
    uint32_t file, line, col, end_line, end_col, roles;
};

// ---------- кодування ключів ----------
void put_be32(std::string& s, uint32_t v);
void put_be64(std::string& s, uint64_t v);
uint32_t get_be32(const void* p);
uint64_t get_be64(const void* p);
std::string exact_key(std::string_view s);    // >400 байт → 0xFF + xxh128 (DR-37)
std::string prefix_key(std::string_view s);   // обрізка до 400 байт по межі символу

// ---------- покоління ----------
int read_current_gen(const std::string& state_dir);
void write_current_gen(const std::string& state_dir, int gen);
std::string gen_dir(const std::string& state_dir, int gen);

class Env {
public:
    // root — корінь проєкту: шляхи в сховищі — відносно нього (DR-78).
    static std::shared_ptr<Env> open(const std::string& dir, const std::string& root, bool create);
    ~Env();
    // Чи це вже відкрите середовище каталогу dir. Перевіряй перед open: двічі в одному процесі його відкривати не можна.
    bool is_open(const std::string& dir) const;
    MDB_env* env = nullptr;
    MDB_dbi dbi[DB_COUNT] = {};
    std::string dir, root;
    bool schema_ok = false;
};

class Txn {
public:
    Txn(Env& env, bool write);
    ~Txn();
    Txn(const Txn&) = delete;
    void commit();
    void abort();
    MDB_txn* raw() { return txn_; }
    Env& env() { return env_; }
    bool write() const { return write_; }

    std::optional<std::string_view> get(Db db, std::string_view key);
    void put(Db db, std::string_view key, std::string_view val);
    bool del(Db db, std::string_view key);
    // Прохід за префіксом ключа; f повертає false — зупинка.
    void scan(Db db, std::string_view prefix, const std::function<bool(std::string_view, std::string_view)>& f);
    // Видалення всіх ключів з префіксом; f (якщо задано) бачить кожен запис перед видаленням.
    void del_prefix(Db db, std::string_view prefix, const std::function<void(std::string_view, std::string_view)>& f = {});

private:
    Env& env_;
    MDB_txn* txn_ = nullptr;
    bool write_;
};

// ---------- серіалізація записів ----------
std::string encode_sym(const SymRec& s);
SymRec decode_sym(std::string_view v);
std::string encode_file(const FileRec& f);
FileRec decode_file(std::string_view v);

// ---------- читання ----------
std::optional<uint32_t> find_file_id(Txn& t, const std::string& path);
std::optional<FileRec> get_file(Txn& t, uint32_t id);
std::optional<SymRec> get_sym(Txn& t, uint64_t id);
std::optional<uint64_t> find_sym_id(Txn& t, std::string_view scip);
std::vector<Occ> occ_on_line(Txn& t, uint32_t file, uint32_t line);
std::vector<Ref> refs_of(Txn& t, uint64_t sym);
std::vector<uint64_t> pairs_of(Txn& t, Db db, uint64_t a);    // impls / bases
void all_files(Txn& t, const std::function<void(uint32_t, const FileRec&)>& f);
// names/name_parts за префіксом у нижньому регістрі: (sym, кількість посилань).
void names_prefix(Txn& t, Db db, std::string_view lower_prefix, size_t limit,
                  const std::function<bool(std::string_view name_lower, uint64_t sym, uint32_t refs)>& f);
void members_of(Txn& t, uint64_t parent, std::string_view lower_prefix,
                const std::function<bool(uint64_t sym)>& f);
void words_prefix(Txn& t, std::string_view lower_prefix, size_t limit,
                  const std::function<bool(std::string_view word, uint32_t count)>& f);
// Слова одного файлу (file_words): (слово, частота у файлі).
void file_words(Txn& t, uint32_t file, const std::function<bool(std::string_view word, uint32_t count)>& f);

// ---------- запис (одна write-транзакція) ----------
class Writer {
public:
    explicit Writer(Txn& t);
    uint32_t file_id(const std::string& path);           // створює, якщо немає
    void put_file(uint32_t id, const FileRec& f);
    uint64_t intern(std::string_view scip);               // створює, якщо немає
    void put_sym(uint64_t id, SymRec rec);               // зберігає лічильники наявного запису
    void add_occ(uint32_t file, const Occ& o);
    void add_pair(Db db, uint64_t a, uint64_t b);
    void delete_index_layer(uint32_t file);              // SPEC 9.3 крок 1
    void delete_words_layer(uint32_t file);              // SPEC 9.3 крок 2
    void delete_file(uint32_t file);                     // усі шари + files/paths
    void add_words(uint32_t file, const std::unordered_map<std::string, uint32_t>& words);
    void apply_deltas();                                 // лічильники і names/name_parts/members (DR-35)
    Txn& txn() { return t_; }

private:
    uint64_t next(const char* key);
    void index_names(uint64_t id, const SymRec& s, bool present);
    Txn& t_;
    std::unordered_map<uint64_t, std::pair<int64_t, int64_t>> deltas_;   // sym → (defs, refs)
};

} // namespace lscode
