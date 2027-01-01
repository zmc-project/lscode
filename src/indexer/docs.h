#pragma once
// Документація (SPEC 7.9, DR-80): заголовки Markdown — визначення, згадки в коді й документах — посилання.
#include "common/store.h"

#include <cstdint>
#include <string>
#include <vector>

namespace lscode {

struct Heading {
    uint32_t line, col, end_col;    // текст заголовка без # (байти)
    std::string text;               // без розмітки
    std::string anchor;             // як у GitHub: «1-запуск»
    std::string label;              // «DR-58»; порожньо — нема
    std::string number;             // «7.2»; порожньо — нема
    std::string intro;              // перший абзац під заголовком
};
std::vector<Heading> parse_headings(const std::vector<std::string>& lines);

// Згадка: symbol — те, на що вона посилається (label_symbol, section_symbol, file_symbol, heading_symbol).
struct Mention {
    uint32_t line, col, end_col;
    std::string symbol;
};
// doc — шлях документа від кореня: у документі розбираються ще й посилання Markdown. "" — код.
std::vector<Mention> find_mentions(const std::vector<std::string>& lines, const std::string& doc = "");

std::string label_symbol(const std::string& label);
std::string section_symbol(const std::string& doc_name, const std::string& number);
std::string file_symbol(const std::string& rel);
std::string heading_symbol(const std::string& rel, const std::string& anchor);
// Назва документа для згадки розділу: SPEC-lscode.md → SPEC; "" — ім'я не з великих латинських літер.
std::string doc_name(const std::string& path);

// Документ: шар Index — заголовки й згадки. false — файл не прочитано, завеликий чи бінарний.
bool index_doc(Writer& w, const std::string& path);
// Згадки в проіндексованому файлі коду; повертає їх кількість.
size_t add_mentions(Writer& w, const std::string& path);

} // namespace lscode
