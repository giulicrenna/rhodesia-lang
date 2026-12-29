/**
 * @file OsModule.hpp
 * @brief os.args / env / exit. Included from Builtins.hpp.
 */
#ifndef RHODESIA_OS_MODULE_HPP
#define RHODESIA_OS_MODULE_HPP

/** Command line arguments after the script, set by main(). */
inline std::vector<std::string>& scriptArgs() {
    static std::vector<std::string> args;
    return args;
}

inline void registerOsModule(
    std::unordered_map<std::string,
        std::unordered_map<std::string, BuiltinFunc>>& modules_)
{
    auto& os = modules_["os"];

    os["args"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (!args.empty()) throw ArgumentError::wrongCount("os.args", 0, args.size(), loc);
        auto list = std::make_shared<RhoArray>();
        for (const auto& arg : scriptArgs()) list->push(arg);
        return list;
    };

    // os.env(name [, fallback]) -> str; unset gives fallback, or null without one
    os["env"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() < 1 || args.size() > 2)
            throw ArgumentError("os.env", "expected a name and an optional fallback", loc);
        const auto* name = rhoGetIf<std::string>(&args[0]);
        if (!name) throw ArgumentError("os.env", "name must be a string", loc);
        if (const char* value = std::getenv(name->c_str())) return std::string(value);
        if (args.size() == 2) return args[1];
        return std::make_shared<RhoNull>();
    };

    // os.exit([code]) ends the process, running tasks included
    os["exit"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() > 1) throw ArgumentError::wrongCount("os.exit", 1, args.size(), loc);
        const int code = args.empty() ? 0 : static_cast<int>(toInt(args[0]));
        // std::exit would destroy globals that other threads may still be using
        FileHandleManager::instance().closeAll();
        std::cout.flush();
        std::fflush(nullptr);
        std::_Exit(code);
    };
}

#endif // RHODESIA_OS_MODULE_HPP
