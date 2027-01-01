#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>

namespace lscode {

// Слова файлу для Text Completion (SPEC 7.6). false — файл пропущено (великий або бінарний, SPEC 7.7).
bool file_words(const std::string& text, std::unordered_map<std::string, uint32_t>& out);

constexpr size_t MAX_FILE_SIZE = 1 << 20;
bool looks_binary(const std::string& text);

} // namespace lscode
