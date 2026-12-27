#pragma once

// 轻量的 JSON5 解析器（输出 nlohmann::json）。
// 支持单行/多行注释、单引号字符串、未加引号的对象键、尾逗号、十六进制/正负号/小数点首尾数字、
// Infinity/NaN、字符串续行与 \xHH / \uHHHH（含 UTF-16 代理对）转义。

#include <nlohmann/json.hpp>

#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace catofficial::app::json5 {
using json = nlohmann::json;

namespace detail {

class Parser {
public:
    explicit Parser(std::string_view input) : s_(input) {}

    std::optional<json> parse() {
        // 跳过 UTF-8 BOM
        if (s_.size() >= 3 && static_cast<unsigned char>(s_[0]) == 0xEF
            && static_cast<unsigned char>(s_[1]) == 0xBB && static_cast<unsigned char>(s_[2]) == 0xBF) {
            p_ = 3;
        }
        if (!skipWhitespaceAndComments()) return std::nullopt;
        auto val = parseValue(0);
        if (!val) return std::nullopt;
        if (!skipWhitespaceAndComments()) return std::nullopt;
        if (p_ != s_.size()) return std::nullopt;
        return val;
    }

private:
    static constexpr int kMaxDepth = 256;

    bool eof() const { return p_ >= s_.size(); }
    unsigned char peek(std::size_t offset = 0) const {
        return p_ + offset < s_.size() ? static_cast<unsigned char>(s_[p_ + offset]) : 0;
    }

    static bool isHex(unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    }
    static int hexVal(unsigned char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    }

    bool isLineTerminatorAt(std::size_t pos) const {
        if (pos >= s_.size()) return false;
        const unsigned char c = static_cast<unsigned char>(s_[pos]);
        if (c == '\n' || c == '\r') return true;
        // U+2028 (LS) = E2 80 A8, U+2029 (PS) = E2 80 A9
        if (c == 0xE2 && pos + 2 < s_.size() && static_cast<unsigned char>(s_[pos + 1]) == 0x80) {
            const unsigned char b2 = static_cast<unsigned char>(s_[pos + 2]);
            if (b2 == 0xA8 || b2 == 0xA9) return true;
        }
        return false;
    }

    std::size_t whitespaceLenAt(std::size_t pos) const {
        if (pos >= s_.size()) return 0;
        const unsigned char c = static_cast<unsigned char>(s_[pos]);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f') return 1;
        // NBSP U+00A0 = C2 A0
        if (c == 0xC2 && pos + 1 < s_.size() && static_cast<unsigned char>(s_[pos + 1]) == 0xA0) return 2;
        // BOM / ZWNBSP U+FEFF = EF BB BF
        if (c == 0xEF && pos + 2 < s_.size() && static_cast<unsigned char>(s_[pos + 1]) == 0xBB
            && static_cast<unsigned char>(s_[pos + 2]) == 0xBF) return 3;
        // U+2028, U+2029, U+2000..U+200A, U+202F, U+205F
        if (c == 0xE2 && pos + 2 < s_.size()) {
            const unsigned char b1 = static_cast<unsigned char>(s_[pos + 1]);
            const unsigned char b2 = static_cast<unsigned char>(s_[pos + 2]);
            if (b1 == 0x80 && ((b2 <= 0x8A) || b2 == 0xA8 || b2 == 0xA9 || b2 == 0xAF)) return 3;
            if (b1 == 0x81 && b2 == 0x9F) return 3;
        }
        // U+3000 Ideographic Space = E3 80 80
        if (c == 0xE3 && pos + 2 < s_.size() && static_cast<unsigned char>(s_[pos + 1]) == 0x80
            && static_cast<unsigned char>(s_[pos + 2]) == 0x80) return 3;
        return 0;
    }

    bool skipWhitespaceAndComments() {
        while (!eof()) {
            if (const std::size_t ws = whitespaceLenAt(p_); ws > 0) {
                p_ += ws;
                continue;
            }
            if (peek() == '/' && peek(1) == '/') {
                p_ += 2;
                while (!eof() && !isLineTerminatorAt(p_)) ++p_;
                continue;
            }
            if (peek() == '/' && peek(1) == '*') {
                p_ += 2;
                bool closed = false;
                while (p_ + 1 < s_.size()) {
                    if (s_[p_] == '*' && s_[p_ + 1] == '/') { p_ += 2; closed = true; break; }
                    ++p_;
                }
                if (!closed) return false;
                continue;
            }
            break;
        }
        return true;
    }

    static void appendUtf8(std::string& out, uint32_t cp) {
        // 不成对的代理项没有对应字符，写成 U+FFFD，保证结果始终是有效的 UTF-8。
        if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;
        if (cp <= 0x7F) {
            out += static_cast<char>(cp);
        } else if (cp <= 0x7FF) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp <= 0xFFFF) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp <= 0x10FFFF) {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }

    std::optional<uint32_t> readHexDigits(std::size_t count) {
        if (p_ + count > s_.size()) return std::nullopt;
        uint32_t v = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const int d = hexVal(static_cast<unsigned char>(s_[p_++]));
            if (d < 0) return std::nullopt;
            v = (v << 4) | static_cast<uint32_t>(d);
        }
        return v;
    }

    std::optional<uint32_t> parseUnicodeEscape() {
        auto hi = readHexDigits(4);
        if (!hi) return std::nullopt;
        uint32_t cp = *hi;
        if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (p_ + 2 <= s_.size() && s_[p_] == '\\' && s_[p_ + 1] == 'u') {
                const std::size_t save = p_;
                p_ += 2;
                if (auto lo = readHexDigits(4); lo && *lo >= 0xDC00 && *lo <= 0xDFFF) {
                    cp = 0x10000 + (((cp - 0xD800) << 10) | (*lo - 0xDC00));
                } else {
                    p_ = save;
                }
            }
        }
        return cp;
    }

    std::optional<std::string> parseString() {
        const char quote = s_[p_++];
        std::string out;
        while (!eof()) {
            const char c = s_[p_];
            if (c == quote) { ++p_; return out; }
            if (c == '\n' || c == '\r') return std::nullopt;
            if (c == '\\') {
                ++p_;
                if (eof()) return std::nullopt;
                const unsigned char esc = static_cast<unsigned char>(s_[p_]);
                // 行续接：\<CR><LF>, \<LF>, \<CR>, \<LS>, \<PS>
                if (esc == '\r') {
                    ++p_;
                    if (!eof() && s_[p_] == '\n') ++p_;
                    continue;
                }
                if (esc == '\n') { ++p_; continue; }
                if (esc == 0xE2 && p_ + 2 < s_.size() && static_cast<unsigned char>(s_[p_ + 1]) == 0x80) {
                    const unsigned char b2 = static_cast<unsigned char>(s_[p_ + 2]);
                    if (b2 == 0xA8 || b2 == 0xA9) { p_ += 3; continue; }
                }
                ++p_;
                switch (esc) {
                case '\'': out += '\''; break;
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'v': out += '\v'; break;
                case '0':
                    if (!eof() && s_[p_] >= '0' && s_[p_] <= '9') return std::nullopt;
                    out += '\0';
                    break;
                case 'x': {
                    auto cp = readHexDigits(2);
                    if (!cp) return std::nullopt;
                    appendUtf8(out, *cp);
                    break;
                }
                case 'u': {
                    auto cp = parseUnicodeEscape();
                    if (!cp) return std::nullopt;
                    appendUtf8(out, *cp);
                    break;
                }
                default:
                    if (esc >= '1' && esc <= '9') return std::nullopt;
                    out += static_cast<char>(esc);
                    break;
                }
                continue;
            }
            out += s_[p_++];
        }
        return std::nullopt;
    }

    static bool isIdentStartAscii(unsigned char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '$';
    }
    static bool isIdentPartAscii(unsigned char c) {
        return isIdentStartAscii(c) || (c >= '0' && c <= '9');
    }

    std::optional<std::string> parseIdentifierKey() {
        std::string key;
        bool first = true;
        while (!eof()) {
            const unsigned char c = peek();
            if (c == '\\' && peek(1) == 'u') {
                p_ += 2;
                auto cp = parseUnicodeEscape();
                if (!cp) return std::nullopt;
                appendUtf8(key, *cp);
                first = false;
                continue;
            }
            if (c < 0x80) {
                if (first ? isIdentStartAscii(c) : isIdentPartAscii(c)) {
                    key += static_cast<char>(c);
                    ++p_;
                    first = false;
                    continue;
                }
                break;
            }
            // 非 ASCII UTF-8 字符（排除空白字符）
            if (whitespaceLenAt(p_) > 0) break;
            // 复制完整 UTF-8 多字节序列
            std::size_t len = 1;
            if ((c & 0xE0) == 0xC0) len = 2;
            else if ((c & 0xF0) == 0xE0) len = 3;
            else if ((c & 0xF8) == 0xF0) len = 4;
            if (p_ + len > s_.size()) return std::nullopt;
            key.append(s_.data() + p_, len);
            p_ += len;
            first = false;
        }
        if (key.empty()) return std::nullopt;
        return key;
    }

    bool matchKeyword(std::string_view kw) {
        if (s_.size() - p_ < kw.size() || s_.substr(p_, kw.size()) != kw) return false;
        const std::size_t after = p_ + kw.size();
        if (after < s_.size()) {
            const unsigned char c = static_cast<unsigned char>(s_[after]);
            if (isIdentPartAscii(c) || c >= 0x80) return false;
        }
        p_ = after;
        return true;
    }

    std::optional<json> parseNumber() {
        const std::size_t start = p_;
        bool negative = false;
        if (peek() == '+' || peek() == '-') {
            negative = (peek() == '-');
            ++p_;
        }
        if (matchKeyword("Infinity")) {
            return json(negative ? -std::numeric_limits<double>::infinity() : std::numeric_limits<double>::infinity());
        }
        if (matchKeyword("NaN")) {
            return json(std::numeric_limits<double>::quiet_NaN());
        }
        // 十六进制整数
        if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'X')) {
            p_ += 2;
            const std::size_t hexStart = p_;
            while (!eof() && isHex(peek())) ++p_;
            if (p_ == hexStart) return std::nullopt;
            const std::string hexStr(s_.substr(hexStart, p_ - hexStart));
            try {
                const uint64_t uv = std::stoull(hexStr, nullptr, 16);
                if (!negative) {
                    if (uv <= static_cast<uint64_t>((std::numeric_limits<int64_t>::max)()))
                        return json(static_cast<int64_t>(uv));
                    return json(uv);
                }
                if (uv == static_cast<uint64_t>((std::numeric_limits<int64_t>::max)()) + 1ull)
                    return json((std::numeric_limits<int64_t>::min)());
                if (uv <= static_cast<uint64_t>((std::numeric_limits<int64_t>::max)()))
                    return json(-static_cast<int64_t>(uv));
                return json(-static_cast<double>(uv));
            } catch (...) {
                double d = 0.0;
                for (char c : hexStr) d = d * 16.0 + hexVal(static_cast<unsigned char>(c));
                return json(negative ? -d : d);
            }
        }

        const std::size_t digitsStart = p_;
        bool hasIntDigits = false;
        bool hasFracDigits = false;
        bool isFloat = false;

        if (peek() == '0') {
            hasIntDigits = true;
            ++p_;
            // JSON5 不允许前导零整数（如 01），但允许 0.5 / 0e1 / 0.
            if (!eof() && peek() >= '0' && peek() <= '9') return std::nullopt;
        } else {
            while (!eof() && peek() >= '0' && peek() <= '9') { hasIntDigits = true; ++p_; }
        }
        if (!eof() && peek() == '.') {
            isFloat = true;
            ++p_;
            while (!eof() && peek() >= '0' && peek() <= '9') { hasFracDigits = true; ++p_; }
        }
        if (!hasIntDigits && !hasFracDigits) return std::nullopt;
        if (!eof() && (peek() == 'e' || peek() == 'E')) {
            isFloat = true;
            ++p_;
            if (!eof() && (peek() == '+' || peek() == '-')) ++p_;
            const std::size_t expStart = p_;
            while (!eof() && peek() >= '0' && peek() <= '9') ++p_;
            if (p_ == expStart) return std::nullopt;
        }

        std::string numStr(s_.substr(digitsStart, p_ - digitsStart));
        if (!isFloat) {
            try {
                if (negative) {
                    const std::string signedStr = "-" + numStr;
                    return json(std::stoll(signedStr, nullptr, 10));
                }
                const uint64_t uv = std::stoull(numStr, nullptr, 10);
                if (uv <= static_cast<uint64_t>((std::numeric_limits<int64_t>::max)()))
                    return json(static_cast<int64_t>(uv));
                return json(uv);
            } catch (...) {
                // 溢出 64 位整数则回落到 double
            }
        }
        std::string fullStr = (negative ? "-" : "") + numStr;
        if (fullStr[0] == '.') fullStr = "0" + fullStr;
        else if (fullStr.size() >= 2 && fullStr[0] == '-' && fullStr[1] == '.') fullStr.insert(1, "0");
        char* endPtr = nullptr;
        const double dv = std::strtod(fullStr.c_str(), &endPtr);
        if (!endPtr || static_cast<std::size_t>(endPtr - fullStr.c_str()) != fullStr.size()) {
            (void)start;
            return std::nullopt;
        }
        return json(dv);
    }

    std::optional<json> parseObject(int depth) {
        if (depth >= kMaxDepth) return std::nullopt;
        ++p_; // '{'
        json obj = json::object();
        if (!skipWhitespaceAndComments()) return std::nullopt;
        if (!eof() && peek() == '}') { ++p_; return obj; }
        while (!eof()) {
            std::optional<std::string> key;
            if (peek() == '"' || peek() == '\'') key = parseString();
            else key = parseIdentifierKey();
            if (!key) return std::nullopt;
            if (!skipWhitespaceAndComments()) return std::nullopt;
            if (eof() || peek() != ':') return std::nullopt;
            ++p_;
            if (!skipWhitespaceAndComments()) return std::nullopt;
            auto val = parseValue(depth + 1);
            if (!val) return std::nullopt;
            obj[*key] = std::move(*val);
            if (!skipWhitespaceAndComments()) return std::nullopt;
            if (eof()) return std::nullopt;
            if (peek() == ',') {
                ++p_;
                if (!skipWhitespaceAndComments()) return std::nullopt;
                if (!eof() && peek() == '}') { ++p_; return obj; } // 尾逗号
                continue;
            }
            if (peek() == '}') { ++p_; return obj; }
            return std::nullopt;
        }
        return std::nullopt;
    }

    std::optional<json> parseArray(int depth) {
        if (depth >= kMaxDepth) return std::nullopt;
        ++p_; // '['
        json arr = json::array();
        if (!skipWhitespaceAndComments()) return std::nullopt;
        if (!eof() && peek() == ']') { ++p_; return arr; }
        while (!eof()) {
            auto val = parseValue(depth + 1);
            if (!val) return std::nullopt;
            arr.push_back(std::move(*val));
            if (!skipWhitespaceAndComments()) return std::nullopt;
            if (eof()) return std::nullopt;
            if (peek() == ',') {
                ++p_;
                if (!skipWhitespaceAndComments()) return std::nullopt;
                if (!eof() && peek() == ']') { ++p_; return arr; } // 尾逗号
                continue;
            }
            if (peek() == ']') { ++p_; return arr; }
            return std::nullopt;
        }
        return std::nullopt;
    }

    std::optional<json> parseValue(int depth) {
        if (eof()) return std::nullopt;
        const unsigned char c = peek();
        if (c == '{') return parseObject(depth);
        if (c == '[') return parseArray(depth);
        if (c == '"' || c == '\'') {
            auto str = parseString();
            if (!str) return std::nullopt;
            return json(std::move(*str));
        }
        if (c == 't' && matchKeyword("true")) return json(true);
        if (c == 'f' && matchKeyword("false")) return json(false);
        if (c == 'n' && matchKeyword("null")) return json(nullptr);
        if (c == '+' || c == '-' || c == '.' || (c >= '0' && c <= '9') || c == 'I' || c == 'N')
            return parseNumber();
        return std::nullopt;
    }

    std::string_view s_;
    std::size_t p_ = 0;
};

}  // namespace detail

/// 结果会原样写进响应、数据库与发给官方的请求，不接受无效的 UTF-8。
inline bool validUtf8(std::string_view s) {
    for (std::size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        const std::size_t len = c < 0x80 ? 1 : c >= 0xC2 && c <= 0xDF ? 2 : c >= 0xE0 && c <= 0xEF ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 0;
        if (len == 0 || i + len > s.size()) return false;
        for (std::size_t k = 1; k < len; ++k)
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
        if (len > 2) {
            const auto second = static_cast<unsigned char>(s[i + 1]);
            if ((c == 0xE0 && second < 0xA0) || (c == 0xED && second > 0x9F) || (c == 0xF0 && second < 0x90) || (c == 0xF4 && second > 0x8F)) return false;
        }
        i += len;
    }
    return true;
}

inline std::optional<json> parse(std::string_view input) {
    if (!validUtf8(input)) return std::nullopt;
    return detail::Parser(input).parse();
}

inline json parseOrDiscard(std::string_view input) {
    if (auto v = parse(input)) return *v;
    return json(json::value_t::discarded);
}

}  // namespace catofficial::app::json5
