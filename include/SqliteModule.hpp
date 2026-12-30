/**
 * @file SqliteModule.hpp
 * @brief The `sqlite` module. The engine lives in a shared library next to the
 *        executable, opened by `include sqlite`. Included from Builtins.hpp.
 *
 * `transaction` calls back into Rhodesia: the script may close the connection
 * meanwhile, so it is looked up again by handle afterwards.
 */
#ifndef RHODESIA_SQLITE_MODULE_HPP
#define RHODESIA_SQLITE_MODULE_HPP

namespace sqlite {

#ifdef _WIN32
constexpr const char* LIBRARY_NAME = "rhodesia_sqlite.dll";
#elif defined(__APPLE__)
constexpr const char* LIBRARY_NAME = "librhodesia_sqlite.dylib";
#else
constexpr const char* LIBRARY_NAME = "librhodesia_sqlite.so";
#endif

constexpr int BUSY_TIMEOUT_MS = 5000;
/** Largest magnitude a float64 holds without losing integer precision. */
constexpr double MAX_EXACT_INTEGER = 9007199254740992.0;

#define RHODESIA_SQLITE_SYMBOLS(X) \
    X(bind_double) X(bind_int64) X(bind_null) X(bind_parameter_count) X(bind_text) \
    X(busy_timeout) X(changes64) X(close_v2) X(column_blob) X(column_bytes) \
    X(column_count) X(column_double) X(column_int64) X(column_name) X(column_text) \
    X(column_type) X(errmsg) X(exec) X(finalize) X(last_insert_rowid) X(open_v2) \
    X(prepare_v2) X(reset) X(step) X(total_changes64)

struct Api {
#define RHODESIA_SQLITE_POINTER(name) decltype(&::sqlite3_##name) name = nullptr;
    RHODESIA_SQLITE_SYMBOLS(RHODESIA_SQLITE_POINTER)
#undef RHODESIA_SQLITE_POINTER
    bool loaded = false;
};

inline Api& api() {
    static Api instance;
    return instance;
}

inline std::filesystem::path executableDirectory() {
#ifdef _WIN32
    std::wstring path(MAX_PATH, L'\0');
    DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    while (length == path.size()) {
        path.resize(path.size() * 2);
        length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    }
    path.resize(length);
    return std::filesystem::path(path).parent_path();
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string path(size, '\0');
    _NSGetExecutablePath(path.data(), &size);
    return std::filesystem::canonical(path.c_str()).parent_path();
#else
    return std::filesystem::read_symlink("/proc/self/exe").parent_path();
#endif
}

/** Opens the library by absolute path, so a same-named one elsewhere is never picked up. */
inline void load(SourceLocation loc) {
    if (api().loaded) return;
    const std::filesystem::path file = executableDirectory() / LIBRARY_NAME;
#ifdef _WIN32
    const HMODULE library = LoadLibraryW(file.c_str());
    const auto symbol = [library](const char* name) {
        return reinterpret_cast<void*>(GetProcAddress(library, name));
    };
#else
    void* const library = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
    const auto symbol = [library](const char* name) { return dlsym(library, name); };
#endif
    if (!library) throw RuntimeError("include sqlite: cannot load " + file.string(), loc);
#define RHODESIA_SQLITE_RESOLVE(name) \
    api().name = reinterpret_cast<decltype(api().name)>(symbol("sqlite3_" #name)); \
    if (!api().name) throw RuntimeError("include sqlite: sqlite3_" #name " is missing in " + file.string(), loc);
    RHODESIA_SQLITE_SYMBOLS(RHODESIA_SQLITE_RESOLVE)
#undef RHODESIA_SQLITE_RESOLVE
    api().loaded = true;
}

#undef RHODESIA_SQLITE_SYMBOLS

/** `include sqlite` brings in the whole module; there is no selective form. */
inline void include(const std::vector<ImportSpec>& symbols, SourceLocation loc) {
    if (!symbols.empty())
        throw RuntimeError("include sqlite takes no symbol list; call sqlite.<function>", loc);
    load(loc);
}

struct ConnectionCloser {
    void operator()(::sqlite3* db) const { api().close_v2(db); }
};
struct StatementFinalizer {
    void operator()(::sqlite3_stmt* statement) const { api().finalize(statement); }
};
using Connection = std::unique_ptr<::sqlite3, ConnectionCloser>;
using Statement = std::unique_ptr<::sqlite3_stmt, StatementFinalizer>;

inline std::map<int64_t, Connection>& connections() {
    static std::map<int64_t, Connection> open;
    return open;
}

inline bool close(int64_t handle) { return connections().erase(handle) > 0; }

[[noreturn]] inline void fail(::sqlite3* db, const std::string& name, SourceLocation loc) {
    throw RuntimeError(name + ": " + api().errmsg(db), loc);
}

inline ::sqlite3* database(const RhoValue& value, const std::string& name, SourceLocation loc) {
    const auto* handle = std::get_if<int64_t>(&value);
    if (!handle) throw ArgumentError(name, "first argument must be a database handle", loc);
    const auto found = connections().find(*handle);
    if (found == connections().end()) throw RuntimeError(name + ": invalid database handle", loc);
    return found->second.get();
}

inline const std::string& text(const RhoValue& value, const std::string& name,
                               const char* what, SourceLocation loc) {
    const auto* string = rhoGetIf<std::string>(&value);
    if (!string) throw ArgumentError(name, std::string(what) + " must be a string", loc);
    // SQLite would stop reading at the first NUL
    if (string->find('\0') != std::string::npos)
        throw ArgumentError(name, std::string(what) + " must not contain NUL characters", loc);
    return *string;
}

/** The values for the `?` marks: a tuple, an arr or a vec. */
inline std::vector<RhoValue> parameters(const RhoValue& value, const std::string& name,
                                        SourceLocation loc) {
    if (const auto* tuple = std::get_if<std::shared_ptr<RhoTuple>>(&value))
        return {(*tuple)->begin(), (*tuple)->end()};
    if (const auto* array = std::get_if<std::shared_ptr<RhoArray>>(&value))
        return {(*array)->begin(), (*array)->end()};
    if (const auto* numbers = rhoGetIf<Eigen::VectorXd>(&value)) {
        std::vector<RhoValue> values;
        for (const double number : *numbers) {
            // [18] is stored as float64, but 18 is what the script wrote
            if (std::trunc(number) == number && std::abs(number) <= MAX_EXACT_INTEGER)
                values.emplace_back(static_cast<int64_t>(number));
            else
                values.emplace_back(number);
        }
        return values;
    }
    throw ArgumentError(name, "parameters must be a tuple, an arr or a vec", loc);
}

inline void bind(::sqlite3* db, ::sqlite3_stmt* statement, int index, const RhoValue& value,
                 const std::string& name, SourceLocation loc) {
    int status = SQLITE_OK;
    if (std::holds_alternative<std::shared_ptr<RhoNull>>(value)) {
        status = api().bind_null(statement, index);
    } else if (const auto* number = std::get_if<double>(&value)) {
        // SQLite stores NaN as NULL
        if (std::isnan(*number)) throw ArgumentError(name, "cannot store NaN", loc);
        status = api().bind_double(statement, index, *number);
    } else if (const auto* string = rhoGetIf<std::string>(&value)) {
        if (string->size() > static_cast<size_t>(std::numeric_limits<int>::max()))
            throw ArgumentError(name, "string is too large", loc);
        status = api().bind_text(statement, index, string->data(),
                                 static_cast<int>(string->size()), SQLITE_TRANSIENT);
    } else if (const auto* big = std::get_if<uint64_t>(&value);
               big && *big > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
        throw ArgumentError(name, "integer does not fit in 64 signed bits", loc);
    } else if (isScalar(value)) {
        const auto* flag = std::get_if<bool>(&value);
        status = api().bind_int64(statement, index, flag ? int64_t(*flag) : toInt(value));
    } else {
        throw ArgumentError(name, "cannot store a value of type "
                                  + typeToString(getValueType(value)), loc);
    }
    if (status != SQLITE_OK) fail(db, name, loc);
}

/** Compiles sql, which must hold exactly one statement. */
inline Statement compile(::sqlite3* db, const std::string& sql,
                         const std::string& name, SourceLocation loc) {
    ::sqlite3_stmt* raw = nullptr;
    const char* tail = nullptr;
    if (api().prepare_v2(db, sql.c_str(), -1, &raw, &tail) != SQLITE_OK) fail(db, name, loc);
    Statement statement(raw);
    if (!statement) throw ArgumentError(name, "sql has no statement", loc);

    // Trailing comments and semicolons compile to nothing, a second statement does not
    ::sqlite3_stmt* extra = nullptr;
    const int status = api().prepare_v2(db, tail, -1, &extra, nullptr);
    const Statement second(extra);
    if (status != SQLITE_OK || second) throw ArgumentError(name, "only one statement per call", loc);
    return statement;
}

inline void bindAll(::sqlite3* db, ::sqlite3_stmt* statement, const std::vector<RhoValue>& values,
                    const std::string& name, SourceLocation loc) {
    const int expected = api().bind_parameter_count(statement);
    if (static_cast<size_t>(expected) != values.size())
        throw ArgumentError(name, "sql takes " + std::to_string(expected) + " parameter(s), got "
                                  + std::to_string(values.size()), loc);
    for (int i = 0; i < expected; ++i)
        bind(db, statement, i + 1, values[static_cast<size_t>(i)], name, loc);
}

/** Compiles the statement in args[1] and binds args[2] to it. */
inline Statement prepare(::sqlite3* db, const std::vector<RhoValue>& args,
                         const std::string& name, SourceLocation loc) {
    Statement statement = compile(db, text(args[1], name, "sql", loc), name, loc);
    bindAll(db, statement.get(),
            args.size() > 2 ? parameters(args[2], name, loc) : std::vector<RhoValue>{},
            name, loc);
    return statement;
}

inline RhoValue column(::sqlite3_stmt* statement, int index) {
    const auto bytes = [&](const void* data) {
        if (!data) return std::string();
        return std::string(static_cast<const char*>(data),
                           static_cast<size_t>(api().column_bytes(statement, index)));
    };
    switch (api().column_type(statement, index)) {
        case SQLITE_INTEGER: return static_cast<int64_t>(api().column_int64(statement, index));
        case SQLITE_FLOAT:   return api().column_double(statement, index);
        case SQLITE_NULL:    return std::make_shared<RhoNull>();
        case SQLITE_BLOB:    return bytes(api().column_blob(statement, index));
        default:             return bytes(api().column_text(statement, index));
    }
}

inline std::vector<std::string> columnNames(::sqlite3_stmt* statement, const std::string& name,
                                            SourceLocation loc) {
    std::vector<std::string> names;
    std::unordered_set<std::string> seen;
    for (int i = 0; i < api().column_count(statement); ++i) {
        names.emplace_back(api().column_name(statement, i));
        if (!seen.insert(names.back()).second)
            throw ArgumentError(name, "two columns are named '" + names.back() + "'; rename one with AS", loc);
    }
    return names;
}

/** Advances to the next row; false once the statement is done. */
inline bool step(::sqlite3* db, ::sqlite3_stmt* statement, const std::string& name,
                 SourceLocation loc) {
    const int status = api().step(statement);
    if (status != SQLITE_ROW && status != SQLITE_DONE) fail(db, name, loc);
    return status == SQLITE_ROW;
}

/** The current row as a map from column name to value. */
inline std::shared_ptr<RhoMap> row(::sqlite3_stmt* statement, const std::vector<std::string>& names) {
    auto result = std::make_shared<RhoMap>();
    for (size_t i = 0; i < names.size(); ++i)
        result->set(names[i], column(statement, static_cast<int>(i)));
    return result;
}

/** Runs a statement to the end; returns the rows it inserted, updated or deleted. */
inline int64_t run(::sqlite3* db, ::sqlite3_stmt* statement, const std::string& name,
                   SourceLocation loc) {
    const auto before = api().total_changes64(db);
    while (step(db, statement, name, loc)) {}
    // changes64 keeps the previous count after a statement that writes nothing
    if (api().total_changes64(db) == before) return 0;
    return static_cast<int64_t>(api().changes64(db));
}

inline void control(::sqlite3* db, const char* sql, const std::string& name, SourceLocation loc) {
    if (api().exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK) fail(db, name, loc);
}

/**
 * Undoes everything done since construction unless commit() succeeds. A
 * savepoint rather than BEGIN, so that it nests.
 */
class Savepoint {
public:
    Savepoint(int64_t handle, const std::string& name, SourceLocation loc) : handle_(handle) {
        control(database(RhoValue{handle_}, name, loc), "SAVEPOINT rhodesia", name, loc);
    }
    ~Savepoint() {
        const auto found = connections().find(handle_);
        if (committed_ || found == connections().end()) return;
        // Fails harmlessly if SQLite already rolled the transaction back
        api().exec(found->second.get(), "ROLLBACK TO rhodesia; RELEASE rhodesia",
                   nullptr, nullptr, nullptr);
    }
    Savepoint(const Savepoint&) = delete;
    Savepoint& operator=(const Savepoint&) = delete;

    void commit(const std::string& name, SourceLocation loc) {
        control(database(RhoValue{handle_}, name, loc), "RELEASE rhodesia", name, loc);
        committed_ = true;
    }

private:
    int64_t handle_;
    bool committed_ = false;
};

inline std::string quoted(const std::string& identifier) {
    std::string result = "\"";
    for (const char c : identifier) {
        if (c == '"') result += '"';
        result += c;
    }
    return result + '"';
}

/** INSERT for one row given as a record ({name: "Ana"}) or a map. */
inline int64_t insert(::sqlite3* db, const std::string& table, const RhoValue& data,
                      const std::string& name, SourceLocation loc) {
    std::string columns, marks;
    std::vector<RhoValue> values;
    const auto add = [&](const std::string& column, const RhoValue& value) {
        const char* separator = values.empty() ? "" : ", ";
        columns += separator + quoted(column);
        marks += separator + std::string("?");
        values.push_back(value);
    };
    if (const auto* record = std::get_if<std::shared_ptr<RhoRecord>>(&data)) {
        for (const auto& [column, value] : (*record)->fields()) add(column, value);
    } else if (const auto* map = std::get_if<std::shared_ptr<RhoMap>>(&data)) {
        for (const auto& [column, value] : **map) add(column, value);
    } else {
        throw ArgumentError(name, "values must be a record or a map", loc);
    }
    if (values.empty()) throw ArgumentError(name, "values must not be empty", loc);

    const Statement statement = compile(
        db, "INSERT INTO " + quoted(table) + " (" + columns + ") VALUES (" + marks + ")", name, loc);
    bindAll(db, statement.get(), values, name, loc);
    run(db, statement.get(), name, loc);
    return static_cast<int64_t>(api().last_insert_rowid(db));
}

/** One parameter set per row, all or nothing; returns the rows changed. */
inline int64_t execMany(const RhoValue& handle, const std::string& sql, const RhoValue& data,
                        const std::string& name, SourceLocation loc) {
    std::vector<RhoValue> sets;
    if (const auto* tuple = std::get_if<std::shared_ptr<RhoTuple>>(&data))
        sets.assign((*tuple)->begin(), (*tuple)->end());
    else if (const auto* array = std::get_if<std::shared_ptr<RhoArray>>(&data))
        sets.assign((*array)->begin(), (*array)->end());
    else
        throw ArgumentError(name, "rows must be an arr or a tuple", loc);

    ::sqlite3* db = database(handle, name, loc);
    Savepoint savepoint(*std::get_if<int64_t>(&handle), name, loc);
    const Statement statement = compile(db, sql, name, loc);
    int64_t changed = 0;
    for (const RhoValue& set : sets) {
        api().reset(statement.get());
        bindAll(db, statement.get(), parameters(set, name, loc), name, loc);
        changed += run(db, statement.get(), name, loc);
    }
    savepoint.commit(name, loc);
    return changed;
}

/** Calls fn() and keeps its writes only if it returns; gives back its result. */
inline RhoValue transaction(const RhoValue& handle, const RhoValue& fn,
                            const std::string& name, SourceLocation loc) {
    database(handle, name, loc);
    if (!std::holds_alternative<std::shared_ptr<RhoFunction>>(fn))
        throw ArgumentError(name, "second argument must be a function", loc);
    if (!concurrency::caller) throw RuntimeError(name + ": not available here", loc);

    Savepoint savepoint(*std::get_if<int64_t>(&handle), name, loc);
    RhoValue result = concurrency::caller(fn, {});
    savepoint.commit(name, loc);
    return result;
}

/** Fails without `include sqlite`, checks the argument count and runs body(args, loc). */
template <class Body>
BuiltinFunc make(const std::string& name, size_t minArity, size_t maxArity, Body body) {
    return [=](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (!api().loaded) throw RuntimeError(name + ": add `include sqlite` first", loc);
        if (args.size() < minArity || args.size() > maxArity)
            throw ArgumentError::wrongCount(name, maxArity, args.size(), loc);
        return body(args, name, loc);
    };
}

}  // namespace sqlite

inline void registerSqliteModule(
    std::unordered_map<std::string,
        std::unordered_map<std::string, BuiltinFunc>>& modules_)
{
    using Args = std::vector<RhoValue>;
    auto& module = modules_["sqlite"];

    // ponytail: queries run while holding the interpreter lock, so a thread that
    // hits another connection's transaction fails after BUSY_TIMEOUT_MS; release
    // it with concurrency::Unlocked (one mutex per connection) if that bites.
    module["open"] = sqlite::make("sqlite.open", 1, 1,
        [](const Args& args, const std::string& name, SourceLocation loc) -> RhoValue {
            const std::string& path = sqlite::text(args[0], name, "path", loc);
            // An empty path would silently open a throwaway database
            if (path.empty()) throw ArgumentError(name, "path must not be empty", loc);
            ::sqlite3* raw = nullptr;
            const int status = sqlite::api().open_v2(
                path.c_str(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
            sqlite::Connection connection(raw);
            if (status != SQLITE_OK) sqlite::fail(connection.get(), name, loc);
            sqlite::api().busy_timeout(connection.get(), sqlite::BUSY_TIMEOUT_MS);
            const int64_t handle = nextResourceHandle();
            sqlite::connections().emplace(handle, std::move(connection));
            return handle;
        });

    // Returns how many rows the statement inserted, updated or deleted
    module["exec"] = sqlite::make("sqlite.exec", 2, 3,
        [](const Args& args, const std::string& name, SourceLocation loc) -> RhoValue {
            ::sqlite3* db = sqlite::database(args[0], name, loc);
            const sqlite::Statement statement = sqlite::prepare(db, args, name, loc);
            return sqlite::run(db, statement.get(), name, loc);
        });

    module["query"] = sqlite::make("sqlite.query", 2, 3,
        [](const Args& args, const std::string& name, SourceLocation loc) -> RhoValue {
            ::sqlite3* db = sqlite::database(args[0], name, loc);
            const sqlite::Statement statement = sqlite::prepare(db, args, name, loc);
            const auto names = sqlite::columnNames(statement.get(), name, loc);
            auto rows = std::make_shared<RhoArray>();
            while (sqlite::step(db, statement.get(), name, loc))
                rows->push(sqlite::row(statement.get(), names));
            return rows;
        });

    // The first row, or an empty map: a script cannot hold null in a `map` variable
    module["one"] = sqlite::make("sqlite.one", 2, 3,
        [](const Args& args, const std::string& name, SourceLocation loc) -> RhoValue {
            ::sqlite3* db = sqlite::database(args[0], name, loc);
            const sqlite::Statement statement = sqlite::prepare(db, args, name, loc);
            const auto names = sqlite::columnNames(statement.get(), name, loc);
            if (!sqlite::step(db, statement.get(), name, loc)) return std::make_shared<RhoMap>();
            return sqlite::row(statement.get(), names);
        });

    // The first column of the first row
    module["value"] = sqlite::make("sqlite.value", 2, 3,
        [](const Args& args, const std::string& name, SourceLocation loc) -> RhoValue {
            ::sqlite3* db = sqlite::database(args[0], name, loc);
            const sqlite::Statement statement = sqlite::prepare(db, args, name, loc);
            if (!sqlite::step(db, statement.get(), name, loc))
                throw RuntimeError(name + ": no rows", loc);
            return sqlite::column(statement.get(), 0);
        });

    module["insert"] = sqlite::make("sqlite.insert", 3, 3,
        [](const Args& args, const std::string& name, SourceLocation loc) -> RhoValue {
            ::sqlite3* db = sqlite::database(args[0], name, loc);
            return sqlite::insert(db, sqlite::text(args[1], name, "table", loc), args[2], name, loc);
        });

    module["exec_many"] = sqlite::make("sqlite.exec_many", 3, 3,
        [](const Args& args, const std::string& name, SourceLocation loc) -> RhoValue {
            return sqlite::execMany(args[0], sqlite::text(args[1], name, "sql", loc), args[2], name, loc);
        });

    module["transaction"] = sqlite::make("sqlite.transaction", 2, 2,
        [](const Args& args, const std::string& name, SourceLocation loc) -> RhoValue {
            // copied: the VM reuses the argument buffer while the function runs
            const RhoValue handle = args[0], fn = args[1];
            return sqlite::transaction(handle, fn, name, loc);
        });

    module["last_id"] = sqlite::make("sqlite.last_id", 1, 1,
        [](const Args& args, const std::string& name, SourceLocation loc) -> RhoValue {
            return static_cast<int64_t>(
                sqlite::api().last_insert_rowid(sqlite::database(args[0], name, loc)));
        });

    module["close"] = sqlite::make("sqlite.close", 1, 1,
        [](const Args& args, const std::string& name, SourceLocation loc) -> RhoValue {
            sqlite::database(args[0], name, loc);
            sqlite::close(*std::get_if<int64_t>(&args[0]));
            return int64_t(0);
        });
}

#endif // RHODESIA_SQLITE_MODULE_HPP
