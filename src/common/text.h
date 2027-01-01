#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace lscode {

std::string trim(std::string_view s);
bool starts_with(std::string_view s, std::string_view p);
bool ends_with(std::string_view s, std::string_view p);

// UTF-8: декодування одного символу; повертає кодову точку і зсуває i.
uint32_t utf8_next(std::string_view s, size_t& i);
void utf8_append(std::string& out, uint32_t cp);

// Перерахунок колонок (SPEC 11). Усі повертають 0-базовий байтовий зсув.
size_t char_col_to_byte(std::string_view line, size_t chars);        // N символів від початку
size_t utf16_to_byte(std::string_view line, size_t units);
size_t byte_to_utf16(std::string_view line, size_t bytes);
size_t byte_to_char(std::string_view line, size_t bytes);

// Нижній регістр для ключів пошуку: ASCII, Latin-1, кирилиця.
std::string fold_lower(std::string_view s);
bool has_upper(std::string_view s);
bool is_word_cp(uint32_t cp);        // літера, цифра або _
bool is_ident_start_cp(uint32_t cp); // не цифра

// Частини імені за camelCase/PascalCase, _ і цифрами (DR-40), у нижньому регістрі.
std::vector<std::string> name_parts(std::string_view name);

// Слова для Text Completion (SPEC 7.6): від min_len символів.
template <class F> void for_each_word(std::string_view text, size_t min_len, F&& f);

} // namespace lscode

#include "common/text_inl.h"
