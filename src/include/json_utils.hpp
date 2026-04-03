#pragma once

#include <cctype>
#include <optional>
#include <string>

namespace json_utils {

inline std::optional<std::size_t> find_key(const std::string& json, const std::string& key) {
    const std::string pattern = "\"" + key + "\"";
    std::size_t pos = json.find(pattern);
    if (pos == std::string::npos) {
        return std::nullopt;
    }

    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) {
        return std::nullopt;
    }

    ++pos;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos])) != 0) {
        ++pos;
    }

    if (pos >= json.size()) {
        return std::nullopt;
    }

    return pos;
}

inline std::string encode_code_point_utf8(unsigned int code_point) {
    std::string out;
    if (code_point <= 0x7F) {
        out.push_back(static_cast<char>(code_point));
    } else if (code_point <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | ((code_point >> 6) & 0x1F)));
        out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xE0 | ((code_point >> 12) & 0x0F)));
        out.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
    }
    return out;
}

inline std::optional<std::string> extract_string(const std::string& json, const std::string& key) {
    auto start = find_key(json, key);
    if (!start.has_value() || json[*start] != '"') {
        return std::nullopt;
    }

    std::string value;
    bool escaped = false;
    for (std::size_t index = *start + 1; index < json.size(); ++index) {
        const char ch = json[index];
        if (escaped) {
            switch (ch) {
            case '"':
            case '\\':
            case '/':
                value.push_back(ch);
                break;
            case 'b':
                value.push_back('\b');
                break;
            case 'f':
                value.push_back('\f');
                break;
            case 'n':
                value.push_back('\n');
                break;
            case 'r':
                value.push_back('\r');
                break;
            case 't':
                value.push_back('\t');
                break;
            case 'u':
                if (index + 4 >= json.size()) {
                    return std::nullopt;
                }
                try {
                    const unsigned int code_point =
                        static_cast<unsigned int>(std::stoul(json.substr(index + 1, 4), nullptr, 16));
                    value += encode_code_point_utf8(code_point);
                    index += 4;
                } catch (...) {
                    return std::nullopt;
                }
                break;
            default:
                value.push_back(ch);
                break;
            }
            escaped = false;
            continue;
        }

        if (ch == '\\') {
            escaped = true;
            continue;
        }

        if (ch == '"') {
            return value;
        }

        value.push_back(ch);
    }

    return std::nullopt;
}

inline std::optional<int> extract_int(const std::string& json, const std::string& key) {
    auto start = find_key(json, key);
    if (!start.has_value()) {
        return std::nullopt;
    }

    std::size_t end = *start;
    if (json[end] == '-') {
        ++end;
    }

    while (end < json.size() && std::isdigit(static_cast<unsigned char>(json[end])) != 0) {
        ++end;
    }

    if (end == *start || (end == *start + 1 && json[*start] == '-')) {
        return std::nullopt;
    }

    try {
        return std::stoi(json.substr(*start, end - *start));
    } catch (...) {
        return std::nullopt;
    }
}

}  // namespace json_utils
