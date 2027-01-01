#include "indexer/decoder.h"

#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace lscode {

namespace {

struct BadProto {};

struct Reader {
    const uint8_t* p;
    const uint8_t* end;

    bool done() const { return p >= end; }
    uint64_t varint() {
        uint64_t r = 0;
        for (int sh = 0; sh < 64; sh += 7) {
            if (p >= end) throw BadProto{};
            uint8_t c = *p++;
            r |= uint64_t(c & 0x7F) << sh;
            if (c < 0x80) return r;
        }
        throw BadProto{};
    }
    // Повертає (поле, тип). Для типу 2 — підчитувач.
    bool next(uint32_t& field, uint32_t& wt) {
        if (p >= end) return false;
        uint64_t k = varint();
        field = uint32_t(k >> 3);
        wt = uint32_t(k & 7);
        return true;
    }
    Reader sub() {
        uint64_t n = varint();
        if (n > uint64_t(end - p)) throw BadProto{};
        Reader r{p, p + n};
        p += n;
        return r;
    }
    std::string str() {
        Reader r = sub();
        return std::string((const char*)r.p, r.end - r.p);
    }
    void skip(uint32_t wt) {
        switch (wt) {
        case 0: varint(); break;
        case 1: if (end - p < 8) throw BadProto{}; p += 8; break;
        case 2: sub(); break;
        case 5: if (end - p < 4) throw BadProto{}; p += 4; break;
        default: throw BadProto{};
        }
    }
};

void parse_range(Reader& r, uint32_t wt, std::vector<int>& out) {
    if (wt == 2) {
        Reader s = r.sub();
        while (!s.done()) out.push_back(int(int32_t(s.varint())));
    } else if (wt == 0) {
        out.push_back(int(int32_t(r.varint())));
    } else {
        r.skip(wt);
    }
}

ScipOcc parse_occ(Reader r) {
    ScipOcc o;
    std::vector<int> range;
    uint32_t f, wt;
    while (r.next(f, wt)) {
        if (f == 1) parse_range(r, wt, range);
        else if (f == 2 && wt == 2) o.symbol = r.str();
        else if (f == 3 && wt == 0) o.roles = uint32_t(r.varint());
        else r.skip(wt);
    }
    if (range.size() == 3) { o.sl = o.el = range[0]; o.sc = range[1]; o.ec = range[2]; }
    else if (range.size() == 4) { o.sl = range[0]; o.sc = range[1]; o.el = range[2]; o.ec = range[3]; }
    else throw BadProto{};
    return o;
}

ScipRel parse_rel(Reader r) {
    ScipRel x;
    uint32_t f, wt;
    while (r.next(f, wt)) {
        if (f == 1 && wt == 2) x.symbol = r.str();
        else if (f == 2 && wt == 0) x.is_reference = r.varint();
        else if (f == 3 && wt == 0) x.is_implementation = r.varint();
        else if (f == 4 && wt == 0) x.is_type_definition = r.varint();
        else if (f == 5 && wt == 0) x.is_definition = r.varint();
        else r.skip(wt);
    }
    return x;
}

ScipSym parse_sym(Reader r) {
    ScipSym s;
    uint32_t f, wt;
    while (r.next(f, wt)) {
        if (f == 1 && wt == 2) s.symbol = r.str();
        else if (f == 3 && wt == 2) s.docs.push_back(r.str());
        else if (f == 4 && wt == 2) s.rels.push_back(parse_rel(r.sub()));
        else if (f == 5 && wt == 0) s.kind = int(r.varint());
        else if (f == 6 && wt == 2) s.display = r.str();
        else if (f == 7 && wt == 2) {   // signature_documentation: Document
            Reader d = r.sub();
            uint32_t ff, ww;
            while (d.next(ff, ww)) {
                if (ff == 4 && ww == 2) s.sig_lang = d.str();
                else if (ff == 5 && ww == 2) s.sig = d.str();
                else d.skip(ww);
            }
        } else if (f == 8 && wt == 2) s.enclosing = r.str();
        else r.skip(wt);
    }
    return s;
}

ScipDoc parse_doc(Reader r) {
    ScipDoc d;
    uint32_t f, wt;
    while (r.next(f, wt)) {
        if (f == 1 && wt == 2) d.relative_path = r.str();
        else if (f == 2 && wt == 2) d.occs.push_back(parse_occ(r.sub()));
        else if (f == 3 && wt == 2) d.syms.push_back(parse_sym(r.sub()));
        else if (f == 4 && wt == 2) d.language = r.str();
        else if (f == 6 && wt == 0) d.position_encoding = int(r.varint());
        else r.skip(wt);
    }
    return d;
}

ScipMeta parse_meta(Reader r) {
    ScipMeta m;
    uint32_t f, wt;
    while (r.next(f, wt)) {
        if (f == 2 && wt == 2) {   // tool_info
            Reader t = r.sub();
            uint32_t ff, ww;
            while (t.next(ff, ww)) {
                if (ff == 1 && ww == 2) m.tool = t.str();
                else t.skip(ww);
            }
        } else if (f == 3 && wt == 2) m.project_root = r.str();
        else if (f == 4 && wt == 0) m.text_encoding = int(r.varint());
        else r.skip(wt);
    }
    return m;
}

} // namespace

ScipResult read_scip(const std::string& path, const std::function<void(const ScipMeta&)>& on_meta,
                     const std::function<void(ScipDoc&&)>& on_doc, const std::function<void(ScipSym&&)>& on_external) {
    ScipResult res;
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) { res.error = "cannot open " + path; res.truncated = true; return res; }
    struct stat st;
    if (::fstat(fd, &st) != 0 || st.st_size == 0) {
        ::close(fd);
        res.error = "empty SCIP file";
        res.truncated = true;
        return res;
    }
    void* m = ::mmap(nullptr, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);
    if (m == MAP_FAILED) { res.error = "mmap"; res.truncated = true; return res; }
    ::madvise(m, st.st_size, MADV_SEQUENTIAL);
    Reader r{(const uint8_t*)m, (const uint8_t*)m + st.st_size};
    try {
        uint32_t f, wt;
        while (r.next(f, wt)) {
            if (f == 1 && wt == 2) { if (on_meta) on_meta(parse_meta(r.sub())); }
            else if (f == 2 && wt == 2) {
                ScipDoc d = parse_doc(r.sub());   // спершу повністю розібрати, потім віддати
                ++res.docs;
                on_doc(std::move(d));
            } else if (f == 3 && wt == 2) {
                ScipSym s = parse_sym(r.sub());
                if (on_external) on_external(std::move(s));
            } else r.skip(wt);
        }
    } catch (const BadProto&) {
        res.truncated = true;
        res.error = "truncated or damaged after " + std::to_string(res.docs) + " documents";
    }
    ::munmap(m, st.st_size);
    return res;
}

} // namespace lscode
