/**
 * @file JsonModule.hpp
 * @brief Built-in `json` module: parse, stringify and type_of.
 *
 * Designed to be #included inside namespace Rhodesia{} in Builtins.hpp.
 *
 * object <-> map, array <-> arr, integer <-> int, number <-> float64,
 * true/false <-> bool, null <-> null.
 */

#ifndef RHODESIA_JSON_MODULE_HPP
#define RHODESIA_JSON_MODULE_HPP

constexpr int JSON_MAX_DEPTH = 200;

class JsonParser {
public:
    explicit JsonParser(const std::string& text) : text_(text) {}

    RhoValue parseDocument() {
        RhoValue value = parseValue(0);
        skipSpaces();
        if (pos_ != text_.size()) fail("unexpected characters after the value");
        return value;
    }

private:
    const std::string& text_;
    size_t pos_ = 0;

    [[noreturn]] void fail(const std::string& reason) const {
        throw std::runtime_error(reason + " at position " + std::to_string(pos_));
    }

    char peek() const { return pos_ < text_.size() ? text_[pos_] : '\0'; }

    void skipSpaces() {
        while (peek() == ' ' || peek() == '\t' || peek() == '\n' || peek() == '\r') ++pos_;
    }

    bool consume(char expected) {
        skipSpaces();
        if (peek() != expected) return false;
        ++pos_;
        return true;
    }

    void expect(char expected) {
        if (!consume(expected)) fail(std::string("expected '") + expected + "'");
    }

    bool consumeWord(const char* word) {
        size_t length = std::strlen(word);
        if (text_.compare(pos_, length, word) != 0) return false;
        pos_ += length;
        return true;
    }

    RhoValue parseValue(int depth) {
        if (depth > JSON_MAX_DEPTH) fail("document nested too deeply");
        skipSpaces();
        char c = peek();
        if (c == '{') return parseObject(depth);
        if (c == '[') return parseList(depth);
        if (c == '"') return parseString();
        if (c == '-' || (c >= '0' && c <= '9')) return parseNumber();
        if (consumeWord("true")) return true;
        if (consumeWord("false")) return false;
        if (consumeWord("null")) return std::make_shared<RhoNull>();
        fail("invalid value");
    }

    RhoValue parseObject(int depth) {
        expect('{');
        auto object = std::make_shared<RhoMap>();
        if (consume('}')) return object;
        do {
            skipSpaces();
            if (peek() != '"') fail("expected a string key");
            std::string key = parseString();
            expect(':');
            object->set(key, parseValue(depth + 1));
        } while (consume(','));
        expect('}');
        return object;
    }

    RhoValue parseList(int depth) {
        expect('[');
        auto list = std::make_shared<RhoArray>();
        if (consume(']')) return list;
        do {
            list->push(parseValue(depth + 1));
        } while (consume(','));
        expect(']');
        return list;
    }

    unsigned parseHex4() {
        unsigned code = 0;
        for (int i = 0; i < 4; ++i, ++pos_) {
            char c = peek();
            code <<= 4;
            if (c >= '0' && c <= '9') code |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') code |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') code |= static_cast<unsigned>(c - 'A' + 10);
            else fail("invalid \\u escape");
        }
        return code;
    }

    static void appendUtf8(std::string& out, unsigned code) {
        if (code < 0x80) {
            out += static_cast<char>(code);
        } else if (code < 0x800) {
            out += static_cast<char>(0xC0 | (code >> 6));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else if (code < 0x10000) {
            out += static_cast<char>(0xE0 | (code >> 12));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (code >> 18));
            out += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        }
    }

    unsigned parseUnicodeEscape() {
        unsigned code = parseHex4();
        if (code >= 0xDC00 && code <= 0xDFFF) fail("unpaired surrogate");
        if (code < 0xD800 || code > 0xDBFF) return code;
        if (!consumeWord("\\u")) fail("unpaired surrogate");
        unsigned low = parseHex4();
        if (low < 0xDC00 || low > 0xDFFF) fail("unpaired surrogate");
        return 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
    }

    std::string parseString() {
        ++pos_;
        std::string out;
        while (true) {
            if (pos_ >= text_.size()) fail("unterminated string");
            char c = text_[pos_++];
            if (c == '"') return out;
            if (static_cast<unsigned char>(c) < 0x20) fail("control character in string");
            if (c != '\\') {
                out += c;
                continue;
            }
            char escape = peek();
            ++pos_;
            switch (escape) {
                case '"':  out += '"';  break;
                case '\\': out += '\\'; break;
                case '/':  out += '/';  break;
                case 'b':  out += '\b'; break;
                case 'f':  out += '\f'; break;
                case 'n':  out += '\n'; break;
                case 'r':  out += '\r'; break;
                case 't':  out += '\t'; break;
                case 'u':  appendUtf8(out, parseUnicodeEscape()); break;
                default:   fail("invalid escape");
            }
        }
    }

    void parseDigits() {
        if (peek() < '0' || peek() > '9') fail("invalid number");
        while (peek() >= '0' && peek() <= '9') ++pos_;
    }

    RhoValue parseNumber() {
        size_t start = pos_;
        bool integral = true;
        if (peek() == '-') ++pos_;
        if (peek() == '0') ++pos_;
        else parseDigits();
        if (peek() == '.') {
            integral = false;
            ++pos_;
            parseDigits();
        }
        if (peek() == 'e' || peek() == 'E') {
            integral = false;
            ++pos_;
            if (peek() == '+' || peek() == '-') ++pos_;
            parseDigits();
        }
        const std::string token = text_.substr(start, pos_ - start);
        if (integral) {
            errno = 0;
            long long parsed = std::strtoll(token.c_str(), nullptr, 10);
            if (errno != ERANGE) return static_cast<int64_t>(parsed);
        }
        double parsed = std::strtod(token.c_str(), nullptr);
        if (!std::isfinite(parsed)) fail("number out of range");
        return parsed;
    }
};

inline void writeJsonString(std::string& out, const std::string& text) {
    out += '"';
    for (char c : text) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char escaped[8];
                    std::snprintf(escaped, sizeof(escaped), "\\u%04x", c);
                    out += escaped;
                } else {
                    out += c;
                }
        }
    }
    out += '"';
}

/** @brief Shortest representation that round-trips and still reads back as float64. */
inline void writeJsonNumber(std::string& out, double number) {
    if (!std::isfinite(number))
        throw std::runtime_error("NaN and infinity cannot be represented");
    char buffer[32];
    for (int precision = 15; precision <= 17; ++precision) {
        std::snprintf(buffer, sizeof(buffer), "%.*g", precision, number);
        if (std::strtod(buffer, nullptr) == number) break;
    }
    out += buffer;
    if (std::strpbrk(buffer, ".e") == nullptr) out += ".0";
}

inline void writeJson(std::string& out, const RhoValue& value, int depth);

template <class Items>
inline void writeJsonList(std::string& out, const Items& items, int depth) {
    out += '[';
    bool first = true;
    for (const auto& item : items) {
        if (!first) out += ',';
        first = false;
        writeJson(out, item, depth + 1);
    }
    out += ']';
}

inline void writeJsonObject(std::string& out,
                            const std::map<std::string, const RhoValue*>& fields, int depth) {
    out += '{';
    bool first = true;
    for (const auto& [key, value] : fields) {
        if (!first) out += ',';
        first = false;
        writeJsonString(out, key);
        out += ':';
        writeJson(out, *value, depth + 1);
    }
    out += '}';
}

inline void writeJson(std::string& out, const RhoValue& value, int depth) {
    if (depth > JSON_MAX_DEPTH)
        throw std::runtime_error("value nested too deeply or cyclic");

    if (const auto* map = std::get_if<std::shared_ptr<RhoMap>>(&value)) {
        std::map<std::string, const RhoValue*> fields;
        for (auto it = (*map)->begin(); it != (*map)->end(); ++it) fields[it->first] = &it->second;
        writeJsonObject(out, fields, depth);
    } else if (const auto* record = std::get_if<std::shared_ptr<RhoRecord>>(&value)) {
        std::map<std::string, const RhoValue*> fields;
        for (const auto& [name, field] : (*record)->fields()) fields[name] = &field;
        writeJsonObject(out, fields, depth);
    } else if (const auto* array = std::get_if<std::shared_ptr<RhoArray>>(&value)) {
        writeJsonList(out, **array, depth);
    } else if (const auto* tuple = std::get_if<std::shared_ptr<RhoTuple>>(&value)) {
        writeJsonList(out, **tuple, depth);
    } else if (const auto* set = std::get_if<std::shared_ptr<RhoSet>>(&value)) {
        writeJsonList(out, **set, depth);
    } else if (const auto* vector = rhoGetIf<Eigen::VectorXd>(&value)) {
        out += '[';
        for (Eigen::Index i = 0; i < vector->size(); ++i) {
            if (i > 0) out += ',';
            writeJsonNumber(out, (*vector)[i]);
        }
        out += ']';
    } else if (const auto* matrix = rhoGetIf<Eigen::MatrixXd>(&value)) {
        out += '[';
        for (Eigen::Index r = 0; r < matrix->rows(); ++r) {
            if (r > 0) out += ',';
            out += '[';
            for (Eigen::Index c = 0; c < matrix->cols(); ++c) {
                if (c > 0) out += ',';
                writeJsonNumber(out, (*matrix)(r, c));
            }
            out += ']';
        }
        out += ']';
    } else if (const auto* text = rhoGetIf<std::string>(&value)) {
        writeJsonString(out, *text);
    } else if (const auto* flag = std::get_if<bool>(&value)) {
        out += *flag ? "true" : "false";
    } else if (const auto* number = std::get_if<double>(&value)) {
        writeJsonNumber(out, *number);
    } else if (std::holds_alternative<std::shared_ptr<RhoNull>>(value)) {
        out += "null";
    } else if (const auto* enumeration = std::get_if<std::shared_ptr<RhoEnum>>(&value)) {
        writeJsonString(out, (*enumeration)->value());
    } else if (const auto* big = std::get_if<uint64_t>(&value)) {
        out += std::to_string(*big);
    } else if (std::holds_alternative<std::shared_ptr<RhoFunction>>(value) ||
               std::holds_alternative<std::shared_ptr<RhoComplex>>(value) ||
               std::holds_alternative<std::shared_ptr<RangeGenerator>>(value)) {
        throw std::runtime_error("cannot serialize a value of type "
                                 + typeToString(getValueType(value)));
    } else {
        out += std::to_string(toInt(value));
    }
}

inline std::string jsonTypeName(const RhoValue& value) {
    if (std::holds_alternative<std::shared_ptr<RhoMap>>(value) ||
        std::holds_alternative<std::shared_ptr<RhoRecord>>(value))
        return "object";
    if (std::holds_alternative<std::shared_ptr<RhoArray>>(value) ||
        std::holds_alternative<std::shared_ptr<RhoTuple>>(value) ||
        std::holds_alternative<std::shared_ptr<RhoSet>>(value) ||
        rhoHolds<Eigen::VectorXd>(value) || rhoHolds<Eigen::MatrixXd>(value))
        return "array";
    if (rhoHolds<std::string>(value)) return "string";
    if (std::holds_alternative<bool>(value)) return "bool";
    if (std::holds_alternative<double>(value)) return "float";
    if (std::holds_alternative<std::shared_ptr<RhoNull>>(value)) return "null";
    if (std::holds_alternative<std::shared_ptr<RhoFunction>>(value)) return "function";
    return "int";
}

/** json.parse / stringify / type_of. */
inline void registerJsonModule(
    std::unordered_map<std::string,
        std::unordered_map<std::string, BuiltinFunc>>& modules_)
{
    auto& json = modules_["json"];

    json["parse"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != 1) throw ArgumentError::wrongCount("json.parse", 1, args.size(), loc);
        const auto* text = rhoGetIf<std::string>(&args[0]);
        if (!text) throw TypeError("json.parse: argument must be a string", loc);
        try {
            return JsonParser(*text).parseDocument();
        } catch (const std::exception& e) {
            throw RuntimeError(std::string("json.parse: ") + e.what(), loc);
        }
    };

    json["stringify"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != 1)
            throw ArgumentError::wrongCount("json.stringify", 1, args.size(), loc);
        try {
            std::string out;
            writeJson(out, args[0], 0);
            return out;
        } catch (const std::exception& e) {
            throw RuntimeError(std::string("json.stringify: ") + e.what(), loc);
        }
    };

    json["type_of"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != 1)
            throw ArgumentError::wrongCount("json.type_of", 1, args.size(), loc);
        return jsonTypeName(args[0]);
    };
}

#endif // RHODESIA_JSON_MODULE_HPP
