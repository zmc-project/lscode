"""Наскрізна перевірка змін після індексації: lscode.changes і lscode.reindex {changed} (SPEC 7.10, 16; DR-85, DR-86).

Запуск з кореня репозиторію: python3 tests/e2e_changes.py <каталог збирання>/lscode
Потрібні: git, rust-analyzer, scip-clang у <prefix>/lib/lscode збирання, c++.
"""
import glob, json, os, shutil, subprocess, sys, tempfile, time

import lsp
from lsp import check, err_of, uri

TMP = os.path.realpath(tempfile.mkdtemp(prefix="lscode-e2e-changes-"))
ROOT = os.path.join(TMP, "proj")


def put(path, text):
    path = os.path.join(ROOT, path)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    open(path, "w").write(text)


def describe(**kw):
    put(".lscode.json", json.dumps({"version": 1, **kw}))


def compdb(*files):
    put("build/cc.json", json.dumps([{"directory": ROOT, "file": f, "arguments": ["c++", "-c", f]} for f in files]))


DESC = dict(rust={"cargo": "Cargo.toml"}, cxx={"compdb": "build/cc.json"}, docs={"files": ["doc/*.md"]})
put(".gitignore", "/target\n")
put("Cargo.toml", '[package]\nname = "p"\nversion = "0.1.0"\nedition = "2021"\n')
put("src/lib.rs", "pub fn one() -> i32 { 1 }\n")
put("src/orphan.rs", "fn nobody() {}\n")   # поза модулями: rust-analyzer документа не дасть
put("cxx/a.h", "int a_fn();\n")
put("cxx/a.cpp", '#include "a.h"\nint a_fn() { return 1; }\n')
put("cxx/b.cpp", "int b_fn() { return 2; }\n")
put("doc/a.md", "## DR-1 Перше\n")
put("other.txt", "поза описом\n")
compdb("cxx/a.cpp")
describe(**DESC)

l, r = lsp.init(ROOT)
l.notify("initialized", {})
cmds = r["result"]["capabilities"]["executeCommandProvider"]["commands"]
check(cmds == ["lscode.reindex", "lscode.changes"], "команди в initialize " + str(cmds))


def cmd(name, *args):
    p = {"command": name}
    if args:
        p["arguments"] = list(args)
    return l.req("workspace/executeCommand", p)


def lines():
    r = cmd("lscode.changes")
    if "result" not in r:
        return err_of(r)
    return r["result"] and r["result"]["lines"]   # null — рахувати нема від чого


def update():
    r = cmd("lscode.reindex", {"changed": True})
    return l.wait_state() if "result" in r else {"error": err_of(r)}


def symbols(q):
    return sorted(os.path.relpath(x["location"]["uri"][7:], ROOT) for x in cmd_symbols(q) if x["name"] == q)


def cmd_symbols(q):
    return l.req("workspace/symbol", {"query": q})["result"]


def log():
    return open(ROOT + "/.lscode/index.log").read()


# --- 1. Знімка нема
check(lines() is None, "Index нема → null")
for a, want in (({"changed": False}, "changed must be true"), ({"changed": True, "files": []}, "exclude each other"), ({"x": 1}, "unknown key")):
    check(want in err_of(cmd("lscode.reindex", a)), f"{a} → помилка")
check(cmd("lscode.changes", {}).get("result", 0) is None, "lscode.changes з порожнім об'єктом — як без arguments")
check("unknown key" in err_of(cmd("lscode.changes", {"x": 1})) and "one object" in err_of(cmd("lscode.changes", {}, {})), "lscode.changes із зайвим → помилка")
st = update()
check(st["error"] is None and st["warnings"] == [] and {k["name"] for k in st["kinds"]} == {"rust", "cxx", "docs"} and "the whole project" in log(),
      "changed без Index → весь проєкт " + str(st))
check(lines() == 0, "після індексації — 0, хоч для orphan.rs документа нема")
check(not os.path.exists(ROOT + "/.git"), "проєкт без git: .git не з'явився")

# --- 2. Зміни різних видів, і всі потрапляють в Index
put("src/lib.rs", "pub mod two;\npub fn one() -> i32 { 1 }\n")
put("src/two.rs", "pub fn two_fn() -> i32 {\n    2\n}\n")
put("cxx/a.h", "int a_fn();\ninline int h_fn() { return 3; }\n")
put("cxx/new.h", "int unused();\n")
put("doc/b.md", "## DR-2 Друге\n\nТекст.\n")
os.unlink(ROOT + "/doc/a.md")
put("other.txt", "інше\n")
put("target/debug/x.rs", "fn t() {}\n")
check(lines() == 1 + 3 + 1 + 1 + 3 + 1, "змінені, нові й видалені " + str(lines()))
st = update()
check(st["error"] is None and "changed files: 6" in log(), "changed → 6 файлів")
check(lines() == 0, "після changed — 0 " + str(lines()))
check(symbols("two_fn") == ["src/two.rs"] and symbols("h_fn") == ["cxx/a.h"], "новий код в Index")
names = {x["name"] for x in cmd_symbols("DR-")}
check("DR-2 Друге" in names and "DR-1 Перше" not in names, "документи: новий є, видаленого нема " + str(names))

# --- 3. Нічого не змінилося; лише час
os.utime(ROOT + "/src/lib.rs")
before = json.load(open(ROOT + "/.lscode/status.json"))
check(lines() == 0 and "result" in cmd("lscode.reindex", {"changed": True}), "лише час → 0")
for _ in range(100):
    if "nothing has changed" in log():
        break
    time.sleep(0.05)
check("nothing has changed" in log() and json.load(open(ROOT + "/.lscode/status.json")) == before, "changed без змін → індексації нема")

# --- 4. compdb: нова TU — новий файл, прибрана й видалена — зникає
compdb("cxx/a.cpp", "cxx/b.cpp")
check(lines() == 1, "нова TU в compdb " + str(lines()))
update()
check(symbols("b_fn") == ["cxx/b.cpp"] and lines() == 0, "нову TU проіндексовано")
compdb("cxx/a.cpp")
os.unlink(ROOT + "/cxx/b.cpp")
check(lines() == 1, "TU прибрано з compdb і з диска " + str(lines()))
update()
check(symbols("b_fn") == [] and lines() == 0, "її нема і в Index")

# --- 5. files теж оновлює знімок, лише для своїх файлів
put("doc/b.md", "## DR-2 Друге\n")
put("cxx/a.cpp", '#include "a.h"\n\nint a_fn() { return 1; }\n')
cmd("lscode.reindex", {"files": [uri(ROOT + "/doc/b.md")]})
l.wait_state()
check(lines() == 1, "files: решта лишилася зміненою " + str(lines()))

# --- 6. Збій Indexer'а: його файли лишаються зміненими, решта — ні
put("doc/b.md", "## DR-2 Друге\n\nЩе.\n")
put("src/lib.rs", "pub mod two;\npub fn one() -> i32 { 11 }\n")
put("Cargo.toml", "[package\n")
n = lines()
st = update()
check(st["error"] and "rust" in st["error"] and lines() == n - 3, f"після збою rust лишаються лише його зміни: {n} → {lines()}, {st['error']}")
put("Cargo.toml", '[package]\nname = "p"\nversion = "0.1.0"\nedition = "2021"\n')
check(lines() == 2, "виправлений Cargo.toml — як був " + str(lines()))
st = update()
check(st["error"] is None and lines() == 0, "повторний changed доробив")

# --- 7. Опис змінився → весь проєкт
describe(**{**DESC, "exclude": ["cxx/new.h"]})
check(lines() is None, "змінився .lscode.json → null")
update()
check("the whole project" in log() and lines() == 0, "changed після зміни опису → весь проєкт")
put(".lscode.json", "{")
check("not valid JSON" in str(lines()), "зламаний опис → помилка")
describe(**{**DESC, "exclude": ["cxx/new.h"]})
for d in glob.glob(ROOT + "/.lscode/index.*/snapshot"):   # як Index від старішої версії
    shutil.rmtree(d)
check(lines() is None and r["result"]["lscode"]["index"] == "none", "Index без знімка → null")
update()
check(lines() == 0, "changed без знімка → весь проєкт, знімок є")

# --- 8. Без git; успадковані GIT_* і репозиторій проєкту
check(l.close() == 0, "завершення")
subprocess.run(["git", "init", "-q", ROOT], check=True)
os.environ["GIT_DIR"], os.environ["GIT_INDEX_FILE"] = ROOT + "/.git", ROOT + "/.git/index"
l, r = lsp.init(ROOT)
l.notify("initialized", {})
put("doc/b.md", "## DR-2 Друге\n")
check(lines() == 2, "успадковані GIT_* не заважають " + str(lines()))
update()
check(lines() == 0 and not os.path.exists(ROOT + "/.git/index"), ".git проєкту не зачеплено")
l.close()
del os.environ["GIT_DIR"], os.environ["GIT_INDEX_FILE"]
path, os.environ["PATH"] = os.environ["PATH"], TMP
l, r = lsp.init(ROOT)
l.notify("initialized", {})
check("git is not installed" in str(lines()) and "git is not installed" in err_of(cmd("lscode.reindex", {"changed": True})), "без git → помилка")
describe(docs=DESC["docs"])
cmd("lscode.reindex")
st = l.wait_state()
check(st["error"] is None and st["index"] == "ready" and any("git is not installed" in w for w in st["warnings"]), "без git Index збирається, з попередженням " + str(st["warnings"]))
os.environ["PATH"] = path
l.close()

print("FAILS:", lsp.fails)
shutil.rmtree(TMP, ignore_errors=True)
sys.exit(1 if lsp.fails else 0)
