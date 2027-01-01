#pragma once
// Зовнішні програми: Indexer'и і сам індексатор (SPEC 7.1.1, 7.2, 7.3; DR-50, DR-51, DR-57, DR-59).
#include <string>
#include <vector>

namespace lscode {

// Indexer C/C++ — лише той, що ставить субпакет lscode-scip-clang: <prefix>/lib/lscode/scip-clang
// фіксованої версії. Ні PATH, ні налаштувань: інша версія не перевірена (DR-50).
std::string scip_clang_path();
inline constexpr const char* SCIP_CLANG_INSTALL = "sudo apt install lscode-scip-clang";

// rust-analyzer того самого toolchain, яким збирається проєкт (DR-51): з rustup — `rustup which
// rust-analyzer` у каталозі маніфесту (враховує rust-toolchain.toml); без rustup — /usr/bin/rust-analyzer
// з Debian. Порожній рядок — немає; тоді в install — команда встановлення.
std::string rust_analyzer_path(const std::string& manifest_dir, std::string* install = nullptr);

// Індексатор lscode-index (DR-57): поруч із сервером, якщо це каталог збирання, інакше <prefix>/lib/lscode.
std::string indexer_path();

bool is_executable(const std::string& path);
std::string which(const std::string& name);

// Запуск без shell; stdout — у out (stderr відкидається); true — код виходу 0.
// in — вміст stdin; env — усе середовище програми замість нашого; keep_stderr — stderr лишається нашим.
bool run_capture(const std::vector<std::string>& argv, const std::string& cwd, std::string& out,
                 const std::string* in = nullptr, const std::vector<std::string>* env = nullptr,
                 bool keep_stderr = false);

} // namespace lscode
