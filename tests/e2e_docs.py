"""Наскрізна перевірка документації, шляхів, compdb і стану Index (SPEC 16; DR-78…DR-81).

Запуск з кореня репозиторію: python3 tests/e2e_docs.py <каталог збирання>/lscode
Потрібні: scip-clang у <prefix>/lib/lscode збирання, c++. Rust не потрібен, тому йде швидко й незалежно від e2e.py.
"""
import glob, json, os, shutil, sys, tempfile, time

import lsp
from lsp import check, err_of, uri

TMP = os.path.realpath(tempfile.mkdtemp(prefix="lscode-e2e-docs-"))
ROOT = os.path.join(TMP, "proj")


def put(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    open(path, "w").write(text)


def compdb(files, directory):
    put(ROOT + "/build/cc.json", json.dumps([{"directory": directory, "file": f, "arguments": ["cc" if f.endswith(".c") else "c++", "-Isrc", "-c", f]}
                                             for f in files]))


def describe(**kw):
    put(ROOT + "/.lscode.json", json.dumps({"version": 1, **kw}))


put(ROOT + "/src/a.h", "// DR-1: чому так\nint alpha_value();\n")
put(ROOT + "/src/a.cpp", '#include "a.h"\n// SPEC 1.1, 1.2; doc/guide.md#як-читати, NONE-9\nint alpha_value() { return 1; }\n')
put(ROOT + "/doc/SPEC-x.md", "# SPEC\n\n## 1. Основа\n\n### 1.1 Перше (DR-1)\n\nПерший абзац.\n\n### 1.2 Друге\n")
put(ROOT + "/doc/DR.md", "# Рішення\n\n## DR-1 · Чому так\n\nБо alpha_value проста.\n\nДалі.\n")
put(ROOT + "/doc/guide.md", "# Довідка\n\n[рішення](DR.md#dr-1--чому-так)\n\n## Як читати\n\nПо порядку.\n")
put(TMP + "/ext/part.md", "## DR-1 · Друге джерело\n\nЗовнішнє.\n")
put(TMP + "/extsrc/e.cpp", "int ext_fn() { return 2; }\n")
put(ROOT + "/src/in/i.cpp", "// DR-1\nint in_fn() { return 2; }\nint in_use() { return in_fn(); }\n")
os.symlink(TMP + "/ext", ROOT + "/doc/ext")
os.symlink(ROOT + "/doc", ROOT + "/doc/loop")
os.symlink(TMP + "/extsrc", ROOT + "/extsrc")   # код поза проєктом: scip-clang його не індексує
os.symlink(ROOT + "/src/in", ROOT + "/inlink")   # а symlink усередині проєкту — індексує справжній файл
SRCS = ["src/a.cpp", "inlink/i.cpp"]
LINKED = "cxx.compdb: 1 of 3 files are skipped, they are outside the project behind a symlink: extsrc/e.cpp"
compdb(SRCS + ["extsrc/e.cpp"], ROOT)
describe(cxx={"compdb": "build/cc.json"}, docs={"files": ["doc/**/*.md"]})

l, r = lsp.init(ROOT)
l.notify("initialized", {})


def reindex(files=None):
    p = {"command": "lscode.reindex"}
    if files is not None:
        p["arguments"] = [{"files": [uri(f) for f in files]}]
    return l.req("workspace/executeCommand", p)


def at(path, method, needle, word, root=None, **kw):
    path = os.path.join(root or ROOT, path)
    lines = open(path).read().split("\n")
    i = [k for k, s in enumerate(lines) if needle in s][0]
    p = {"textDocument": {"uri": uri(path)}, "position": {"line": i, "character": len(lines[i][:lines[i].index(word)].encode())}}
    p.update(kw)
    r = l.req("textDocument/" + method, p)
    if "error" in r:   # інакше помилка сервера виглядає як «нічого не знайдено»
        check(False, method + " " + os.path.basename(path) + " → помилка: " + err_of(r))
    return r.get("result")


def where(r, root=None):
    from urllib.parse import unquote
    return sorted(f"{os.path.relpath(unquote(x['uri'][7:]), root or ROOT)}:{x['range']['start']['line'] + 1}" for x in (r or []))


# --- 1. Стан Index після індексації (DR-81)
r = reindex()
check("result" in r, "весь проєкт → null " + err_of(r))
st = l.wait_state()
kinds = {k["name"]: k["files"] for k in st["kinds"]}
check(st["index"] == "ready" and st["error"] is None and st["warnings"] == [LINKED] and st["duration"] >= 1, "$/lscode/state після індексації")
check([k["name"] for k in st["kinds"]] == ["cxx", "docs"] and kinds["docs"] == 4, "кількість файлів за видами, петля symlink не подвоює " + str(kinds))
l2, r2 = lsp.init(ROOT)
check(r2["result"]["lscode"] == st, "initialize дає той самий об'єкт")
l2.close()

# --- 2. Документація (DR-80)
check(where(at("src/a.h", "definition", "DR-1", "DR-1")) == ["doc/DR.md:3", "doc/ext/part.md:1"], "мітка в заголовку C++ → обидва документи")
check(where(at("src/a.cpp", "definition", "SPEC 1.1", "SPEC 1.1")) == ["doc/SPEC-x.md:5"], "розділ → заголовок")
check(where(at("src/a.cpp", "definition", "SPEC 1.1", "1.2")) == ["doc/SPEC-x.md:9"], "другий розділ переліку")
check(where(at("src/a.cpp", "definition", "doc/guide", "guide")) == ["doc/guide.md:5"], "шлях з якорем")
check(at("src/a.cpp", "definition", "NONE-9", "NONE-9") == [], "мітка без визначення → порожньо")
check(where(at("doc/guide.md", "definition", "[рішення]", "DR.md")) == ["doc/DR.md:3"], "посилання Markdown")
h = at("src/a.cpp", "hover", "SPEC 1.1", "SPEC")
check(h and "Перше" in h["contents"]["value"] and "Перший абзац." in h["contents"]["value"], "hover: заголовок і перший абзац")
h = at("src/a.h", "hover", "DR-1", "DR-1")
check(h and "проста" in h["contents"]["value"] and "Зовнішнє" in h["contents"]["value"], "hover однакової мітки — обидва")
refs = where(at("doc/DR.md", "references", "## DR-1", "DR-1", context={"includeDeclaration": False}))
want = ["doc/SPEC-x.md:5", "doc/guide.md:3", "src/a.h:1", "src/in/i.cpp:1"]
check(refs == want, "references на заголовку: код і документи " + str(refs))
r = l.req("workspace/symbol", {"query": "DR-1"})
check("DR-1 · Чому так" in [x["name"] for x in r["result"]], "заголовок у пошуку символів")


def complete(path, text):
    u = uri(os.path.join(ROOT, path))
    n = len(text.encode())
    l.notify("textDocument/didChange", {"textDocument": {"uri": u, "version": 1}, "contentChanges": [
        {"range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": n}}, "text": text}]})
    r = l.req("textDocument/completion", {"textDocument": {"uri": u}, "position": {"line": 0, "character": n}})
    return [x["label"] for x in r["result"]["items"]]


check("alpha_value" in complete("src/a.cpp", "    alph"), "Completion символу")
check(not any(" " in x for x in complete("src/a.cpp", "    Пер")), "заголовків у Completion нема")

# --- 3. Код за symlink (DR-78)
d = where(at("src/in/i.cpp", "definition", "return in_fn", "in_fn"))
check(d == ["src/in/i.cpp:2"], "compdb називає файл через symlink у проєкті: definition " + str(d))
put(ROOT + "/src/in/i.cpp", "// DR-1\n\nint in_fn() { return 2; }\nint in_use() { return in_fn(); }\n")
reindex([ROOT + "/src/in/i.cpp"])
l.wait_state()
d = where(at("src/in/i.cpp", "definition", "return in_fn", "in_fn"))
check(d == ["src/in/i.cpp:3"], "і часткова індексація його знаходить " + str(d))
put(ROOT + "/src/in/i.cpp", "// DR-1\n\n\nint in_fn() { return 2; }\nint in_use() { return in_fn(); }\n")
reindex([ROOT + "/inlink/i.cpp"])
l.wait_state()
d = where(at("src/in/i.cpp", "definition", "return in_fn", "in_fn"))
check(d == ["src/in/i.cpp:4"], "і коли клієнт називає його через symlink " + str(d))

# --- 4. Часткова індексація: згадки в коді лишаються, новий документ підхоплюється
put(ROOT + "/doc/new.md", "## NONE-9 Тепер є\n")
reindex([ROOT + "/doc/new.md"])
st = l.wait_state()
check({k["name"]: k["files"] for k in st["kinds"]} == {**kinds, "docs": 5}, "новий документ пораховано")
check(where(at("src/a.cpp", "definition", "NONE-9", "NONE-9")) == ["doc/new.md:1"], "визначення з'явилося — код не переіндексовувався")
reindex([ROOT + "/src/a.cpp"])
l.wait_state()
check(where(at("src/a.cpp", "definition", "SPEC 1.1", "SPEC 1.1")) == ["doc/SPEC-x.md:5"], "згадки після часткової індексації коду")
os.unlink(ROOT + "/doc/new.md")
reindex([ROOT + "/doc/new.md"])
st = l.wait_state()
check(st["kinds"][-1]["files"] == 4 and at("src/a.cpp", "definition", "NONE-9", "NONE-9") == [], "видалений документ зник")

# --- 5. Заголовок, спільний для C і C++ (DR-84): обидві його частини, хоч яка TU дійшла першою
put(ROOT + "/src/u.h", '#pragma once\n#ifdef __cplusplus\nextern "C" {\n#endif\nstruct cpoint { int x, y; };\n/// Подвоєння.\n'
    'int cu_twice(int v);\n#ifdef __cplusplus\n}\nstruct cpponly { int z; };\n#endif\n'
    'static inline int shared(int v) { int loc = v; return loc; }\n// DR-1\n')
put(ROOT + "/src/u.c", '#include "u.h"\nint cu_twice(int v) { return shared(v) * 2; }\n')
put(ROOT + "/src/use.cpp", '#include "u.h"\nint use_u() {\n    cpoint p{1, 2};\n    cpponly q{3};\n    return cu_twice(p.x) + q.z + shared(1);\n}\n')
compdb(SRCS + ["src/use.cpp", "src/u.c"], ROOT)


def shared_header(what):
    got = {n: where(at("src/use.cpp", "definition", s, n)) for n, s in
           (("cpoint", "cpoint p"), ("cpponly", "cpponly q"), ("cu_twice", "return cu_twice"), ("shared", "shared(1)"))}
    ok = got == {"cpoint": ["src/u.h:5"], "cpponly": ["src/u.h:10"], "cu_twice": ["src/u.c:2"], "shared": ["src/u.h:12"]}
    ok = ok and where(at("src/u.h", "definition", "return loc", "loc")) == ["src/u.h:12"]
    r = where(at("src/u.h", "references", "// DR-1", "DR-1", context={"includeDeclaration": False}))
    return ok and r.count("src/u.h:13") == 1, what + ("" if ok else " " + str(got))


bad = []
for i in range(8):   # гонка TU: раніше губилося приблизно кожного четвертого разу
    reindex()
    st = l.wait_state()
    ok, msg = shared_header("")
    if not ok or st["error"]:
        bad.append(msg + str(st["error"]))
check(not bad, "спільний заголовок C і C++: обидві частини після 8 індексацій " + str(bad[:2]))
put(ROOT + "/src/u.h", open(ROOT + "/src/u.h").read() + "// кінець\n")
reindex([ROOT + "/src/u.h"])
l.wait_state()
check(*shared_header("спільний заголовок після часткової індексації"))

# --- 6. compdb (DR-79)
compdb(SRCS + ["src/gone.cpp"], ROOT)
r = reindex()
st = l.wait_state()
check(st["error"] is None and st["warnings"] == ["cxx.compdb: 1 of 3 files are missing: src/gone.cpp"], "бракує частини → попередження " + str(st["warnings"]))
good = st
compdb(["src/a.cpp"], TMP + "/old/proj")
t0 = time.time()
e = err_of(reindex())
check("build/cc.json is out of date" in e and "no directory " + TMP + "/old;" in e and time.time() - t0 < 2, "мертвий compdb → помилка одразу: " + e)
shutil.copytree(ROOT, TMP + "/copy", symlinks=True)
compdb(["src/a.cpp"], TMP + "/copy")
e = err_of(reindex())
check("belongs to another directory" in e and TMP + "/copy/src" in e, "compdb іншої копії → помилка: " + e)
l3, r3 = lsp.init(ROOT)
check(r3["result"]["lscode"] == good, "відмова в запиті стану Index не змінила")
l3.close()

# --- 7. Каталогу збирання нема; невдала індексація лишає Index і його підсумок (DR-61, DR-79, DR-81)
compdb([ROOT + "/src/a.cpp"], ROOT + "/gone-build")
e = err_of(reindex())
check("can be compiled" in e and ROOT + "/gone-build;" in e, "нема каталогу збирання → помилка: " + e)
compdb(SRCS, ROOT)
os.rename(ROOT + "/doc", ROOT + "/doc.off")
os.makedirs(ROOT + "/doc")
put(ROOT + "/doc/one.md", "# One\n")
os.chmod(ROOT + "/src/a.cpp", 0)
os.chmod(ROOT + "/src/in/i.cpp", 0)
r = reindex()
st = l.wait_state()
check("result" in r and st["error"] and st["index"] == "ready", "збій індексації → error, Index лишився: " + str(st["error"]))
check({k: st[k] for k in st if k != "error"} == {k: good[k] for k in good if k != "error"}, "підсумок — від попереднього Index")
os.chmod(ROOT + "/src/a.cpp", 0o644)
os.chmod(ROOT + "/src/in/i.cpp", 0o644)
shutil.rmtree(ROOT + "/doc")
os.rename(ROOT + "/doc.off", ROOT + "/doc")

# --- 8. Звістка про те саме покоління вдруге: сервер, що відстав, дістає її і від status.json, і від current
cur = open(ROOT + "/.lscode/current").read()
for _ in range(5):
    open(TMP + "/current", "w").write(cur)
    os.replace(TMP + "/current", ROOT + "/.lscode/current")
    time.sleep(0.05)
    r = l.req("textDocument/definition", {"textDocument": {"uri": uri(ROOT + "/src/a.cpp")}, "position": {"line": 0, "character": 0}})
    if "error" in r:
        break
check("result" in r, "повторна звістка про те саме покоління Index не ламає " + err_of(r))

# --- 9. .lscode/ видалено при живому сервері: Index збирається наново, і клієнт про це дізнається
shutil.rmtree(ROOT + "/.lscode")
open(ROOT + "/current", "w").write("7")   # файл проєкту з таким іменем — не наш
reindex()
st = l.wait_state(20)
check(st["index"] == "ready" and st["error"] is None and st["duration"] >= 1, "після видалення .lscode/ — стан нового Index")
check(where(at("src/a.cpp", "definition", "SPEC 1.1", "SPEC 1.1")) == ["doc/SPEC-x.md:5"], "і відповіді з нього")
os.unlink(ROOT + "/current")

# --- 10. Корінь через symlink і переїзд проєкту (DR-78)
os.symlink(ROOT, TMP + "/alias")
check(where(at("src/a.cpp", "definition", "SPEC 1.1", "SPEC 1.1", root=TMP + "/alias")) == ["doc/SPEC-x.md:5"], "файл, відкритий через symlink на корінь")
l.close()
NEW = TMP + "/moved"
os.rename(ROOT, NEW)
l, r = lsp.init(NEW)
check(r["result"]["lscode"]["index"] == "ready", "після переїзду Index ready")
check(where(at("src/a.cpp", "definition", "return 1", "alpha_value", root=NEW), NEW) == ["src/a.cpp:3"], "після переїзду definition працює без індексації")
check(where(at("src/a.cpp", "definition", "SPEC 1.1", "SPEC 1.1", root=NEW), NEW) == ["doc/SPEC-x.md:5"], "після переїзду документація — теж")
check(l.close() == 0, "завершення")

print("FAILS:", lsp.fails)
shutil.rmtree(TMP, ignore_errors=True)
sys.exit(1 if lsp.fails else 0)
