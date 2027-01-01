"""Наскрізна перевірка lscode (SPEC 16): запуск, корінь, опис проєкту, lscode.reindex, атоми, Navigation.

Запуск з кореня репозиторію: python3 tests/e2e.py <каталог збирання>/lscode
Потрібні: rust-analyzer з toolchain (rustup), scip-clang у <prefix>/lib/lscode збирання, c++.
Проєкт — копія tests/fixtures/e2e (workspace з crate'ами a і b) + C++ з tests/fixtures/cxxfix у тимчасовому каталозі.
"""
import json, os, subprocess, sys, time, glob, shutil, tempfile

import lsp
from lsp import check, err_of, uri

LSCODE = lsp.LSCODE
HERE = os.path.dirname(os.path.realpath(__file__))
TMP = os.path.realpath(tempfile.mkdtemp(prefix="lscode-e2e-"))
ROOT = os.path.join(TMP, "proj")
SDIR = os.path.join(ROOT, ".lscode")
shutil.copytree(os.path.join(HERE, "fixtures", "e2e"), ROOT)
shutil.copytree(os.path.join(HERE, "fixtures", "cxxfix", "src"), os.path.join(ROOT, "cxx"))
# C-бібліотека, яку використовує C++ (DR-71): extern "C" у заголовку
open(os.path.join(ROOT, "cxx", "cutil.h"), "w").write(
    '#pragma once\n#ifdef __cplusplus\nextern "C" {\n#endif\nstruct cpoint { int x, y; };\n'
    '/// Подвоєння.\nint cu_twice(int v);\n#ifdef __cplusplus\n}\n#endif\n')
open(os.path.join(ROOT, "cxx", "cutil.c"), "w").write(
    '#include "cutil.h"\nint cu_twice(int v) { return v * 2; }\nint cu_four(void) { return cu_twice(2); }\n')
open(os.path.join(ROOT, "cxx", "cuse.cpp"), "w").write(
    '#include "cutil.h"\n// cu_twice у коментарі\nint use_c() {\n    cpoint p{1, 2};\n    return cu_twice(p.x);\n}\n')
json.dump([{"directory": ROOT, "file": f"cxx/{n}.cpp",
            "arguments": ["c++", "-std=c++17", "-c", f"cxx/{n}.cpp", "-o", f"{TMP}/{n}.o"]}
           for n in ("shape", "main", "broken", "cuse")] +
          [{"directory": ROOT, "file": "cxx/cutil.c", "arguments": ["cc", "-c", "cxx/cutil.c", "-o", f"{TMP}/cutil.o"]}],
          open(os.path.join(ROOT, "compile_commands.json"), "w"))


def init(params, cwd=ROOT):
    return lsp.init(cwd, params)


CAPS = {"general": {"positionEncodings": ["utf-8"]}}


# --- 1. Запуск
r = subprocess.run([LSCODE, "server"], capture_output=True, text=True)
check(r.returncode == 2 and "no arguments" in r.stderr, "аргумент → код 2")

# --- 2. Корінь — каталог запуску (SPEC 3.1, DR-65)
A = ROOT + "/a"
l = lsp.Lsp(A)
r = l.req("textDocument/hover", {"textDocument": {"uri": uri(A + "/src/lib.rs")}, "position": {"line": 0, "character": 0}})
check(r.get("error", {}).get("code") == -32002, "запит до initialize → ServerNotInitialized")
r = l.req("initialize", {"processId": None, "capabilities": {"general": {"positionEncodings": ["utf-16"]}}})
check("utf-8" in err_of(r), "клієнт без UTF-8 → помилка")
r = l.req("initialize", {"processId": None, "capabilities": CAPS, "rootUri": uri(ROOT + "/b"),
                         "workspaceFolders": [{"uri": uri("/nope"), "name": "x"}]})
check("result" in r and r["result"]["serverInfo"]["name"] == "lscode", "поля коренів initialize не впливають")
check(r.get("result", {}).get("lscode") == {"index": "none", "updatedAt": None, "duration": None, "kinds": [],
                                                   "warnings": [], "error": None}, "стан Index: none")
check(open(os.path.join(A, ".lscode", ".gitignore")).read() == "*\n", ".lscode/ з .gitignore у корені")
r = l.req("textDocument/hover", {"textDocument": {"uri": uri(ROOT + "/b/src/lib.rs")}, "position": {"line": 0, "character": 0}})
check("outside the project root" in err_of(r), "файл поза коренем → помилка")
r = l.req("textDocument/hover", {"textDocument": {"uri": uri(A + "/src/lib.rs")}, "position": {"line": 0, "character": 0}})
check("error" not in r, "файл під коренем → без помилки")
check(l.close() == 0, "shutdown + exit → код 0")
shutil.rmtree(os.path.join(A, ".lscode"))

# --- 3. Опис проєкту й запит (SPEC 3.3, 7.1.1)
desc = os.path.join(ROOT, ".lscode.json")
if os.path.exists(desc):
    os.unlink(desc)
l, r = init({})
check("result" in r and r["result"]["capabilities"]["positionEncoding"] == "utf-8", "initialize у корені проєкту")
caps = r["result"]["capabilities"]
check(caps["textDocumentSync"] == {"change": 2, "openClose": False}, "textDocumentSync: change 2, без openClose і save")
check("documentSymbolProvider" not in caps, "documentSymbol не оголошено")
l.notify("initialized", {})


def reindex(files=None):
    p = {"command": "lscode.reindex"}
    if files is not None:
        p["arguments"] = [{"files": [uri(f) for f in files]}]
    return l.req("workspace/executeCommand", p)


r = reindex()
check("no project description" in err_of(r), "без .lscode.json → помилка")
json.dump({"version": 1, "rust": {"cargo": "Cargo.toml"}, "cxx": {"compdb": "compile_commands.json"},
           "docs": {"files": ["doc/**/*.md"]}, "exclude": ["cxx/broken.cpp"]}, open(desc, "w"))
r = l.req("workspace/executeCommand", {"command": "lscode.reindex", "arguments": [{"root": uri(ROOT)}]})
check('unknown key "root"' in err_of(r), "root у reindex → помилка")
r = reindex([])
check("empty list" in err_of(r), "files: [] → помилка")
r = reindex(["/etc/passwd"])
check("outside the project root" in err_of(r), "файл поза коренем → помилка")
r = reindex([ROOT + "/compile_commands.json", ROOT + "/cxx/broken.cpp"])
check("result" in r and r["result"] is None, "файли поза мовами опису й exclude → null")

# Index ще нема — сам lscode нічого не індексує, пропущені файли запиту не дали
sdir = SDIR
time.sleep(0.5)
reqdir = os.path.join(sdir, "requests")
check(not os.path.exists(os.path.join(sdir, "current")) and not (os.path.isdir(reqdir) and os.listdir(reqdir)),
      "Index без запиту не з'являється")

# --- 4. Весь проєкт
t0 = time.time()
r = reindex()
check("result" in r and r["result"] is None, "reindex весь проєкт → null")
end = l.wait_progress_end()
check(end is not None and "message" not in end, "хід індексації: end без помилки (%.1f с)" % (time.time() - t0))
st = json.load(open(os.path.join(sdir, "status.json")))
check(st["state"] == "idle" and set(st) == {"state", "phase", "error", "attempt", "updated", "duration", "kinds",
                                               "warnings"}, "status.json: стан спроби і підсумок Index")
log = open(os.path.join(sdir, "index.log")).read()
check("cxx: " in log and "rust: " in log and "docs: " in log, "підсумки мов — в index.log")
l2, r2 = init({})
check(r2.get("result", {}).get("lscode") == {"index": "ready", "updatedAt": st["updated"],
                                                    "duration": st["duration"], "kinds": st["kinds"],
                                                    "warnings": [], "error": None},
      "новий процес: стан Index ready з updatedAt")
l2.close()

# Navigation з нового Index
time.sleep(0.3)
b = ROOT + "/b/src/lib.rs"
text = open(b).read()
col = text.index("fa()")
r = l.req("textDocument/definition", {"textDocument": {"uri": uri(b)}, "position": {"line": 0, "character": col}})
locs = r.get("result") or []
check(any(x["uri"].endswith("/a/src/lib.rs") for x in locs), "definition Rust між crate'ами")
m = ROOT + "/cxx/main.cpp"
mt = open(m).read()
line = [i for i, s in enumerate(mt.split("\n")) if "Circle" in s][0]
col = mt.split("\n")[line].index("Circle")
r = l.req("textDocument/definition", {"textDocument": {"uri": uri(m)}, "position": {"line": line, "character": col}})
locs = r.get("result") or []
check(any(x["uri"].endswith("/cxx/shape.h") for x in locs), "definition C++ у заголовок")
deps = json.load(open(glob.glob(os.path.join(sdir, "index.*", "cxx-deps.json"))[0]))
check(deps.get("cxx/main.cpp") == ["cxx/shape.h"], "залежності TU → заголовки записано")
check("cxx/broken.cpp" not in deps, "exclude прибрав TU з compdb")
check(os.listdir(os.path.join(sdir, "tmp")) == [], "tmp/ порожній після індексації (DR-76)")


def at(path, method, needle, word, **kw):
    lines = open(path).read().split("\n")
    i = [k for k, s in enumerate(lines) if needle in s][0]
    p = {"textDocument": {"uri": uri(path)}, "position": {"line": i, "character": len(lines[i][:lines[i].index(word)].encode())}}
    p.update(kw)
    return l.req(method, p).get("result")


def where(r):
    return sorted(f"{os.path.relpath(x['uri'][7:], ROOT)}:{x['range']['start']['line'] + 1}" for x in (r or []))


# C у C++ (DR-71)
cu = ROOT + "/cxx/cuse.cpp"
check(where(at(cu, "textDocument/definition", "return cu_twice", "cu_twice")) == ["cxx/cutil.c:2"],
      "C++ → функція C з extern \"C\": definition")
h = at(cu, "textDocument/hover", "return cu_twice", "cu_twice")
check(h is not None and "Подвоєння" in h["contents"]["value"], "C++ → функція C: hover з документацією")
check(where(at(cu, "textDocument/definition", "cpoint p", "cpoint")) == ["cxx/cutil.h:5"], "C++ → struct C: definition")
refs = where(at(ROOT + "/cxx/cutil.h", "textDocument/references", "int cu_twice", "cu_twice",
                context={"includeDeclaration": True}))
check("cxx/cuse.cpp:5" in refs and "cxx/cuse.cpp:2" not in refs, "references функції C: з C++, без коментаря " + str(refs))

# Документація з Rust (DR-80)
check(where(at(ROOT + "/b/src/lib.rs", "textDocument/definition", "NOTE-1", "NOTE-1")) == ["doc/notes.md:3"],
      "Rust: згадка в коментарі → заголовок документа")

# Rust impl (DR-72): трейт у crate a, impl в іншому модулі й в іншому crate
la, lg, lb = ROOT + "/a/src/lib.rs", ROOT + "/a/src/geo.rs", ROOT + "/b/src/lib.rs"
check(where(at(la, "textDocument/implementation", "pub trait Area", "Area")) == ["a/src/geo.rs:9", "b/src/lib.rs:6"],
      "Rust: implementation трейту → рядки impl")
check(where(at(la, "textDocument/implementation", "fn area(&self) -> f64;", "area")) == ["a/src/geo.rs:10", "b/src/lib.rs:7"],
      "Rust: implementation методу трейту")
check(where(at(lg, "textDocument/implementation", "pub struct Square", "Square")) == ["a/src/geo.rs:5", "a/src/geo.rs:9"],
      "Rust: implementation типу → його блоки impl")

# Completion: набране — лише рядок з didChange (SPEC 10.3, 10.5)


def typed(path, line, text):
    l.notify("textDocument/didChange", {"textDocument": {"uri": uri(path), "version": 1}, "contentChanges": [
        {"range": {"start": {"line": line, "character": 0}, "end": {"line": line, "character": len(text.encode())}},
         "text": text}]})


def complete(path, line, character):
    return l.req("textDocument/completion", {"textDocument": {"uri": uri(path)},
                                             "position": {"line": line, "character": character}})


def labels(r):
    return [x["label"] for x in (r.get("result") or {}).get("items", [])]


r = complete(m, 8, 10)
check("no typed line" in err_of(r), "completion без didChange → помилка")
src = mt.split("\n")[8]
head = src[:src.index("c.area")] + "c."
typed(m, 8, head)
r = complete(m, 8, len(head.encode()))
check({"area", "diameter", "label"} <= set(labels(r)), "C++: члени типу з Index і баз після «c.» " + str(labels(r)))
r = complete(m, 8, len(head.encode()) + 1)
check("no typed line" in err_of(r), "курсор не в кінці рядка → помилка")
typed(m, 8, head + "di")
r = complete(m, 8, len((head + "di").encode()))
check(labels(r)[:1] == ["diameter"], "C++: префікс «di» → diameter")
notes = ROOT + "/doc/notes.md"
typed(notes, 0, "окр")
r = complete(notes, 0, len("окр".encode()))
check("окружність" in labels(r), "текст: слова з Index, колонки в байтах UTF-8")
bl = open(lb).read().split("\n")
close = len(bl) - 2   # «}» функції total
typed(lb, close, "    sq.")
r = complete(lb, close, len("    sq."))
check({"area", "diagonal", "side"} <= set(labels(r)), "Rust: «змінна.» у новому рядку (DR-73) " + str(labels(r)))
typed(lb, close, "    a::")
r = complete(lb, close, len("    a::"))
check("geo" in labels(r), "Rust: «crate::» → елементи crate'а (DR-74) " + str(labels(r)))

# --- 5. Атоми
gen_before = open(os.path.join(sdir, "current")).read()
r = reindex([ROOT + "/b/src/lib.rs"])
check(r.get("result", 1) is None, "reindex файлу Rust → null")
l.wait_progress_end()
log = open(os.path.join(sdir, "index.log")).read()
check(log.count("rust-analyzer (rust)") == 1 and "/b" in log and "changed files: 1" in log, "Rust: лише crate b")
check(open(os.path.join(sdir, "current")).read() == gen_before, "часткова індексація — те саме покоління")
r = reindex([ROOT + "/cxx/main.cpp"])
l.wait_progress_end()
log = open(os.path.join(sdir, "index.log")).read()
check("(1 TU)" in log and "main.cpp" in log and "shape.cpp" not in log, "C++: змінений .cpp → лише ця TU")
r = reindex([ROOT + "/cxx/shape.h"])
l.wait_progress_end()
log = open(os.path.join(sdir, "index.log")).read()
check("(2 TU)" in log and "main.cpp" in log and "shape.cpp" in log, "C++: заголовок → усі TU, що його включають")
r = reindex([ROOT + "/cxx/cuse.cpp"])
l.wait_progress_end()
check(where(at(cu, "textDocument/definition", "return cu_twice", "cu_twice")) == ["cxx/cutil.c:2"],
      "часткова індексація .cpp: посилання на C лишаються")
r = reindex([ROOT + "/doc/notes.md"])
check(r.get("result", 1) is None, "reindex документа → null")
l.wait_progress_end()
log = open(os.path.join(sdir, "index.log")).read()
check("scip-clang" not in log and "rust-analyzer" not in log, "документ: Indexer'и не запускались")

# Запити, що збіглися: два підряд → один індексатор забирає обидва
r1 = reindex([ROOT + "/a/src/lib.rs"])
r2 = reindex([ROOT + "/b/src/lib.rs"])
l.wait_progress_end()
time.sleep(0.5)
log = open(os.path.join(sdir, "index.log")).read()
check(not os.listdir(os.path.join(sdir, "requests")), "requests/ порожній після індексації")

# Порожній compdb — помилка запиту (DR-79)
json.dump([], open(os.path.join(ROOT, "compile_commands.json"), "w"))
check("compile_commands.json lists no files" in err_of(reindex()), "порожній compdb → помилка запиту")

# Помилка опису на запит
json.dump({"version": 1, "rust": {"cargo": "Cargo.toml"}, "lua": {}}, open(desc, "w"))
r = reindex()
check('unknown key "lua"' in err_of(r), "невідомий ключ в описі → помилка")
check(l.close() == 0, "завершення")
print("FAILS:", lsp.fails)
shutil.rmtree(TMP, ignore_errors=True)
sys.exit(1 if lsp.fails else 0)
