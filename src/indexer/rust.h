#pragma once
// Rust: crate'и workspace'у з cargo metadata (SPEC 7.3).
#include <string>
#include <vector>

namespace lscode {

struct Crate {
    std::string name;
    std::string dir;   // каталог Cargo.toml crate'а
};

// cargo того самого toolchain, що й rust-analyzer (поруч з ним). false — не вдалося, текст у err.
bool cargo_crates(const std::string& rust_analyzer, const std::string& manifest, std::vector<Crate>& out,
                  std::string& err);

// Crate, у каталозі якого лежить файл (найглибший); nullptr — жодного.
const Crate* crate_of(const std::vector<Crate>& crates, const std::string& path);

} // namespace lscode
