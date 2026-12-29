/**
 * @file RegexModule.hpp
 * @brief regex.test / find / find_all / replace / split (ECMAScript syntax).
 *        Included from Builtins.hpp.
 */
#ifndef RHODESIA_REGEX_MODULE_HPP
#define RHODESIA_REGEX_MODULE_HPP

namespace regexes {

// ponytail: std::regex recurses while matching, so very long inputs can exhaust
// the stack; swap in RE2 or PCRE2 if that limit is ever hit.
constexpr size_t MAX_TEXT_LENGTH = 10000;

/** [whole match, group 1, ...]; groups that did not take part are "". */
inline std::shared_ptr<RhoArray> groups(const std::smatch& match) {
    auto arr = std::make_shared<RhoArray>();
    for (size_t i = 0; i < match.size(); ++i) arr->push(match[i].str());
    return arr;
}

/** Checks the string arguments, compiles the pattern and runs body(text, pattern). */
template <class Body>
BuiltinFunc make(const std::string& name, size_t arity, Body body) {
    return [name, arity, body](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != arity) throw ArgumentError::wrongCount(name, arity, args.size(), loc);
        for (const auto& arg : args)
            if (!rhoHolds<std::string>(arg)) throw ArgumentError(name, "arguments must be strings", loc);
        const std::string& text = rhoGet<std::string>(args[0]);
        if (text.size() > MAX_TEXT_LENGTH)
            throw ArgumentError(name, "text is longer than " + std::to_string(MAX_TEXT_LENGTH) + " characters", loc);
        try {
            const std::regex pattern(rhoGet<std::string>(args[1]));
            return body(text, pattern, args);
        } catch (const std::regex_error& error) {
            throw RuntimeError(name + ": " + error.what(), loc);
        }
    };
}

}  // namespace regexes

inline void registerRegexModule(
    std::unordered_map<std::string,
        std::unordered_map<std::string, BuiltinFunc>>& modules_)
{
    using Args = std::vector<RhoValue>;
    auto& regex = modules_["regex"];

    regex["test"] = regexes::make("regex.test", 2,
        [](const std::string& text, const std::regex& pattern, const Args&) -> RhoValue {
            return std::regex_search(text, pattern);
        });

    regex["find"] = regexes::make("regex.find", 2,
        [](const std::string& text, const std::regex& pattern, const Args&) -> RhoValue {
            std::smatch match;
            if (!std::regex_search(text, match, pattern)) return std::make_shared<RhoNull>();
            return regexes::groups(match);
        });

    regex["find_all"] = regexes::make("regex.find_all", 2,
        [](const std::string& text, const std::regex& pattern, const Args&) -> RhoValue {
            auto found = std::make_shared<RhoArray>();
            for (std::sregex_iterator it(text.begin(), text.end(), pattern), end; it != end; ++it)
                found->push(regexes::groups(*it));
            return found;
        });

    // regex.replace(s, pattern, replacement); $1 refers to group 1
    regex["replace"] = regexes::make("regex.replace", 3,
        [](const std::string& text, const std::regex& pattern, const Args& args) -> RhoValue {
            return std::regex_replace(text, pattern, rhoGet<std::string>(args[2]));
        });

    regex["split"] = regexes::make("regex.split", 2,
        [](const std::string& text, const std::regex& pattern, const Args&) -> RhoValue {
            auto parts = std::make_shared<RhoArray>();
            for (std::sregex_token_iterator it(text.begin(), text.end(), pattern, -1), end; it != end; ++it)
                parts->push(it->str());
            return parts;
        });
}

#endif // RHODESIA_REGEX_MODULE_HPP
