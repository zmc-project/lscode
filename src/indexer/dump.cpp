// lscode-index dump — налагодження для розробника lscode (SPEC 9.4).
#include "indexer/indexer.h"
#include "common/store.h"
#include "common/symbol.h"
#include "common/fs.h"
#include "common/paths.h"
#include "common/status.h"
#include "common/text.h"

#include <cstdio>
#include <json/json.h>
#include <sstream>
#include <unistd.h>

namespace lscode {

// ---------- dump (SPEC 9.4) ----------

static void print_sym(Txn& t, uint64_t id) {
    auto s = get_sym(t, id);
    if (!s) { std::printf("sym %llu: none\n", (unsigned long long)id); return; }
    std::printf("sym %llu  %s\n  name=%s kind=%s defs=%u refs=%u parent=%llu\n", (unsigned long long)id,
                s->scip.c_str(), s->name.c_str(), kind_name(s->kind), s->defs, s->refs,
                (unsigned long long)s->parent);
    if (!s->sig.empty()) std::printf("  sig: %s\n", s->sig.c_str());
    if (!s->doc.empty()) std::printf("  doc: %.200s\n", s->doc.c_str());
    for (auto& r : refs_of(t, id)) {
        if (!is_def_role(r.roles)) continue;
        auto f = get_file(t, r.file);
        std::printf("  def: %s:%u:%u%s\n", f ? f->path.c_str() : "?", r.line + 1, r.col + 1,
                    (r.roles & ROLE_FWD_DEF) ? " (declaration)" : "");
    }
    size_t nm = 0;
    members_of(t, id, "", [&](uint64_t m) {
        if (auto ms = get_sym(t, m)) std::printf("  member: %s (%s)\n", ms->name.c_str(), kind_name(ms->kind));
        return ++nm < 50;
    });
    for (auto i : pairs_of(t, DB_IMPLS, id))
        if (auto is = get_sym(t, i)) std::printf("  impl: %s\n", is->scip.c_str());
    for (auto b : pairs_of(t, DB_BASES, id))
        if (auto bs = get_sym(t, b)) std::printf("  base: %s\n", bs->scip.c_str());
}

int run_dump(const std::string& sdir, const std::vector<std::string>& args) {
    if (args.empty()) {
        std::fputs("lscode-index dump <State Dir> files [prefix] | sym <name|SCIP> | at <file>:<line>:<column> | "
                   "words <prefix> | stats\n",
                   stderr);
        return 2;
    }
    int gen = read_current_gen(sdir);
    auto env = gen ? Env::open(gen_dir(sdir, gen), dirname_of(sdir), false) : nullptr;
    if (!env || !env->schema_ok) { std::fputs("lscode-index dump: no Index\n", stderr); return 1; }
    Txn t(*env, false);
    const std::string& what = args[0];
    std::string arg = args.size() > 1 ? args[1] : "";

    if (what == "files") {
        all_files(t, [&](uint32_t id, const FileRec& f) {
            if (!arg.empty() && f.path.rfind(arg, 0) != 0 && f.path.find(arg) == std::string::npos) return;
            std::printf("%6u %-8s src=%u %s\n", id, f.lang.c_str(), f.source, f.path.c_str());
        });
        return 0;
    }
    if (what == "sym") {
        if (auto id = find_sym_id(t, arg)) { print_sym(t, *id); return 0; }
        std::string lower = fold_lower(arg);
        int n = 0;
        names_prefix(t, DB_NAMES, lower, 100000, [&](std::string_view name, uint64_t id, uint32_t) {
            if (name != lower) return false;
            print_sym(t, id);
            return ++n < 20;
        });
        if (!n) std::puts("not found");
        return 0;
    }
    if (what == "at") {
        auto c2 = arg.rfind(':'), c1 = arg.rfind(':', c2 - 1);
        if (c2 == std::string::npos || c1 == std::string::npos) return 2;
        std::string path = project_path(env->root, join(real_path("."), arg.substr(0, c1)));
        int line = std::stoi(arg.substr(c1 + 1, c2 - c1 - 1)) - 1, col = std::stoi(arg.substr(c2 + 1)) - 1;
        auto fid = find_file_id(t, path);
        if (!fid) { std::puts("the file is not in the Index"); return 1; }
        for (auto& o : occ_on_line(t, *fid, uint32_t(line))) {
            bool hit = int(o.col) <= col && (o.end_line > uint32_t(line) || int(o.end_col) > col);
            std::printf("%s %u:%u-%u:%u roles=%u ", hit ? "→" : " ", o.line + 1, o.col + 1, o.end_line + 1,
                        o.end_col + 1, o.roles);
            auto s = get_sym(t, o.sym);
            std::printf("%s\n", s ? s->scip.c_str() : "?");
        }
        return 0;
    }
    if (what == "words") {
        words_prefix(t, fold_lower(arg), 200, [&](std::string_view w, uint32_t n) {
            std::printf("%8u %.*s\n", n, int(w.size()), w.data());
            return true;
        });
        return 0;
    }
    if (what == "stats") {
        static const char* names[] = {"meta", "files", "paths", "syms", "sym_ids", "occ", "refs",
                                      "names", "name_parts", "members", "impls", "bases", "words", "file_words"};
        for (int i = 0; i < DB_COUNT; ++i) {
            MDB_stat ms;
            mdb_stat(t.raw(), env->dbi[i], &ms);
            std::printf("%-11s %10zu entries %8zu pages\n", names[i], ms.ms_entries,
                        ms.ms_branch_pages + ms.ms_leaf_pages + ms.ms_overflow_pages);
        }
        return 0;
    }
    std::fprintf(stderr, "lscode-index dump: unknown dump: %s\n", what.c_str());
    return 2;
}

} // namespace lscode
