// Модульні тести lscode. Запуск: meson test -C build (або ./build/lscode-tests з кореня репозиторію).
#include "common/paths.h"
#include "common/project.h"
#include "common/snapshot.h"
#include "common/status.h"
#include "common/tools.h"
#include "indexer/cxx.h"
#include "indexer/docs.h"
#include "indexer/indexer.h"
#include "indexer/decoder.h"
#include "common/store.h"
#include "common/symbol.h"
#include "common/fs.h"
#include "common/text.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <set>
#include <string>
#include <sys/file.h>
#include <thread>
#include <unistd.h>

using namespace lscode;

static int g_fail = 0, g_total = 0;
#define CHECK(cond)                                                                 \
    do {                                                                            \
        ++g_total;                                                                  \
        if (!(cond)) { ++g_fail; std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)
#define CHECK_EQ(a, b) CHECK((a) == (b))

static std::string tmpdir() {
    char tmpl[] = "/tmp/lscode-test-XXXXXX";
    return real_path(mkdtemp(tmpl));
}

static void put(const std::string& path, const std::string& text) {
    make_dirs(dirname_of(path));
    write_file_atomic(path, text);
}

// Шаблони як у .gitignore (SPEC 3.3).
static void test_glob() {
    CHECK(Glob("*.md").match("README.md"));
    CHECK(Glob("*.md").match("doc/a/b.md"));         // без «/» — на будь-якій глибині
    CHECK(!Glob("*.md").match("doc/a.mdx"));
    CHECK(Glob("doc/*.md").match("doc/a.md"));
    CHECK(!Glob("doc/*.md").match("doc/x/a.md"));    // «*» не переходить через «/»
    CHECK(Glob("doc/**/*.md").match("doc/a.md"));
    CHECK(Glob("doc/**/*.md").match("doc/x/y/a.md"));
    CHECK(!Glob("doc/**/*.md").match("src/doc/a.md"));
    CHECK(Glob("/a.txt").match("a.txt"));
    CHECK(!Glob("/a.txt").match("x/a.txt"));
    CHECK(Glob("third_party/**").match("third_party/x/y.c"));
    CHECK(!Glob("third_party/**").match("third_party"));
    CHECK(Glob("build").match("build/x.o"));          // каталог покриває все під ним
    CHECK(Glob("build/").match("build/x.o"));
    CHECK(!Glob("build/").match("build"));            // «/» в кінці — лише каталог
    CHECK(Glob("build/").match("build", true));
    CHECK_EQ(Glob("doc/**/*.md").base_dir(), "doc");
    CHECK_EQ(Glob("*.md").base_dir(), "");
}

static void project_error(const std::string& root, const char* json, const char* expect) {
    put(root + "/.lscode.json", json);
    Project p;
    std::string err;
    bool ok = load_project(root, p, err);
    CHECK(!ok);
    if (ok || err.find(expect) == std::string::npos)
        std::fprintf(stderr, "  опис %s → «%s», очікувано «%s»\n", json, err.c_str(), expect);
}

// Опис проєкту і його помилки (SPEC 3.3, DR-55).
static void test_project() {
    std::string root = tmpdir();
    put(root + "/Cargo.toml", "[package]\nname = \"x\"\n");
    put(root + "/src/lib.rs", "pub fn f() {}\n");
    put(root + "/build/compile_commands.json", "[]\n");
    put(root + "/doc/a.md", "текст\n");
    put(root + "/doc/sub/b.md", "текст\n");
    put(root + "/third_party/c.md", "текст\n");
    put(root + "/src/x.h", "\n");
    put(root + "/.lscode/index.log", "лог\n");   // State Dir не індексується (DR-69)

    Project p;
    std::string err;
    CHECK(!load_project(root, p, err) && err.find("no project description") != std::string::npos);

    put(root + "/.lscode.json",
        R"({"version":1,"rust":{"cargo":"Cargo.toml"},"cxx":{"compdb":"build/compile_commands.json"},)"
        R"("text":{"files":["*.md"]},"exclude":["third_party/**"]})");
    CHECK(load_project(root, p, err));
    CHECK(p.rust && p.cxx && p.text && !p.rust_vendored);
    CHECK_EQ(p.rust_dir, root);
    auto files = p.list_text_files();
    CHECK_EQ(files.size(), 2u);   // doc/a.md, doc/sub/b.md; third_party і .lscode виключено
    CHECK(p.langs_of(root + "/src/lib.rs", false) == std::vector<std::string>{"rust"});
    CHECK(p.langs_of(root + "/src/x.h", false) == std::vector<std::string>{"cxx"});
    CHECK(p.langs_of(root + "/src/a.cpp", false).empty());          // не TU з compdb
    CHECK(p.langs_of(root + "/src/a.cpp", true) == std::vector<std::string>{"cxx"});
    CHECK(p.langs_of(root + "/third_party/c.md", false).empty());   // exclude
    CHECK(p.langs_of(root + "/notes.txt", false).empty());
    p.text_files.clear();
    p.text_files.emplace_back("**/*");
    CHECK(p.langs_of(root + "/.lscode/index.log", false).empty());
    for (auto& f : p.list_text_files()) CHECK(f.find("/.lscode/") == std::string::npos);

    project_error(root, "{", "not valid JSON");
    project_error(root, "[]", "JSON object");
    project_error(root, R"({"rust":{"cargo":"Cargo.toml"}})", "version");
    project_error(root, R"({"version":2,"rust":{"cargo":"Cargo.toml"}})", "unknown version");
    project_error(root, R"({"version":1})", "nothing to index");
    project_error(root, R"({"version":1,"go":{}})", "unknown key \"go\"");
    project_error(root, R"({"version":1,"python":{"files":["*.py"]}})", "not supported");
    project_error(root, R"({"version":1,"rust":{"cargo":"Cargo.toml","x":1}})", "unknown key \"rust.x\"");
    project_error(root, R"({"version":1,"rust":{"cargo":"nope/Cargo.toml"}})", "no such file");
    project_error(root, R"({"version":1,"rust":{"cargo":"Cargo.toml","vendored":"yes"}})", "true or false");
    project_error(root, R"({"version":1,"cxx":{}})", "missing key \"compdb\"");
    project_error(root, R"({"version":1,"text":{"files":[]}})", "empty list");
    project_error(root, R"({"version":1,"text":{"files":["*.nothing"]}})", "match no files");
    project_error(root, R"({"version":1,"text":{"files":["*.md"]},"exclude":"x"})", "exclude");
    // шляхи — лише відносні й у межах кореня (DR-78)
    project_error(root, R"({"version":1,"rust":{"cargo":"/etc/passwd"}})", "absolute path");
    project_error(root, R"({"version":1,"rust":{"cargo":"src/../../x/Cargo.toml"}})", "outside the project root");
    project_error(root, ("{\"version\":1,\"docs\":{\"files\":[\"" + root + "/doc/*.md\"]}}").c_str(), "absolute path");
    project_error(root, R"({"version":1,"docs":{"files":["../doc/*.md"]}})", "outside the project root");
    project_error(root, R"({"version":1,"docs":{"files":["src/*"]}})", "no Markdown files");
    remove_tree(root);
}

static void test_compdb() {
    auto a = split_command(R"(g++ -DNAME="a b" -I'x y' -c src/a\ b.cpp)");
    CHECK(a.size() == 5 && a[1] == "-DNAME=a b" && a[2] == "-Ix y" && a[4] == "src/a b.cpp");
    std::string root = tmpdir();
    put(root + "/cc.json", R"([{"directory":")" + root + R"(","file":"src/a.cpp","command":"c++ -c src/a.cpp"}])");
    std::vector<CompdbEntry> e;
    std::string err;
    CHECK(read_compdb(root, root + "/cc.json", e, err) && e.size() == 1 && e[0].file == root + "/src/a.cpp");
    put(root + "/cc.json", R"([{"file":"a.cpp"}])");
    e.clear();
    CHECK(!read_compdb(root, root + "/cc.json", e, err));
    remove_tree(root);
}

// Залежності TU → заголовки через препроцесор компілятора (SPEC 7.2).
static void test_cxx_deps() {
    std::string root = real_path("tests/fixtures/cxxfix");
    if (which("c++").empty()) return;
    CompdbEntry e;
    e.directory = root;
    e.file = root + "/src/main.cpp";
    e.args = {"c++", "-std=c++17", "-c", "src/main.cpp", "-o", "build/main.o"};
    auto hs = tu_headers(e, root);
    CHECK(hs && hs->size() == 1 && (*hs)[0] == root + "/src/shape.h");
    CxxDeps d;
    d.tu[e.file] = *hs;
    d.tu[root + "/src/other.cpp"] = {};
    CHECK(d.includers(root + "/src/shape.h") == std::set<std::string>{e.file});
}

// Запити на індексацію зливаються в порядку надходження (SPEC 7.1.2).
static void test_requests() {
    std::string sdir = tmpdir();
    Request a, b;
    a.project["version"] = 1;
    a.full = false;
    a.files = {"/p/a.rs"};
    b.project["version"] = 1;
    Request ch;
    ch.full = false;
    ch.changed = true;
    std::string err;
    CHECK(write_request(sdir, a, err) && write_request(sdir, b, err) && write_request(sdir, ch, err));
    CHECK(has_requests(sdir));
    auto r = take_requests(sdir);
    CHECK(r.size() == 3 && !r[0].full && !r[0].changed && r[0].files.size() == 1 && r[1].full);
    CHECK(r.size() == 3 && r[2].changed && !r[2].full);
    CHECK(!has_requests(sdir));
    remove_tree(sdir);
}

// Знімок і зміни після нього (SPEC 7.10, DR-85).
static void test_snapshot() {
    if (which("git").empty()) return;
    std::string root = tmpdir(), gen = root + "/.lscode/index.1", err;
    put(root + "/.lscode/.gitignore", "*\n");
    put(root + "/.gitignore", "target\n");
    put(root + "/Cargo.toml", "[package]\n");
    put(root + "/src/lib.rs", "a\nb\nc\n");
    put(root + "/target/gen.rs", "x\n");
    put(root + "/doc/a.md", "1\n2\n");
    put(root + "/doc/.gitattributes", "*.md binary\n");   // рядки рахуються все одно
    put(root + "/notes.txt", "поза описом\n");
    auto describe = [&](const char* docs) {
        put(root + "/.lscode.json", std::string(R"({"version":1,"rust":{"cargo":"Cargo.toml"},"docs":{"files":[")") + docs + "\"]}}");
        Project p;
        CHECK(load_project(root, p, err));
        return p;
    };
    Project p = describe("doc/*.md");
    make_dirs(gen);
    Snapshot s(p, {}, gen);
    auto changed = [&](const Project& q) {
        Changes c;
        CHECK(Snapshot(q, {}, gen).changes(c, err));
        std::set<std::string> f;
        for (auto& x : c.files) f.insert(q.rel(x));
        std::string out = c.known ? std::to_string(c.lines) : "?";
        for (auto& x : f) out += " " + x;
        return out;
    };
    CHECK_EQ(changed(p), "?");
    CHECK(s.prepare(false, {root + "/doc/a.md"}, err) && s.commit({}, err));
    CHECK_EQ(changed(p), "?");   // часткова індексація знімка не заводить
    CHECK(s.prepare(true, {}, err));
    put(root + "/doc/a.md", "1\n2\n3\n");   // правка під час індексації
    CHECK_EQ(changed(p), "?");
    CHECK(s.commit({}, err));
    CHECK_EQ(changed(p), "1 doc/a.md");
    put(root + "/doc/a.md", "1\n2\n");
    put(root + "/src/lib.rs", "a\nb\nc\n");   // той самий вміст, новий час
    put(root + "/target/gen.rs", "x\ny\n");
    put(root + "/notes.txt", "інше\n");
    CHECK_EQ(changed(p), "0");
    put(root + "/src/lib.rs", "a\nB\nc\nd");
    put(root + "/src/new.rs", "1\n2");
    put(root + "/doc/a b\nв.md", "1\n");
    ::unlink((root + "/doc/a.md").c_str());
    CHECK_EQ(changed(p), "8 doc/a b\nв.md doc/a.md src/lib.rs src/new.rs");   // 2+1, 2, 1, 2

    // Збій rust: його файли лишаються зміненими, решта — ні.
    std::set<std::string> all = {root + "/src/lib.rs", root + "/src/new.rs", root + "/doc/a b\nв.md", root + "/doc/a.md",
                                 root + "/target/gen.rs", root + "/nope.rs"};
    CHECK(s.prepare(false, all, err) && s.commit({"rust"}, err));
    CHECK_EQ(changed(p), "5 src/lib.rs src/new.rs");
    CHECK(s.prepare(false, {root + "/src/new.rs"}, err) && s.commit({}, err));
    CHECK_EQ(changed(p), "3 src/lib.rs");
    CHECK(s.prepare(false, {root + "/src/lib.rs"}, err) && s.commit({}, err));
    CHECK_EQ(changed(p), "0");

    put(gen + "/snapshot/index.new.lock", "");   // індексатор убито посеред запису знімка
    put(root + "/src/lib.rs", "a\n");
    CHECK(s.prepare(false, {root + "/src/lib.rs"}, err) && s.commit({}, err));
    CHECK_EQ(changed(p), "0");

    // Каталог став symlink назовні: файл зник, а часткова індексація на ньому не спотикається.
    std::string ext = tmpdir();
    put(ext + "/new.rs", "1\n2");
    remove_tree(root + "/src");
    CHECK_EQ(symlink(ext.c_str(), (root + "/src").c_str()), 0);
    CHECK_EQ(changed(p), "3 src/lib.rs src/new.rs");
    CHECK(s.prepare(false, {root + "/src/lib.rs", root + "/src/new.rs"}, err) && s.commit({}, err));
    CHECK_EQ(changed(p), "0");

    CHECK_EQ(changed(describe("**/*.md")), "?");   // опис змінився
    CHECK_EQ(changed(describe("doc/*.md")), "0");
    CHECK(s.prepare(true, {}, err) && s.commit({"rust"}, err));   // перша індексація зі збоєм
    CHECK_EQ(changed(p), "1 Cargo.toml");
    remove_tree(root);
    remove_tree(ext);
}

static void test_text() {
    auto parts = name_parts("getTypeDefinition");
    CHECK(parts.size() == 3 && parts[0] == "get" && parts[1] == "type" && parts[2] == "definition");
    parts = name_parts("HTTPServer_v2");
    CHECK(parts.size() == 4 && parts[0] == "http" && parts[1] == "server" && parts[2] == "v" && parts[3] == "2");
    CHECK_EQ(fold_lower("ҐанокПривіт"), "ґанокпривіт");
    CHECK_EQ(utf16_to_byte("aé€x", 3), 6u);
    CHECK_EQ(byte_to_utf16("aé€x", 6), 3u);
    int words = 0;
    for_each_word("слово word 123abc ab abcd_9", 4, [&](std::string_view) { ++words; });
    CHECK_EQ(words, 3);
}

static void test_symbols() {
    auto p = parse_symbol("rust-analyzer cargo rsfix 0.1.0 impl#[`Wrap<T>`]get().");
    CHECK(p.has_value());
    if (p) {
        CHECK_EQ(symbol_name(*p), "get");
        CHECK_EQ(parent_symbol(*p), "rust-analyzer cargo rsfix 0.1.0 Wrap#");
        CHECK_EQ(format_symbol(*p, p->desc.size()), "rust-analyzer cargo rsfix 0.1.0 impl#[`Wrap<T>`]get().");
    }
    auto t = parse_symbol("rust-analyzer cargo rsfix 0.1.0 impl#[Circle][Shape]area().");
    CHECK(t.has_value());
    if (t) {
        auto ri = rust_impl_of(*t);
        CHECK(ri && ri->trait_member == "rust-analyzer cargo rsfix 0.1.0 Shape#area()." &&
              ri->type_sym == "rust-analyzer cargo rsfix 0.1.0 Circle#");
    }
    auto f = parse_symbol("rust-analyzer cargo rsfix 0.1.0 Circle#r.");
    CHECK(f && parent_symbol(*f) == "rust-analyzer cargo rsfix 0.1.0 Circle#" && kind_of(0, *f) == K_FIELD);
    CHECK(parse_symbol("local 3")->local);
}

static void test_keys() {
    CHECK_EQ(exact_key("abc"), "abc");
    std::string longs(600, 'x');
    CHECK_EQ(exact_key(longs).size(), 17u);
    CHECK_EQ(prefix_key(longs).size(), 400u);
}

// .scip видно на GitHub, а Indexer пише в заголовок файла свій каталог. Не генеруй їх у домашньому каталозі
// чи в тимчасовому з логіном у назві: лише в нейтральному, як-от /tmp/rsfix.
static void test_scip_import() {
    char tmpl[] = "/tmp/lscode-test-XXXXXX";
    std::string dir = mkdtemp(tmpl);
    auto env = Env::open(dir + "/index.1", "/", true);
    {
        Txn t(*env, true);
        Writer w(t);
        auto st = import_scip(w, "tests/fixtures/rsfix.scip", SRC_RUST_ANALYZER, now_ns(), "/nonexistent", {});
        CHECK_EQ(st.docs, 2u);
        CHECK(!st.truncated);
        t.commit();
    }
    Txn t(*env, false);
    auto circle = find_sym_id(t, "rust-analyzer cargo rsfix 0.1.0 Circle#");
    CHECK(circle.has_value());
    if (circle) {
        int members = 0;
        bool has_new = false, has_diam = false;
        members_of(t, *circle, "", [&](uint64_t m) {
            auto s = get_sym(t, m);
            if (s && s->name == "new") has_new = true;
            if (s && s->name == "diameter") has_diam = true;
            ++members;
            return true;
        });
        CHECK(has_new && has_diam);   // DR-42: методи impl-блоку — члени типу
        auto cs = get_sym(t, *circle);
        CHECK(cs && cs->defs == 1 && cs->refs >= 4);
    }
    auto area = find_sym_id(t, "rust-analyzer cargo rsfix 0.1.0 Shape#area().");
    CHECK(area && !pairs_of(t, DB_IMPLS, *area).empty());
    int found = 0;
    names_prefix(t, DB_NAME_PARTS, "diam", 10, [&](std::string_view, uint64_t, uint32_t) { ++found; return true; });
    names_prefix(t, DB_NAMES, "use_", 10, [&](std::string_view, uint64_t, uint32_t) { ++found; return true; });
    CHECK(found >= 1);
    t.abort();
    env.reset();
    remove_tree(dir);
}

// C++ через scip-clang v0.4.1 (tests/fixtures/cxxfix, compile_commands.json.in з @ROOT@ → корінь).
static void test_scip_import_cxx() {
    char tmpl[] = "/tmp/lscode-test-XXXXXX";
    std::string dir = mkdtemp(tmpl);
    auto env = Env::open(dir + "/index.1", "/", true);
    {
        Txn t(*env, true);
        Writer w(t);
        auto st = import_scip(w, "tests/fixtures/cxxfix.scip", SRC_SCIP_CLANG, now_ns(), "/nonexistent", {});
        CHECK_EQ(st.docs, 4u);   // shape.h, shape.cpp, main.cpp і broken.cpp з відсутнім заголовком (SPEC 18.10)
        t.commit();
    }
    Txn t(*env, false);
    auto circle = find_sym_id(t, "cxx . . $ geo/Circle#");
    auto shape = find_sym_id(t, "cxx . . $ geo/Shape#");
    CHECK(circle && shape);
    if (circle && shape) {
        auto bases = pairs_of(t, DB_BASES, *circle);   // DR-43: клас → база
        CHECK(bases.size() == 1 && bases[0] == *shape);
        auto cs = get_sym(t, *circle);
        CHECK(cs && cs->doc.empty());   // заглушка «No documentation available.» не імпортується (DR-52)
    }
    auto area = find_sym_id(t, "cxx . . $ geo/Shape#area(21b6c25e127938e2).");
    auto carea = find_sym_id(t, "cxx . . $ geo/Circle#area(21b6c25e127938e2).");
    CHECK(area && carea);
    if (area && carea) {
        auto impls = pairs_of(t, DB_IMPLS, *area);
        CHECK(impls.size() == 1 && impls[0] == *carea);
    }
    t.abort();
    env.reset();
    remove_tree(dir);
}

// compdb, який веде в нікуди, в іншу копію проєкту або частково (DR-79).
static void test_usable_compdb() {
    std::string top = tmpdir(), root = top + "/proj", other = top + "/copy";
    for (auto& d : {root, other}) put(d + "/src/a.cpp", "\n");
    put(root + "/src/b.cpp", "\n");
    Project p;
    p.root = root;
    p.cxx_compdb = root + "/build/cc.json";
    auto entry = [](const std::string& f) { CompdbEntry e; e.file = f; e.directory = "/"; return e; };
    CompdbFiles u;
    std::string err;
    CHECK(!usable_compdb(p, {}, u, err) && err.find("build/cc.json lists no files") != std::string::npos);
    CHECK(!usable_compdb(p, {entry(top + "/old/proj/src/a.cpp"), entry(top + "/old/proj/src/b.cpp")}, u, err));
    CHECK(err.find("none of its 2 files exists, there is no directory " + top + "/old;") != std::string::npos);
    CHECK(!usable_compdb(p, {entry(other + "/src/a.cpp")}, u, err));
    CHECK(err.find("they are in " + other + "/src") != std::string::npos);
    std::vector<CompdbEntry> es = {entry(root + "/src/a.cpp"), entry(root + "/src/a.cpp"), entry(root + "/src/gone.cpp"),
                                   entry(other + "/src/a.cpp")};
    CHECK(usable_compdb(p, es, u, err) && u.tus.size() == 1 && u.outside.size() == 1);
    CHECK(u.warnings() == std::vector<std::string>{"cxx.compdb: 1 of 3 files are missing: src/gone.cpp"});
    // каталогу збирання нема; файл видно лише через symlink назовні
    es = {entry(root + "/src/a.cpp"), entry(root + "/src/b.cpp")};
    es[0].directory = es[1].directory = root + "/build";
    CHECK(!usable_compdb(p, es, u, err) && err.find("no directory " + root + "/build;") != std::string::npos);
    CHECK(symlink((other + "/src").c_str(), (root + "/link").c_str()) == 0);
    CHECK(!usable_compdb(p, {entry(root + "/link/a.cpp")}, u, err) && err.find("behind a symlink") != std::string::npos);
    es = {entry(root + "/src/a.cpp"), entry(root + "/link/a.cpp")};
    CHECK(usable_compdb(p, es, u, err) && u.warnings().size() == 1 && u.linked.size() == 1);
    p.exclude.emplace_back("src/**");
    CHECK(!usable_compdb(p, {entry(root + "/src/a.cpp")}, u, err) && err.find("exclude") != std::string::npos);
    remove_tree(top);
}

// Шлях, яким файл видно з кореня; шаблони за symlink і петля (DR-78).
static void test_project_paths() {
    std::string top = tmpdir(), root = top + "/proj";
    put(root + "/doc/a.md", "\n");
    put(top + "/ext/b.md", "\n");
    CHECK(symlink((top + "/ext").c_str(), (root + "/doc/ext").c_str()) == 0);
    CHECK(symlink(root.c_str(), (root + "/doc/loop").c_str()) == 0);
    CHECK(symlink(root.c_str(), (top + "/alias").c_str()) == 0);
    CHECK_EQ(project_path(root, root + "/doc/ext/b.md"), root + "/doc/ext/b.md");
    CHECK_EQ(project_path(root, top + "/alias/doc/ext/b.md"), root + "/doc/ext/b.md");
    CHECK_EQ(project_path(root, top + "/alias/doc/new.md"), root + "/doc/new.md");   // файлу ще (чи вже) нема
    CHECK_EQ(project_path(root, root + "/doc/../doc/a.md"), root + "/doc/a.md");
    CHECK_EQ(project_path(root, top + "/ext/b.md"), "");
    CHECK_EQ(to_rel(root, root + "/doc/a.md"), "doc/a.md");
    Project p;
    p.root = root;
    p.docs = true;
    p.docs_files.emplace_back("doc/**/*.md");
    CHECK(p.list_docs_files() == (std::vector<std::string>{root + "/doc/a.md", root + "/doc/ext/b.md"}));
    remove_tree(top);
}

static std::string mentions(const std::string& line, const std::string& doc = "") {
    std::string out;
    for (auto& m : find_mentions({line}, doc))
        out += (out.empty() ? "" : "|") + line.substr(m.col, m.end_col - m.col) + "=" + m.symbol.substr(5);
    return out;
}

// Документація (SPEC 7.9, DR-80).
static void test_docs() {
    auto hs = parse_headings(split_lines("# Назва\n\n## 7.2 C/C++ — `scip-clang`\n\nПерший\nабзац.\n\nДругий.\n```sh\n# не заголовок\n"
                                         "```\n## DR-58 · compdb з GCC ##\n#без-пробілу\n### §3 Три\n### 6a. Не номер\n## Назва\n"));
    CHECK_EQ(hs.size(), 6u);
    if (hs.size() == 6) {
        CHECK(hs[1].number == "7.2" && hs[1].anchor == "72-cc--scip-clang" && hs[1].intro == "Перший\nабзац.");
        CHECK(hs[2].label == "DR-58" && hs[2].text == "DR-58 · compdb з GCC" && hs[2].anchor == "dr-58--compdb-з-gcc");
        CHECK(hs[3].number == "3" && hs[4].number.empty());
        CHECK(hs[0].anchor == "назва" && hs[5].anchor == "назва-1");
    }
    CHECK_EQ(doc_name("doc/SPEC-lscode.md"), "SPEC");
    CHECK_EQ(doc_name("DR.md"), "DR");
    CHECK_EQ(doc_name("doc/integration.md"), "");

    CHECK_EQ(mentions("// див. DR-58, (DR-7)."), "DR-58=label DR-58|DR-7=label DR-7");
    CHECK_EQ(mentions("«DR-58» XDR-5x A-DR-5 DR-58a UTF-8-BOM"), "DR-58=label DR-58");
    CHECK_EQ(mentions("(SPEC 7.2, DR-60)"), "SPEC 7.2=section SPEC 7.2|DR-60=label DR-60");
    CHECK_EQ(mentions("SPEC 3.3, 7.1.1, 5 штук"), "SPEC 3.3=section SPEC 3.3|7.1.1=section SPEC 7.1.1");
    CHECK_EQ(mentions("SPEC §8.2–8.3."), "SPEC §8.2=section SPEC 8.2|8.3=section SPEC 8.3");
    CHECK_EQ(mentions("SPEC 7."), "SPEC 7=section SPEC 7");
    CHECK_EQ(mentions("// doc/integration.md#1-запуск, doc/PRD-x.md."),
             "doc/integration.md#1-запуск=heading doc/integration.md#1-запуск|doc/PRD-x.md=file doc/PRD-x.md");
    CHECK_EQ(mentions("/usr/share/x.md https://e.org/a.md ~/x.md x.mdx"), "");
    CHECK_EQ(mentions("[a](../README.md) [b](#сюди) [c](https://e.org/x.md) [d](x.png) [e](SPEC-1.md#a)", "doc/a.md"),
             "../README.md=file README.md|#сюди=heading doc/a.md#сюди|SPEC-1.md#a=heading doc/SPEC-1.md#a");
}

// Стан, прочитаний тієї миті, коли індексатор закінчує (SPEC 7.8): збою не було, і казати про нього не можна.
static void test_status() {
    char tmpl[] = "/tmp/lscode-test-XXXXXX";
    std::string dir = mkdtemp(tmpl);
    int lock = ::open((dir + "/index.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    auto put = [&](const char* state, int attempt) {
        Json::Value v;
        v["state"] = state;
        v["error"] = Json::Value();
        v["attempt"] = attempt;
        write_status(dir, v);
    };
    put("indexing", 0);
    CHECK_EQ(read_status(dir).state, "failed");   // індексатора справді нема
    put("idle", 1);
    std::atomic<bool> stop{false};
    std::thread indexer([&] {
        for (int i = 2; !stop; ++i) {
            ::flock(lock, LOCK_EX);
            put("indexing", i - 1);
            put("idle", i);
            ::flock(lock, LOCK_UN);
        }
    });
    int reads = 0, wrong = 0;
    for (auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(500); std::chrono::steady_clock::now() < end; ++reads)
        wrong += read_status(dir).state == "failed";
    stop = true;
    indexer.join();
    ::close(lock);
    CHECK(reads > 100);
    CHECK_EQ(wrong, 0);
    remove_tree(dir);
}

int main() {
    test_glob();
    test_project();
    test_compdb();
    test_usable_compdb();
    test_project_paths();
    test_docs();
    test_cxx_deps();
    test_requests();
    test_snapshot();
    test_status();
    test_text();
    test_symbols();
    test_keys();
    test_scip_import();
    test_scip_import_cxx();
    std::printf("%d/%d перевірок пройдено\n", g_total - g_fail, g_total);
    return g_fail ? 1 : 0;
}
