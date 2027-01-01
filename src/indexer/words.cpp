#include "indexer/words.h"
#include "common/text.h"

#include <cstring>

namespace lscode {

bool looks_binary(const std::string& text) {
    size_t n = text.size() < 8192 ? text.size() : 8192;
    return std::memchr(text.data(), 0, n) != nullptr;
}

bool file_words(const std::string& text, std::unordered_map<std::string, uint32_t>& out) {
    if (text.size() > MAX_FILE_SIZE || looks_binary(text)) return false;
    for_each_word(text, 4, [&](std::string_view w) { ++out[std::string(w)]; });
    return true;
}

} // namespace lscode
