/**
 * @file FsModule.hpp
 * @brief The `fs` module and `io.read_bytes` / `io.write_bytes`. Included from
 *        Builtins.hpp.
 *
 * MinGW's std::filesystem does not see Windows junctions or symlinks:
 * remove_all and recursive_directory_iterator go through them into the target.
 * Every traversal here is built on isLink() and children() instead.
 */
#ifndef RHODESIA_FS_MODULE_HPP
#define RHODESIA_FS_MODULE_HPP

namespace fsys {

namespace stdfs = std::filesystem;

constexpr auto LOCK_POLL_INTERVAL = std::chrono::milliseconds(10);
constexpr int64_t MAX_BYTE = 255;
constexpr unsigned PERMISSION_BITS = 07777;

/** A failed system call, with a message in English on every platform. */
[[noreturn]] inline void fail(const std::string& what, const std::error_code& error) {
    throw std::runtime_error(what + ": " + error.default_error_condition().message());
}

inline std::error_code lastError() {
#ifdef _WIN32
    return {static_cast<int>(GetLastError()), std::system_category()};
#else
    return {errno, std::generic_category()};
#endif
}

#ifdef _WIN32
/** Symlinks and junctions; other reparse points, such as cloud files, are not links. */
inline bool isLink(const stdfs::path& path) {
    WIN32_FIND_DATAW data;
    const HANDLE search = FindFirstFileW(path.c_str(), &data);
    if (search == INVALID_HANDLE_VALUE) return false;
    FindClose(search);
    return (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
        && IsReparseTagNameSurrogate(data.dwReserved0);
}
#else
inline bool isLink(const stdfs::path& path) {
    std::error_code error;
    return stdfs::is_symlink(path, error);
}
#endif

/** A directory to walk into. Links are not, so no traversal leaves its tree. */
inline bool isRealDirectory(const stdfs::path& path) {
    std::error_code error;
    return !isLink(path) && stdfs::is_directory(path, error);
}

inline bool present(const stdfs::path& path) {
    std::error_code error;
    return isLink(path) || stdfs::exists(path, error);
}

/** Entries of a directory, sorted by name. */
inline std::vector<stdfs::path> children(const stdfs::path& directory) {
    std::vector<stdfs::path> entries;
    std::error_code error;
    for (stdfs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error))
        entries.push_back(it->path());
    if (error) fail("cannot list " + pathText(directory), error);
    std::sort(entries.begin(), entries.end());
    return entries;
}

/** Deletes a link, not what it points to. */
inline void removeLink(const stdfs::path& link) {
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(link.c_str());
    const bool removed = (attributes & FILE_ATTRIBUTE_DIRECTORY)
        ? RemoveDirectoryW(link.c_str()) : DeleteFileW(link.c_str());
#else
    const bool removed = ::unlink(link.c_str()) == 0;
#endif
    if (!removed) fail("cannot remove " + pathText(link), lastError());
}

inline void removeTree(const stdfs::path& path) {
    if (isLink(path)) return removeLink(path);
    if (isRealDirectory(path))
        for (const auto& child : children(path)) removeTree(child);
    std::error_code error;
    stdfs::remove(path, error);
    if (error) fail("cannot remove " + pathText(path), error);
}

/** Moves `from` over `to`, replacing a file that is there. */
inline void replace(const stdfs::path& from, const stdfs::path& to) {
#ifdef _WIN32
    if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING))
        fail("cannot write " + pathText(to), lastError());
#else
    std::error_code error;
    stdfs::rename(from, to, error);
    if (error) fail("cannot write " + pathText(to), error);
#endif
}

/**
 * A new file next to `target` that only replaces it on commit(), so readers see
 * the old content or the new one and never half of it.
 */
class AtomicFile {
public:
    explicit AtomicFile(const stdfs::path& target) : target_(target), temporary_(target) {
        if (isLink(target)) throw std::runtime_error(pathText(target) + " is a link");
        std::random_device random;
        temporary_ += ".tmp-" + std::to_string(random()) + std::to_string(random());
        stream_.open(temporary_, std::ios::binary | std::ios::trunc);
        if (!stream_) throw std::runtime_error("cannot write " + pathText(target));
    }
    ~AtomicFile() {
        if (committed_) return;
        stream_.close();
        std::error_code ignored;
        stdfs::remove(temporary_, ignored);
    }
    AtomicFile(const AtomicFile&) = delete;
    AtomicFile& operator=(const AtomicFile&) = delete;

    std::ofstream& stream() { return stream_; }
    const stdfs::path& temporary() const { return temporary_; }

    void commit() {
        stream_.close();
        if (!stream_) throw std::runtime_error("cannot write " + pathText(target_));
        flushToDisk();
        std::error_code error;
        const auto previous = stdfs::status(target_, error);
        if (!error && stdfs::is_regular_file(previous))
            stdfs::permissions(temporary_, previous.permissions(), error);
        replace(temporary_, target_);
        committed_ = true;
    }

private:
    void flushToDisk() const {
#ifdef _WIN32
        const HANDLE file = CreateFileW(temporary_.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        const bool flushed = file != INVALID_HANDLE_VALUE && FlushFileBuffers(file);
        const std::error_code error = lastError();
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
#else
        const int file = ::open(temporary_.c_str(), O_WRONLY | O_CLOEXEC);
        const bool flushed = file >= 0 && ::fsync(file) == 0;
        const std::error_code error = lastError();
        if (file >= 0) ::close(file);
#endif
        if (!flushed) fail("cannot write " + pathText(target_), error);
    }

    stdfs::path target_;
    stdfs::path temporary_;
    std::ofstream stream_;
    bool committed_ = false;
};

/**
 * Exclusive lock on a file, shared by processes and by handles of one process.
 * It covers a byte far past the end, so the content stays readable on Windows
 * too, as with the advisory locks of POSIX.
 */
class FileLock {
public:
    explicit FileLock(const stdfs::path& path) {
#ifdef _WIN32
        file_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file_ == INVALID_HANDLE_VALUE) fail("cannot open " + pathText(path), lastError());
#else
        file_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
        if (file_ < 0) fail("cannot open " + pathText(path), lastError());
#endif
    }
    ~FileLock() {
#ifdef _WIN32
        if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
#else
        if (file_ >= 0) ::close(file_);
#endif
    }
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;

    /** False while somebody else holds it. */
    bool tryLock() {
#ifdef _WIN32
        OVERLAPPED region{};
        region.OffsetHigh = 0x7FFFFFFF;
        if (LockFileEx(file_, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &region))
            return true;
        if (GetLastError() == ERROR_LOCK_VIOLATION) return false;
#else
        if (::flock(file_, LOCK_EX | LOCK_NB) == 0) return true;
        if (errno == EWOULDBLOCK || errno == EINTR) return false;
#endif
        fail("cannot lock", lastError());
    }

private:
#ifdef _WIN32
    HANDLE file_ = INVALID_HANDLE_VALUE;
#else
    int file_ = -1;
#endif
};

inline std::map<int64_t, std::unique_ptr<FileLock>>& locks() {
    static std::map<int64_t, std::unique_ptr<FileLock>> held;
    return held;
}

inline bool unlock(int64_t handle) { return locks().erase(handle) > 0; }

inline const std::string& text(const std::vector<RhoValue>& args, size_t index,
                               const char* what, SourceLocation loc) {
    const auto* string = index < args.size() ? rhoGetIf<std::string>(&args[index]) : nullptr;
    if (!string) throw ArgumentError("fs", std::string(what) + " must be a string", loc);
    if (string->find('\0') != std::string::npos)
        throw ArgumentError("fs", std::string(what) + " must not contain NUL characters", loc);
    return *string;
}

inline stdfs::path path(const std::vector<RhoValue>& args, size_t index, const char* what,
                        SourceLocation loc) {
    const std::string& value = text(args, index, what, loc);
    if (value.empty()) throw ArgumentError("fs", std::string(what) + " must not be empty", loc);
    return toPath(value);
}

/** An optional boolean argument; false when it is not given. */
inline bool flag(const std::vector<RhoValue>& args, size_t index, const char* what,
                 SourceLocation loc) {
    if (index >= args.size()) return false;
    if (const auto* value = std::get_if<bool>(&args[index])) return *value;
    if (const auto* value = std::get_if<int64_t>(&args[index])) return *value != 0;
    throw ArgumentError("fs", std::string(what) + " must be a bool", loc);
}

inline std::shared_ptr<RhoArray> pathArray(const std::vector<stdfs::path>& paths) {
    auto result = std::make_shared<RhoArray>();
    for (const auto& entry : paths) result->push(pathText(entry));
    return result;
}

/** Every file under `directory`; directories are walked, not listed. */
inline void walk(const stdfs::path& directory, std::vector<stdfs::path>& files) {
    for (const auto& child : children(directory)) {
        std::error_code error;
        if (isRealDirectory(child)) walk(child, files);
        else if (!stdfs::is_directory(child, error)) files.push_back(child);
    }
}

/** `*` any run of characters, `?` one UTF-8 character. */
inline bool wildcardMatch(const std::string& pattern, const std::string& name) {
    const auto nextCharacter = [&name](size_t at) {
        do { ++at; } while (at < name.size() && (static_cast<unsigned char>(name[at]) & 0xC0) == 0x80);
        return at;
    };
    size_t p = 0, n = 0, star = std::string::npos, resume = 0;
    while (n < name.size()) {
        if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            resume = n;
        } else if (p < pattern.size() && pattern[p] == '?') {
            ++p;
            n = nextCharacter(n);
        } else if (p < pattern.size() && pattern[p] == name[n]) {
            ++p;
            ++n;
        } else if (star != std::string::npos) {
            p = star + 1;
            n = resume = nextCharacter(resume);
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

/** Matches pattern[at..] below `directory`, which is empty for the current one. */
inline void glob(const stdfs::path& directory, const std::vector<std::string>& pattern, size_t at,
                 std::set<stdfs::path>& found) {
    const std::string& segment = pattern[at];
    const bool last = at + 1 == pattern.size();
    const stdfs::path here = directory.empty() ? stdfs::path(".") : directory;

    if (segment.find_first_of("*?") == std::string::npos) {
        const stdfs::path next = directory / toPath(segment);
        if (last) {
            if (present(next)) found.insert(next);
        } else {
            std::error_code error;
            if (stdfs::is_directory(next, error)) glob(next, pattern, at + 1, found);
        }
        return;
    }

    const bool recursive = segment == "**";
    if (recursive && !last) glob(directory, pattern, at + 1, found);
    for (const auto& child : children(here)) {
        const std::string name = pathText(child.filename());
        // As in shells, hidden entries only match a pattern that starts with a dot
        if (name.front() == '.' && segment.front() != '.') continue;
        const stdfs::path next = directory / child.filename();
        if (recursive) {
            if (last) found.insert(next);
            if (isRealDirectory(child)) glob(next, pattern, at, found);
        } else if (wildcardMatch(segment, name)) {
            std::error_code error;
            if (last) found.insert(next);
            else if (stdfs::is_directory(child, error)) glob(next, pattern, at + 1, found);
        }
    }
}

inline std::shared_ptr<RhoArray> glob(const std::string& pattern) {
    const stdfs::path whole = toPath(pattern);
    std::vector<std::string> segments;
    for (const auto& part : whole.relative_path())
        if (!part.empty()) segments.push_back(pathText(part));
    std::set<stdfs::path> found;
    if (!segments.empty()) glob(whole.root_path(), segments, 0, found);
    return pathArray({found.begin(), found.end()});
}

inline bool isInside(const stdfs::path& path, const stdfs::path& directory) {
    const stdfs::path inner = stdfs::weakly_canonical(path);
    const stdfs::path outer = stdfs::weakly_canonical(directory);
    return std::mismatch(outer.begin(), outer.end(), inner.begin(), inner.end()).first == outer.end();
}

inline void copyFile(const stdfs::path& from, const stdfs::path& to, bool overwrite) {
    std::error_code error;
    stdfs::copy_file(from, to, overwrite ? stdfs::copy_options::overwrite_existing
                                         : stdfs::copy_options::none, error);
    if (error) fail("cannot copy to " + pathText(to), error);
}

/** Copies a file or a whole directory. File links are followed. */
inline void copy(const stdfs::path& from, const stdfs::path& to, bool overwrite) {
    std::error_code error;
    if (!stdfs::is_directory(from, error)) return copyFile(from, to, overwrite);
    if (isLink(from)) throw std::runtime_error("cannot copy the directory link " + pathText(from));
    stdfs::create_directory(to, error);
    if (error) fail("cannot create " + pathText(to), error);
    for (const auto& child : children(from)) copy(child, to / child.filename(), overwrite);
}

inline std::string permissionText(stdfs::perms permissions) {
    std::ostringstream octal;
    octal << std::oct << (static_cast<unsigned>(permissions) & PERMISSION_BITS);
    return octal.str();
}

inline stdfs::perms parsePermissions(const std::string& mode, SourceLocation loc) {
    if (mode.empty() || mode.size() > 4 || mode.find_first_not_of("01234567") != std::string::npos)
        throw ArgumentError("fs.chmod", "mode must be an octal string such as \"644\"", loc);
    return static_cast<stdfs::perms>(std::stoul(mode, nullptr, 8));
}

/** Seconds since the Unix epoch, as datetime.from_timestamp takes them. */
inline double modifiedSeconds(const stdfs::path& path) {
    std::error_code error;
    const auto written = stdfs::last_write_time(path, error);
    if (error) fail("cannot stat " + pathText(path), error);
#ifdef _MSC_VER
    const auto system = std::chrono::clock_cast<std::chrono::system_clock>(written);
#else
    const auto system = std::chrono::file_clock::to_sys(written);
#endif
    return std::chrono::duration<double>(system.time_since_epoch()).count();
}

inline std::shared_ptr<RhoRecord> stat(const stdfs::path& path) {
    std::error_code error;
    const auto status = stdfs::status(path, error);
    const bool link = isLink(path);
    const bool dangling = !stdfs::exists(status);
    if (dangling && !link) throw std::runtime_error(pathText(path) + " does not exist");

    const char* type = "other";
    if (dangling) type = "symlink";
    else if (stdfs::is_directory(status)) type = "dir";
    else if (stdfs::is_regular_file(status)) type = "file";

    int64_t size = 0;
    if (!dangling && stdfs::is_regular_file(status))
        size = static_cast<int64_t>(stdfs::file_size(path));

    auto result = std::make_shared<RhoRecord>();
    result->setField("type", std::string(type));
    result->setField("size", size);
    result->setField("modified", dangling ? 0.0 : modifiedSeconds(path));
    result->setField("permissions", dangling ? std::string() : permissionText(status.permissions()));
    result->setField("is_symlink", link);
    return result;
}

inline void symlink(const stdfs::path& target, const stdfs::path& link) {
    std::error_code error;
    const bool directory = stdfs::is_directory(link.parent_path() / target, error);
#ifdef _WIN32
    // Lets developer mode create links without elevation
    constexpr DWORD UNPRIVILEGED = 0x2;
    stdfs::path native = target;
    native.make_preferred();
    const DWORD flags = UNPRIVILEGED | (directory ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0);
    if (!CreateSymbolicLinkW(link.c_str(), native.c_str(), flags)) {
        if (GetLastError() == ERROR_PRIVILEGE_NOT_HELD)
            throw std::runtime_error("creating links needs developer mode or an elevated process");
        fail("cannot link " + pathText(link), lastError());
    }
#else
    (void)directory;
    stdfs::create_symlink(target, link, error);
    if (error) fail("cannot link " + pathText(link), error);
#endif
}

inline int64_t lock(const stdfs::path& path, const RhoValue* timeout, SourceLocation loc) {
    std::optional<std::chrono::steady_clock::time_point> deadline;
    if (timeout && !std::holds_alternative<std::shared_ptr<RhoNull>>(*timeout)) {
        const double seconds = toDouble(*timeout);
        if (!(seconds >= 0)) throw ArgumentError("fs.lock", "timeout must not be negative", loc);
        deadline = std::chrono::steady_clock::now()
            + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                  std::chrono::duration<double>(seconds));
    }
    auto held = std::make_unique<FileLock>(path);
    while (!held->tryLock()) {
        if (deadline && std::chrono::steady_clock::now() >= *deadline)
            throw std::runtime_error("timed out waiting for " + pathText(path));
        // Lets the task that holds the lock run
        concurrency::Unlocked unlocked;
        std::this_thread::sleep_for(LOCK_POLL_INTERVAL);
    }
    const int64_t handle = nextResourceHandle();
    locks()[handle] = std::move(held);
    return handle;
}

/** The bytes of a str, or of an arr or vec of whole numbers from 0 to 255. */
inline std::string bytes(const RhoValue& value, const std::string& name, SourceLocation loc) {
    if (const auto* string = rhoGetIf<std::string>(&value)) return *string;
    std::string result;
    const auto add = [&](double number) {
        if (!(number >= 0 && number <= MAX_BYTE) || std::trunc(number) != number)
            throw ArgumentError(name, "bytes must be whole numbers from 0 to 255", loc);
        result += static_cast<char>(static_cast<unsigned char>(number));
    };
    if (const auto* array = std::get_if<std::shared_ptr<RhoArray>>(&value)) {
        for (const auto& element : **array) {
            if (!isScalar(element)) throw ArgumentError(name, "bytes must be numbers", loc);
            add(toDouble(element));
        }
    } else if (const auto* vector = rhoGetIf<Eigen::VectorXd>(&value)) {
        for (const double number : *vector) add(number);
    } else {
        throw ArgumentError(name, "data must be a str, an arr or a vec", loc);
    }
    return result;
}

inline void writeAtomic(const stdfs::path& path, const std::string& data) {
    AtomicFile file(path);
    file.stream().write(data.data(), static_cast<std::streamsize>(data.size()));
    file.commit();
}

}  // namespace fsys

inline void registerFsModule(
    std::unordered_map<std::string,
        std::unordered_map<std::string, BuiltinFunc>>& modules_)
{
    namespace stdfs = std::filesystem;
    using Args = const std::vector<RhoValue>&;
    using Body = RhoValue (*)(Args, SourceLocation);

    // Checks the argument count and reports any system failure as a catchable error
    const auto add = [&modules_](const char* module, const char* name, size_t least, size_t most,
                                 Body body) {
        const std::string full = std::string(module) + "." + name;
        modules_[module][name] = [full, least, most, body](Args args, SourceLocation loc) -> RhoValue {
            if (args.size() < least || args.size() > most)
                throw ArgumentError(full, "wrong number of arguments", loc);
            try {
                return body(args, loc);
            } catch (const RhoError&) {
                throw;
            } catch (const std::exception& error) {
                throw RuntimeError(full + ": " + error.what(), loc);
            }
        };
    };
    constexpr size_t ANY = std::numeric_limits<size_t>::max();

    add("fs", "exists", 1, 1, [](Args args, SourceLocation loc) -> RhoValue {
        return fsys::present(fsys::path(args, 0, "path", loc));
    });
    add("fs", "is_file", 1, 1, [](Args args, SourceLocation loc) -> RhoValue {
        std::error_code error;
        return stdfs::is_regular_file(fsys::path(args, 0, "path", loc), error);
    });
    add("fs", "is_dir", 1, 1, [](Args args, SourceLocation loc) -> RhoValue {
        std::error_code error;
        return stdfs::is_directory(fsys::path(args, 0, "path", loc), error);
    });
    add("fs", "is_symlink", 1, 1, [](Args args, SourceLocation loc) -> RhoValue {
        return fsys::isLink(fsys::path(args, 0, "path", loc));
    });
    add("fs", "stat", 1, 1, [](Args args, SourceLocation loc) -> RhoValue {
        return fsys::stat(fsys::path(args, 0, "path", loc));
    });
    add("fs", "chmod", 2, 2, [](Args args, SourceLocation loc) -> RhoValue {
        const auto target = fsys::path(args, 0, "path", loc);
        std::error_code error;
        stdfs::permissions(target, fsys::parsePermissions(fsys::text(args, 1, "mode", loc), loc), error);
        if (error) fsys::fail("cannot change " + pathText(target), error);
        return true;
    });
    add("fs", "symlink", 2, 2, [](Args args, SourceLocation loc) -> RhoValue {
        fsys::symlink(fsys::path(args, 0, "target", loc), fsys::path(args, 1, "link", loc));
        return true;
    });

    add("fs", "mkdir", 1, 1, [](Args args, SourceLocation loc) -> RhoValue {
        const auto target = fsys::path(args, 0, "path", loc);
        std::error_code error;
        const bool created = stdfs::create_directories(target, error);
        if (error) fsys::fail("cannot create " + pathText(target), error);
        if (!created && !stdfs::is_directory(target))
            throw std::runtime_error(pathText(target) + " is a file");
        return created;
    });
    add("fs", "listdir", 0, 1, [](Args args, SourceLocation loc) -> RhoValue {
        const auto directory = args.empty() ? stdfs::path(".") : fsys::path(args, 0, "path", loc);
        auto names = std::make_shared<RhoArray>();
        for (const auto& child : fsys::children(directory)) names->push(pathText(child.filename()));
        return names;
    });
    add("fs", "walk", 0, 1, [](Args args, SourceLocation loc) -> RhoValue {
        const auto directory = args.empty() ? stdfs::path(".") : fsys::path(args, 0, "path", loc);
        std::vector<stdfs::path> files;
        fsys::walk(directory, files);
        return fsys::pathArray(files);
    });
    add("fs", "glob", 1, 1, [](Args args, SourceLocation loc) -> RhoValue {
        return fsys::glob(fsys::text(args, 0, "pattern", loc));
    });
    add("fs", "rmdir", 1, 2, [](Args args, SourceLocation loc) -> RhoValue {
        const auto target = fsys::path(args, 0, "path", loc);
        const bool recursive = fsys::flag(args, 1, "recursive", loc);
        if (!fsys::present(target)) return false;
        if (fsys::isLink(target)) {
            fsys::removeLink(target);
            return true;
        }
        if (!stdfs::is_directory(target))
            throw std::runtime_error(pathText(target) + " is not a directory");
        const auto full = stdfs::weakly_canonical(target);
        if (full == full.root_path()) throw std::runtime_error("refusing to remove a root directory");
        if (recursive) {
            fsys::removeTree(target);
        } else {
            std::error_code error;
            stdfs::remove(target, error);
            if (error) fsys::fail("cannot remove " + pathText(target), error);
        }
        return true;
    });
    add("fs", "rename", 2, 3, [](Args args, SourceLocation loc) -> RhoValue {
        const auto from = fsys::path(args, 0, "source", loc);
        const auto to = fsys::path(args, 1, "destination", loc);
        const bool overwrite = fsys::flag(args, 2, "overwrite", loc);
        if (!fsys::present(from)) throw std::runtime_error(pathText(from) + " does not exist");
        std::error_code error;
        // Equivalent covers a change of case only on case-insensitive systems
        if (!overwrite && fsys::present(to) && !stdfs::equivalent(from, to, error))
            throw std::runtime_error(pathText(to) + " already exists");
        fsys::replace(from, to);
        return true;
    });
    add("fs", "copy", 2, 3, [](Args args, SourceLocation loc) -> RhoValue {
        const auto from = fsys::path(args, 0, "source", loc);
        const auto to = fsys::path(args, 1, "destination", loc);
        const bool overwrite = fsys::flag(args, 2, "overwrite", loc);
        if (!fsys::present(from)) throw std::runtime_error(pathText(from) + " does not exist");
        if (!overwrite && fsys::present(to))
            throw std::runtime_error(pathText(to) + " already exists");
        if (stdfs::is_directory(from) && fsys::isInside(to, from))
            throw std::runtime_error("cannot copy a directory into itself");
        fsys::copy(from, to, overwrite);
        return true;
    });

    add("fs", "join", 1, ANY, [](Args args, SourceLocation loc) -> RhoValue {
        stdfs::path joined;
        for (size_t i = 0; i < args.size(); ++i) joined /= toPath(fsys::text(args, i, "part", loc));
        return pathText(joined);
    });
    add("fs", "basename", 1, 1, [](Args args, SourceLocation loc) -> RhoValue {
        stdfs::path value = toPath(fsys::text(args, 0, "path", loc));
        if (!value.has_filename()) value = value.parent_path();
        return pathText(value.filename());
    });
    add("fs", "dirname", 1, 1, [](Args args, SourceLocation loc) -> RhoValue {
        stdfs::path value = toPath(fsys::text(args, 0, "path", loc));
        if (!value.has_filename()) value = value.parent_path();
        return pathText(value.parent_path());
    });
    add("fs", "ext", 1, 1, [](Args args, SourceLocation loc) -> RhoValue {
        return pathText(toPath(fsys::text(args, 0, "path", loc)).extension());
    });
    add("fs", "abs", 1, 1, [](Args args, SourceLocation loc) -> RhoValue {
        return pathText(stdfs::absolute(fsys::path(args, 0, "path", loc)).lexically_normal());
    });

    add("fs", "write_atomic", 2, 2, [](Args args, SourceLocation loc) -> RhoValue {
        const std::string data = fsys::bytes(args[1], "fs.write_atomic", loc);
        fsys::writeAtomic(fsys::path(args, 0, "path", loc), data);
        return static_cast<int64_t>(data.size());
    });
    add("fs", "lock", 1, 2, [](Args args, SourceLocation loc) -> RhoValue {
        return fsys::lock(fsys::path(args, 0, "path", loc),
                          args.size() > 1 ? &args[1] : nullptr, loc);
    });
    add("fs", "unlock", 1, 1, [](Args args, SourceLocation) -> RhoValue {
        return fsys::unlock(toInt(args[0]));
    });

    add("io", "read_bytes", 1, 1, [](Args args, SourceLocation loc) -> RhoValue {
        const auto source = fsys::path(args, 0, "path", loc);
        std::ifstream file(source, std::ios::binary);
        if (!file) throw std::runtime_error("cannot open " + pathText(source));
        auto result = std::make_shared<RhoArray>();
        for (std::istreambuf_iterator<char> it(file), end; it != end; ++it)
            result->push(static_cast<uint8_t>(*it));
        return result;
    });
    add("io", "write_bytes", 2, 2, [](Args args, SourceLocation loc) -> RhoValue {
        const std::string data = fsys::bytes(args[1], "io.write_bytes", loc);
        const auto target = fsys::path(args, 0, "path", loc);
        std::ofstream file(target, std::ios::binary | std::ios::trunc);
        file.write(data.data(), static_cast<std::streamsize>(data.size()));
        file.close();
        if (!file) throw std::runtime_error("cannot write " + pathText(target));
        return static_cast<int64_t>(data.size());
    });
}

#endif  // RHODESIA_FS_MODULE_HPP
