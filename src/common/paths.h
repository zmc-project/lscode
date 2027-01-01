#pragma once
#include <string>

namespace lscode {

// State Dir проєкту — <корінь>/.lscode (SPEC 3.2, DR-69). Створює каталог і його .gitignore, якщо їх немає.
std::string state_dir(const std::string& root);
std::string real_path(const std::string& p);   // realpath або нормалізований шлях, якщо файлу немає
std::string join(const std::string& a, const std::string& b);
std::string dirname_of(const std::string& p);
std::string basename_of(const std::string& p);
std::string lexically_normal(const std::string& p);
bool is_under(const std::string& path, const std::string& dir);
// Шлях файлу, яким його видно з кореня (SPEC 3.1, DR-78): symlink усередині проєкту не розкривається.
// root — справжній шлях кореня. Поза коренем — "".
std::string project_path(const std::string& root, const std::string& path);
// Відносно кореня і назад; path поза коренем (чи сам корінь) — "".
std::string to_rel(const std::string& root, const std::string& path);
std::string from_rel(const std::string& root, const std::string& rel);
std::string self_exe();

// file:///a%20b → /a b
bool is_file_uri(const std::string& uri);
std::string uri_to_path(const std::string& uri);
std::string path_to_uri(const std::string& path);

} // namespace lscode
