#pragma once
// Розбір рядків SCIP-символів: `<scheme> <manager> <package> <version> <descriptors>` або `local <id>`.
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lscode {

struct Descriptor {
    std::string name;
    std::string disamb;   // для методу: вміст дужок
    char suffix = 0;      // '/', '#', '.', ':', '!', 'm' (метод), '[' (type param), '(' (param)
};

struct ParsedSymbol {
    bool local = false;
    std::string prefix;              // `scheme manager package version ` разом із пробілом
    std::vector<Descriptor> desc;
};

std::optional<ParsedSymbol> parse_symbol(std::string_view s);
std::string format_symbol(const ParsedSymbol& p, size_t n_desc);

// Ім'я символу — останній дескриптор (без type-param/param у кінці).
std::string symbol_name(const ParsedSymbol& p);

// Батько (SPEC 8.2). Для методів з impl-блоку Rust — сам тип (DR-42).
std::string parent_symbol(const ParsedSymbol& p);

// Для `…impl#[T][Trait]method().` — символ методу трейту `…Trait#method().` і символи типів.
struct RustImpl {
    std::string block;        // …impl#[T][Trait] — символ блоку (DR-72)
    std::string member;       // …method(). — частина символу після блоку (порожньо для самого блоку)
    std::string type_name;    // T без generics і шляху
    std::string trait_name;   // Trait (порожньо для inherent impl)
    // Символи з префікса модуля блоку (DR-42) — лише запасний шлях, коли заголовка impl нема (DR-72).
    std::string type_sym;     // …T#
    std::string trait_sym;    // …Trait# (порожньо для inherent impl)
    std::string trait_member; // …Trait#method(). (порожньо для inherent impl)
};
std::optional<RustImpl> rust_impl_of(const ParsedSymbol& p);

// Символ crate'а rust-analyzer: `rust-analyzer cargo <crate> <версія> crate/` (DR-74).
bool is_rust_crate(const ParsedSymbol& p);
std::string crate_name(const ParsedSymbol& p);   // з префікса: `mc-text` → `mc_text`

// Вид символу: SCIP Kind (якщо не 0) або суфікс дескриптора.
uint8_t kind_of(int scip_kind, const ParsedSymbol& p);
bool is_type_kind(uint8_t k);
const char* kind_name(uint8_t k);

} // namespace lscode
