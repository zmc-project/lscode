#pragma once

namespace lscode {

template <class F> void for_each_word(std::string_view text, size_t min_len, F&& f) {
    size_t i = 0, n = text.size();
    while (i < n) {
        size_t start = i;
        uint32_t cp = utf8_next(text, i);
        if (!is_word_cp(cp) || !is_ident_start_cp(cp)) {
            if (is_word_cp(cp)) {  // цифра: пропустити весь токен
                while (i < n) {
                    size_t j = i;
                    if (!is_word_cp(utf8_next(text, j))) break;
                    i = j;
                }
            }
            continue;
        }
        size_t chars = 1;
        while (i < n) {
            size_t j = i;
            uint32_t c = utf8_next(text, j);
            if (!is_word_cp(c)) break;
            i = j;
            ++chars;
        }
        if (chars >= min_len) f(text.substr(start, i - start));
    }
}

} // namespace lscode
