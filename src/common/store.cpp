#include "common/store.h"
#include "common/fs.h"
#include "common/paths.h"
#include "common/text.h"

#include <cstring>
#include <sys/stat.h>
#include <xxhash.h>

namespace lscode {

// ---------- кодування ----------

void put_be32(std::string& s, uint32_t v) {
    char b[4] = {char(v >> 24), char(v >> 16), char(v >> 8), char(v)};
    s.append(b, 4);
}
void put_be64(std::string& s, uint64_t v) {
    put_be32(s, uint32_t(v >> 32));
    put_be32(s, uint32_t(v));
}
uint32_t get_be32(const void* p) {
    auto b = static_cast<const unsigned char*>(p);
    return (uint32_t(b[0]) << 24) | (uint32_t(b[1]) << 16) | (uint32_t(b[2]) << 8) | b[3];
}
uint64_t get_be64(const void* p) {
    auto b = static_cast<const unsigned char*>(p);
    return (uint64_t(get_be32(b)) << 32) | get_be32(b + 4);
}

static constexpr size_t KEY_MAX = 400;

std::string exact_key(std::string_view s) {
    if (s.size() <= KEY_MAX && (s.empty() || (unsigned char)s[0] != 0xFF)) return std::string(s);
    XXH128_hash_t h = XXH3_128bits(s.data(), s.size());
    std::string k(1, char(0xFF));
    put_be64(k, h.high64);
    put_be64(k, h.low64);
    return k;
}

std::string prefix_key(std::string_view s) {
    if (s.size() <= KEY_MAX) return std::string(s);
    size_t n = KEY_MAX;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) --n;   // не різати символ UTF-8
    return std::string(s.substr(0, n));
}

// varint-серіалізація
namespace {
struct W {
    std::string s;
    void u(uint64_t v) { while (v >= 0x80) { s.push_back(char(v | 0x80)); v >>= 7; } s.push_back(char(v)); }
    void i(int64_t v) { u((uint64_t(v) << 1) ^ uint64_t(v >> 63)); }
    void str(std::string_view v) { u(v.size()); s.append(v); }
};
struct R {
    std::string_view s;
    size_t p = 0;
    uint64_t u() {
        uint64_t r = 0; int sh = 0;
        while (p < s.size()) { unsigned char c = s[p++]; r |= uint64_t(c & 0x7F) << sh; if (c < 0x80) break; sh += 7; }
        return r;
    }
    int64_t i() { uint64_t v = u(); return int64_t(v >> 1) ^ -int64_t(v & 1); }
    std::string str() {
        size_t n = u();
        if (p + n > s.size()) n = s.size() - p;
        std::string r(s.substr(p, n));
        p += n;
        return r;
    }
};
}

std::string encode_sym(const SymRec& x) {
    W w;
    w.u(1);
    w.str(x.scip); w.str(x.name); w.u(x.kind); w.u(x.parent); w.u(x.type_sym);
    w.str(x.sig); w.str(x.sig_lang); w.str(x.doc); w.u(x.defs); w.u(x.refs);
    return w.s;
}
SymRec decode_sym(std::string_view v) {
    R r{v};
    SymRec x;
    r.u();
    x.scip = r.str(); x.name = r.str(); x.kind = uint8_t(r.u()); x.parent = r.u(); x.type_sym = r.u();
    x.sig = r.str(); x.sig_lang = r.str(); x.doc = r.str(); x.defs = uint32_t(r.u()); x.refs = uint32_t(r.u());
    return x;
}
std::string encode_file(const FileRec& f) {
    W w;
    w.u(1);
    w.str(f.path); w.str(f.lang); w.u(f.source); w.i(f.idx_mtime); w.u(f.idx_size);
    w.i(f.words_mtime); w.u(f.words_size); w.u(f.flags);
    return w.s;
}
FileRec decode_file(std::string_view v) {
    R r{v};
    FileRec f;
    r.u();
    f.path = r.str(); f.lang = r.str(); f.source = uint8_t(r.u()); f.idx_mtime = r.i(); f.idx_size = r.u();
    f.words_mtime = r.i(); f.words_size = r.u(); f.flags = uint32_t(r.u());
    return f;
}

// ---------- покоління ----------

int read_current_gen(const std::string& sdir) {
    auto d = read_file(sdir + "/current");
    if (!d) return 0;
    try { return std::stoi(*d); } catch (...) { return 0; }
}
void write_current_gen(const std::string& sdir, int gen) {
    write_file_atomic(sdir + "/current", std::to_string(gen) + "\n");
}
std::string gen_dir(const std::string& sdir, int gen) { return sdir + "/index." + std::to_string(gen); }

// ---------- Env / Txn ----------

static const char* DB_LABELS[DB_COUNT] = {"meta", "files", "paths", "syms", "sym_ids", "occ", "refs",
                                         "names", "name_parts", "members", "impls", "bases", "words", "file_words"};

std::shared_ptr<Env> Env::open(const std::string& dir, const std::string& root, bool create) {
    if (create) make_dirs(dir);
    else if (!file_exists(dir + "/data.mdb")) return nullptr;
    auto e = std::make_shared<Env>();
    e->dir = dir;
    e->root = root;
    int rc = mdb_env_create(&e->env);
    if (rc) throw StoreError("mdb_env_create", rc);
    mdb_env_set_maxdbs(e->env, 16);
    mdb_env_set_mapsize(e->env, size_t(64) << 30);   // DR-20
    // Сервер лише читає (DR-57): середовище без create — MDB_RDONLY.
    rc = mdb_env_open(e->env, dir.c_str(), MDB_NOTLS | (create ? 0u : unsigned(MDB_RDONLY)), 0644);
    if (rc) throw StoreError("mdb_env_open " + dir, rc);

    MDB_txn* txn;
    rc = mdb_txn_begin(e->env, nullptr, create ? 0 : MDB_RDONLY, &txn);
    if (rc) throw StoreError("mdb_txn_begin", rc);
    for (int i = 0; i < DB_COUNT; ++i) {
        rc = mdb_dbi_open(txn, DB_LABELS[i], create ? MDB_CREATE : 0, &e->dbi[i]);
        if (rc) {
            mdb_txn_abort(txn);
            if (!create && rc == MDB_NOTFOUND) return e;   // порожнє/чуже середовище: schema_ok = false
            throw StoreError(std::string("mdb_dbi_open ") + DB_LABELS[i], rc);
        }
    }
    MDB_val k{6, (void*)"schema"}, v;
    rc = mdb_get(txn, e->dbi[DB_META], &k, &v);
    if (rc == 0) e->schema_ok = std::string_view((char*)v.mv_data, v.mv_size) == SCHEMA_VERSION;
    else if (create) {
        MDB_val sv{std::strlen(SCHEMA_VERSION), (void*)SCHEMA_VERSION};
        mdb_put(txn, e->dbi[DB_META], &k, &sv, 0);
        e->schema_ok = true;
    }
    // commit і для read-only: дескриптори баз, відкриті в скасованій транзакції, LMDB закриває
    rc = mdb_txn_commit(txn);
    if (rc) throw StoreError("mdb_txn_commit", rc);
    return e;
}

bool Env::is_open(const std::string& d) const {
    if (dir != d) return false;
    // Той самий шлях — ще не той самий файл: після видалення .lscode/ покоління нумеруються з початку.
    mdb_filehandle_t fd;
    struct stat a, b;
    return mdb_env_get_fd(env, &fd) == 0 && ::fstat(fd, &a) == 0 && ::stat((d + "/data.mdb").c_str(), &b) == 0 &&
           a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

Env::~Env() {
    if (env) mdb_env_close(env);
}

Txn::Txn(Env& env, bool write) : env_(env), write_(write) {
    int rc = mdb_txn_begin(env.env, nullptr, write ? 0 : MDB_RDONLY, &txn_);
    if (rc) throw StoreError("mdb_txn_begin", rc);
}
Txn::~Txn() { abort(); }
void Txn::commit() {
    if (!txn_) return;
    int rc = mdb_txn_commit(txn_);
    txn_ = nullptr;
    if (rc) throw StoreError("mdb_txn_commit", rc);
}
void Txn::abort() {
    if (txn_) mdb_txn_abort(txn_);
    txn_ = nullptr;
}

static MDB_val mv(std::string_view s) { return MDB_val{s.size(), (void*)s.data()}; }
static std::string_view sv(const MDB_val& v) { return std::string_view((const char*)v.mv_data, v.mv_size); }

std::optional<std::string_view> Txn::get(Db db, std::string_view key) {
    MDB_val k = mv(key), v;
    int rc = mdb_get(txn_, env_.dbi[db], &k, &v);
    if (rc == MDB_NOTFOUND) return std::nullopt;
    if (rc) throw StoreError("mdb_get", rc);
    return sv(v);
}
void Txn::put(Db db, std::string_view key, std::string_view val) {
    MDB_val k = mv(key), v = mv(val);
    int rc = mdb_put(txn_, env_.dbi[db], &k, &v, 0);
    if (rc) throw StoreError(std::string("mdb_put ") + DB_LABELS[db], rc);
}
bool Txn::del(Db db, std::string_view key) {
    MDB_val k = mv(key);
    int rc = mdb_del(txn_, env_.dbi[db], &k, nullptr);
    if (rc == MDB_NOTFOUND) return false;
    if (rc) throw StoreError("mdb_del", rc);
    return true;
}

void Txn::scan(Db db, std::string_view prefix, const std::function<bool(std::string_view, std::string_view)>& f) {
    MDB_cursor* c;
    int rc = mdb_cursor_open(txn_, env_.dbi[db], &c);
    if (rc) throw StoreError("mdb_cursor_open", rc);
    MDB_val k = mv(prefix), v;
    rc = prefix.empty() ? mdb_cursor_get(c, &k, &v, MDB_FIRST) : mdb_cursor_get(c, &k, &v, MDB_SET_RANGE);
    while (rc == 0) {
        std::string_view key = sv(k);
        if (key.substr(0, prefix.size()) != prefix) break;
        if (!f(key, sv(v))) break;
        rc = mdb_cursor_get(c, &k, &v, MDB_NEXT);
    }
    mdb_cursor_close(c);
}

void Txn::del_prefix(Db db, std::string_view prefix, const std::function<void(std::string_view, std::string_view)>& f) {
    MDB_cursor* c;
    int rc = mdb_cursor_open(txn_, env_.dbi[db], &c);
    if (rc) throw StoreError("mdb_cursor_open", rc);
    MDB_val k = mv(prefix), v;
    rc = mdb_cursor_get(c, &k, &v, MDB_SET_RANGE);
    while (rc == 0) {
        std::string_view key = sv(k);
        if (key.substr(0, prefix.size()) != prefix) break;
        if (f) f(key, sv(v));
        rc = mdb_cursor_del(c, 0);
        if (rc) { mdb_cursor_close(c); throw StoreError("mdb_cursor_del", rc); }
        // Після mdb_cursor_del LMDB ставить прапорець C_DEL, і MDB_NEXT повертає запис,
        // що зайняв місце видаленого, не пропускаючи його.
        rc = mdb_cursor_get(c, &k, &v, MDB_NEXT);
    }
    mdb_cursor_close(c);
}

// ---------- читання ----------

static std::string be32s(uint32_t v) { std::string s; put_be32(s, v); return s; }
static std::string be64s(uint64_t v) { std::string s; put_be64(s, v); return s; }

std::optional<uint32_t> find_file_id(Txn& t, const std::string& path) {
    std::string rel = to_rel(t.env().root, path);
    if (rel.empty()) return std::nullopt;
    auto v = t.get(DB_PATHS, exact_key(rel));
    if (!v || v->size() < 4) return std::nullopt;
    return get_be32(v->data());
}
std::optional<FileRec> get_file(Txn& t, uint32_t id) {
    auto v = t.get(DB_FILES, be32s(id));
    if (!v) return std::nullopt;
    FileRec f = decode_file(*v);
    f.path = from_rel(t.env().root, f.path);
    return f;
}
std::optional<SymRec> get_sym(Txn& t, uint64_t id) {
    auto v = t.get(DB_SYMS, be64s(id));
    if (!v) return std::nullopt;
    return decode_sym(*v);
}
std::optional<uint64_t> find_sym_id(Txn& t, std::string_view scip) {
    auto v = t.get(DB_SYM_IDS, exact_key(scip));
    if (!v || v->size() < 8) return std::nullopt;
    return get_be64(v->data());
}

std::vector<Occ> occ_on_line(Txn& t, uint32_t file, uint32_t line) {
    std::vector<Occ> out;
    std::string prefix = be32s(file) + be32s(line);
    t.scan(DB_OCC, prefix, [&](std::string_view k, std::string_view v) {
        if (k.size() < 20 || v.size() < 12) return true;
        Occ o;
        o.line = line;
        o.col = get_be32(k.data() + 8);
        o.sym = get_be64(k.data() + 12);
        o.end_line = get_be32(v.data());
        o.end_col = get_be32(v.data() + 4);
        o.roles = get_be32(v.data() + 8);
        out.push_back(o);
        return true;
    });
    return out;
}

std::vector<Ref> refs_of(Txn& t, uint64_t sym) {
    std::vector<Ref> out;
    t.scan(DB_REFS, be64s(sym), [&](std::string_view k, std::string_view v) {
        if (k.size() < 20 || v.size() < 12) return true;
        Ref r;
        r.file = get_be32(k.data() + 8);
        r.line = get_be32(k.data() + 12);
        r.col = get_be32(k.data() + 16);
        r.end_line = get_be32(v.data());
        r.end_col = get_be32(v.data() + 4);
        r.roles = get_be32(v.data() + 8);
        out.push_back(r);
        return true;
    });
    return out;
}

std::vector<uint64_t> pairs_of(Txn& t, Db db, uint64_t a) {
    std::vector<uint64_t> out;
    t.scan(db, be64s(a), [&](std::string_view k, std::string_view) {
        if (k.size() >= 16) out.push_back(get_be64(k.data() + 8));
        return true;
    });
    return out;
}

void all_files(Txn& t, const std::function<void(uint32_t, const FileRec&)>& f) {
    t.scan(DB_FILES, "", [&](std::string_view k, std::string_view v) {
        if (k.size() != 4) return true;
        FileRec r = decode_file(v);
        r.path = from_rel(t.env().root, r.path);
        f(get_be32(k.data()), r);
        return true;
    });
}

void names_prefix(Txn& t, Db db, std::string_view lower_prefix, size_t limit,
                  const std::function<bool(std::string_view, uint64_t, uint32_t)>& f) {
    size_t n = 0;
    std::string p = prefix_key(lower_prefix);
    t.scan(db, p, [&](std::string_view k, std::string_view v) {
        if (++n > limit) return false;
        // ключ: ім'я · '\0' · be64(sym); у be64 теж бувають нулі, тому роздільник — рівно за 9 байт від кінця
        if (k.size() < 9 || k[k.size() - 9] != '\0') return true;
        size_t z = k.size() - 9;
        return f(k.substr(0, z), get_be64(k.data() + z + 1), v.size() >= 4 ? get_be32(v.data()) : 0);
    });
}

void members_of(Txn& t, uint64_t parent, std::string_view lower_prefix, const std::function<bool(uint64_t)>& f) {
    std::string p = be64s(parent) + prefix_key(lower_prefix);
    t.scan(DB_MEMBERS, p, [&](std::string_view k, std::string_view) {
        if (k.size() < 17) return true;
        return f(get_be64(k.data() + k.size() - 8));
    });
}

void words_prefix(Txn& t, std::string_view lower_prefix, size_t limit,
                  const std::function<bool(std::string_view, uint32_t)>& f) {
    size_t n = 0;
    t.scan(DB_WORDS, prefix_key(lower_prefix), [&](std::string_view k, std::string_view v) {
        if (++n > limit) return false;
        auto z = k.find('\0');
        if (z == std::string_view::npos) return true;
        return f(k.substr(z + 1), v.size() >= 4 ? get_be32(v.data()) : 0);
    });
}

void file_words(Txn& t, uint32_t file, const std::function<bool(std::string_view, uint32_t)>& f) {
    t.scan(DB_FILE_WORDS, be32s(file), [&](std::string_view k, std::string_view v) {
        return f(k.substr(4), v.size() >= 4 ? get_be32(v.data()) : 0);
    });
}

// ---------- Writer ----------

Writer::Writer(Txn& t) : t_(t) {}

uint64_t Writer::next(const char* key) {
    auto v = t_.get(DB_META, key);
    uint64_t n = (v && v->size() == 8) ? get_be64(v->data()) : 1;
    t_.put(DB_META, key, be64s(n + 1));
    return n;
}

uint32_t Writer::file_id(const std::string& path) {
    if (auto id = find_file_id(t_, path)) return *id;
    std::string rel = to_rel(t_.env().root, path);
    if (rel.empty()) throw std::runtime_error("file is outside the project root: " + path);
    uint32_t id = uint32_t(next("next_file_id"));
    std::string val = be32s(id);
    if ((unsigned char)exact_key(rel)[0] == 0xFF) val += rel;
    t_.put(DB_PATHS, exact_key(rel), val);
    FileRec f;
    f.path = path;
    put_file(id, f);
    return id;
}

void Writer::put_file(uint32_t id, const FileRec& f) {
    FileRec r = f;
    r.path = to_rel(t_.env().root, f.path);
    t_.put(DB_FILES, be32s(id), encode_file(r));
}

uint64_t Writer::intern(std::string_view scip) {
    if (auto id = find_sym_id(t_, scip)) return *id;
    uint64_t id = next("next_sym_id");
    std::string key = exact_key(scip);
    std::string val = be64s(id);
    if ((unsigned char)key[0] == 0xFF) val.append(scip);
    t_.put(DB_SYM_IDS, key, val);
    SymRec r;
    r.scip = std::string(scip);
    t_.put(DB_SYMS, be64s(id), encode_sym(r));
    return id;
}

void Writer::put_sym(uint64_t id, SymRec rec) {
    if (auto old = get_sym(t_, id)) {
        rec.defs = old->defs;
        rec.refs = old->refs;
        if (rec.type_sym == 0) rec.type_sym = old->type_sym;
    }
    t_.put(DB_SYMS, be64s(id), encode_sym(rec));
}

void Writer::add_occ(uint32_t file, const Occ& o) {
    std::string k = be32s(file) + be32s(o.line) + be32s(o.col) + be64s(o.sym);
    std::string v = be32s(o.end_line) + be32s(o.end_col) + be32s(o.roles);
    t_.put(DB_OCC, k, v);
    std::string rk = be64s(o.sym) + be32s(file) + be32s(o.line) + be32s(o.col);
    t_.put(DB_REFS, rk, v);
    auto& d = deltas_[o.sym];
    if (is_def_role(o.roles)) ++d.first; else ++d.second;
}

void Writer::add_pair(Db db, uint64_t a, uint64_t b) { t_.put(db, be64s(a) + be64s(b), ""); }

void Writer::delete_index_layer(uint32_t file) {
    std::string fk = be32s(file);
    t_.del_prefix(DB_OCC, fk, [&](std::string_view k, std::string_view v) {
        if (k.size() < 20 || v.size() < 12) return;
        uint64_t sym = get_be64(k.data() + 12);
        std::string rk = be64s(sym) + std::string(k.substr(0, 12));
        t_.del(DB_REFS, rk);
        auto& d = deltas_[sym];
        if (is_def_role(get_be32(v.data() + 8))) --d.first; else --d.second;
    });
}

static std::string word_key(std::string_view w) { return prefix_key(fold_lower(w)) + '\0' + prefix_key(w); }

void Writer::delete_words_layer(uint32_t file) {
    std::string fk = be32s(file);
    t_.del_prefix(DB_FILE_WORDS, fk, [&](std::string_view k, std::string_view v) {
        if (v.size() < 4) return;
        std::string wk = word_key(k.substr(4));
        uint32_t n = get_be32(v.data());
        if (auto cur = t_.get(DB_WORDS, wk); cur && cur->size() >= 4) {
            uint32_t c = get_be32(cur->data());
            if (c <= n) t_.del(DB_WORDS, wk);
            else t_.put(DB_WORDS, wk, be32s(c - n));
        }
    });
}

void Writer::add_words(uint32_t file, const std::unordered_map<std::string, uint32_t>& words) {
    std::string fk = be32s(file);
    for (auto& [w, n] : words) {
        t_.put(DB_FILE_WORDS, fk + prefix_key(w), be32s(n));
        std::string wk = word_key(w);
        uint32_t c = 0;
        if (auto cur = t_.get(DB_WORDS, wk); cur && cur->size() >= 4) c = get_be32(cur->data());
        t_.put(DB_WORDS, wk, be32s(c + n));
    }
}

void Writer::delete_file(uint32_t file) {
    delete_index_layer(file);
    delete_words_layer(file);
    if (auto f = get_file(t_, file)) t_.del(DB_PATHS, exact_key(to_rel(t_.env().root, f->path)));
    t_.del(DB_FILES, be32s(file));
}

void Writer::index_names(uint64_t id, const SymRec& s, bool present) {
    if (s.name.empty() || s.kind == K_IMPL || starts_with(s.scip, "local")) return;
    std::string lower = fold_lower(s.name);
    std::string nk = prefix_key(lower) + '\0' + be64s(id);
    std::vector<std::string> pk;
    auto parts = name_parts(s.name);
    if (parts.size() > 1)
        for (auto& p : parts) if (p != lower) pk.push_back(prefix_key(p) + '\0' + be64s(id));
    std::string mk;
    if (s.parent) mk = be64s(s.parent) + prefix_key(lower) + '\0' + be64s(id);
    if (present) {
        std::string rv = be32s(s.refs);
        t_.put(DB_NAMES, nk, rv);
        for (auto& k : pk) t_.put(DB_NAME_PARTS, k, rv);
        if (!mk.empty()) t_.put(DB_MEMBERS, mk, "");
    } else {
        t_.del(DB_NAMES, nk);
        for (auto& k : pk) t_.del(DB_NAME_PARTS, k);
        if (!mk.empty()) t_.del(DB_MEMBERS, mk);
    }
}

void Writer::apply_deltas() {
    for (auto& [id, d] : deltas_) {
        if (d.first == 0 && d.second == 0) {
            // лічильники не змінились, але символ міг щойно з'явитися з тим самим числом — оновимо names
            if (auto s = get_sym(t_, id)) index_names(id, *s, s->defs > 0);
            continue;
        }
        auto s = get_sym(t_, id);
        if (!s) continue;
        int64_t defs = int64_t(s->defs) + d.first, refs = int64_t(s->refs) + d.second;
        s->defs = uint32_t(defs < 0 ? 0 : defs);
        s->refs = uint32_t(refs < 0 ? 0 : refs);
        t_.put(DB_SYMS, be64s(id), encode_sym(*s));
        index_names(id, *s, s->defs > 0);
    }
    deltas_.clear();
}

} // namespace lscode
