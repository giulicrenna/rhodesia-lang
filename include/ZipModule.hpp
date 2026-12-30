/**
 * @file ZipModule.hpp
 * @brief The `zip` module: .zip archives and .gz files over zlib. Included from
 *        Builtins.hpp, after FsModule.hpp.
 *
 * Data is streamed in chunks, so memory use does not grow with file size. No
 * Zip64 and no encryption.
 */
#ifndef RHODESIA_ZIP_MODULE_HPP
#define RHODESIA_ZIP_MODULE_HPP

namespace zip {

namespace stdfs = std::filesystem;

constexpr size_t CHUNK_SIZE = 64 * 1024;
constexpr uint64_t NO_LIMIT = std::numeric_limits<uint64_t>::max();

constexpr uint32_t LOCAL_SIGNATURE = 0x04034b50;
constexpr uint32_t CENTRAL_SIGNATURE = 0x02014b50;
constexpr uint32_t END_SIGNATURE = 0x06054b50;
constexpr size_t LOCAL_SIZE = 30;
constexpr size_t CENTRAL_SIZE = 46;
constexpr size_t END_SIZE = 22;
constexpr size_t MAX_COMMENT = 0xFFFF;
constexpr uint32_t MAX_32 = 0xFFFFFFFF;
constexpr uint32_t MAX_16 = 0xFFFF;

constexpr uint16_t VERSION = 20;
constexpr uint16_t FLAG_ENCRYPTED = 1;
constexpr uint16_t FLAG_UTF8 = 1 << 11;
constexpr uint16_t STORED = 0;
constexpr uint16_t DEFLATED = 8;
constexpr uint16_t EPOCH_DATE = (1 << 5) | 1;  // 1980-01-01, the oldest a zip can say

/** zlib window bits: raw deflate inside a zip, or a gzip wrapper. */
constexpr int RAW = -MAX_WBITS;
constexpr int GZIP = MAX_WBITS + 16;

struct Totals {
    uint64_t read = 0;
    uint64_t written = 0;
    uint32_t crc = 0;  // of the uncompressed side
};

inline void writeChunk(std::ostream& out, const unsigned char* data, size_t size) {
    out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
    if (!out) throw std::runtime_error("write failed");
}

inline size_t readChunk(std::istream& in, std::vector<unsigned char>& buffer, uint64_t remaining) {
    const auto wanted = static_cast<std::streamsize>(
        std::min<uint64_t>(remaining, buffer.size()));
    in.read(reinterpret_cast<char*>(buffer.data()), wanted);
    return static_cast<size_t>(in.gcount());
}

inline Totals deflateStream(std::istream& in, std::ostream& out, int windowBits) {
    z_stream stream{};
    if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, windowBits, 8,
                     Z_DEFAULT_STRATEGY) != Z_OK)
        throw std::runtime_error("cannot start compression");
    const std::unique_ptr<z_stream, int (*)(z_streamp)> guard(&stream, deflateEnd);

    std::vector<unsigned char> input(CHUNK_SIZE), output(CHUNK_SIZE);
    Totals totals;
    int flush = Z_NO_FLUSH;
    while (flush != Z_FINISH) {
        const size_t got = readChunk(in, input, NO_LIMIT);
        if (in.bad()) throw std::runtime_error("read failed");
        flush = in.eof() ? Z_FINISH : Z_NO_FLUSH;
        totals.read += got;
        totals.crc = crc32(totals.crc, input.data(), static_cast<uInt>(got));
        stream.next_in = input.data();
        stream.avail_in = static_cast<uInt>(got);
        do {
            stream.next_out = output.data();
            stream.avail_out = static_cast<uInt>(output.size());
            deflate(&stream, flush);
            const size_t produced = output.size() - stream.avail_out;
            writeChunk(out, output.data(), produced);
            totals.written += produced;
        } while (stream.avail_out == 0);
    }
    return totals;
}

/**
 * Inflates at most `available` bytes of input and fails as soon as the output
 * passes `limit`, so a lying header cannot fill the disk.
 */
inline Totals inflateStream(std::istream& in, std::ostream& out, int windowBits,
                            uint64_t available, uint64_t limit) {
    z_stream stream{};
    if (inflateInit2(&stream, windowBits) != Z_OK)
        throw std::runtime_error("cannot start decompression");
    const std::unique_ptr<z_stream, int (*)(z_streamp)> guard(&stream, inflateEnd);

    std::vector<unsigned char> input(CHUNK_SIZE), output(CHUNK_SIZE);
    Totals totals;
    int status = Z_OK;
    while (true) {
        if (stream.avail_in == 0) {
            const size_t got = readChunk(in, input, available - totals.read);
            totals.read += got;
            stream.next_in = input.data();
            stream.avail_in = static_cast<uInt>(got);
        }
        if (status == Z_STREAM_END) {
            // gzip files may be several members one after the other
            if (windowBits != GZIP || stream.avail_in == 0) break;
            if (inflateReset(&stream) != Z_OK) throw std::runtime_error("corrupt data");
        }
        stream.next_out = output.data();
        stream.avail_out = static_cast<uInt>(output.size());
        status = inflate(&stream, Z_NO_FLUSH);
        const size_t produced = output.size() - stream.avail_out;
        if (status != Z_OK && status != Z_STREAM_END)
            throw std::runtime_error("corrupt or truncated data");
        if (produced > limit - totals.written)
            throw std::runtime_error("data is larger than declared");
        totals.crc = crc32(totals.crc, output.data(), static_cast<uInt>(produced));
        writeChunk(out, output.data(), produced);
        totals.written += produced;
    }
    return totals;
}

inline std::ifstream openInput(const stdfs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + pathText(path));
    return in;
}

inline void gzip(const stdfs::path& source, const stdfs::path& target) {
    std::ifstream in = openInput(source);
    fsys::AtomicFile out(target);
    deflateStream(in, out.stream(), GZIP);
    out.commit();
}

inline void gunzip(const stdfs::path& source, const stdfs::path& target) {
    std::ifstream in = openInput(source);
    fsys::AtomicFile out(target);
    inflateStream(in, out.stream(), GZIP, NO_LIMIT, NO_LIMIT);
    out.commit();
}

/** Little-endian fields of a zip header. */
class Header {
public:
    Header& u16(uint32_t value) { return put(value, 2); }
    Header& u32(uint32_t value) { return put(value, 4); }
    Header& text(const std::string& value) { data_ += value; return *this; }
    const std::string& data() const { return data_; }

private:
    Header& put(uint32_t value, int bytes) {
        for (int i = 0; i < bytes; ++i) data_ += static_cast<char>((value >> (8 * i)) & 0xFF);
        return *this;
    }
    std::string data_;
};

inline uint32_t little(const std::string& data, size_t at, int bytes) {
    uint32_t value = 0;
    for (int i = 0; i < bytes; ++i)
        value |= static_cast<uint32_t>(static_cast<unsigned char>(data[at + i])) << (8 * i);
    return value;
}

struct Entry {
    std::string name;
    uint16_t flags = 0;
    uint16_t method = STORED;
    uint32_t crc = 0;
    uint32_t compressed = 0;
    uint32_t size = 0;
    uint32_t offset = 0;
};

struct Source {
    stdfs::path path;
    std::string name;  // inside the archive; directories end in '/'
};

/** A file, or a directory with everything under it except links to directories. */
inline void collect(const stdfs::path& path, const std::string& name, std::vector<Source>& sources) {
    if (!stdfs::is_directory(path)) {
        sources.push_back({path, name});
        return;
    }
    sources.push_back({path, name + "/"});
    for (const auto& child : fsys::children(path)) {
        std::error_code error;
        if (fsys::isLink(child) && stdfs::is_directory(child, error)) continue;
        collect(child, name + "/" + pathText(child.filename()), sources);
    }
}

inline std::string headerFor(const Entry& entry) {
    return Header().u32(LOCAL_SIGNATURE).u16(VERSION).u16(entry.flags).u16(entry.method)
        .u16(0).u16(EPOCH_DATE).u32(entry.crc).u32(entry.compressed).u32(entry.size)
        .u16(static_cast<uint32_t>(entry.name.size())).u16(0).text(entry.name).data();
}

inline uint32_t fit(uint64_t value) {
    if (value >= MAX_32) throw std::runtime_error("archives over 4 GiB (Zip64) are not supported");
    return static_cast<uint32_t>(value);
}

inline int64_t create(const stdfs::path& archive, const std::vector<stdfs::path>& inputs) {
    std::vector<Source> sources;
    for (const auto& input : inputs) {
        if (!stdfs::exists(input)) throw std::runtime_error(pathText(input) + " does not exist");
        stdfs::path whole = stdfs::absolute(input).lexically_normal();
        if (!whole.has_filename()) whole = whole.parent_path();
        collect(whole, pathText(whole.filename()), sources);
    }
    if (sources.size() >= MAX_16) throw std::runtime_error("too many files (Zip64 is not supported)");

    fsys::AtomicFile file(archive);
    std::ofstream& out = file.stream();
    std::vector<Entry> entries;
    std::set<std::string> names;
    for (const auto& source : sources) {
        std::error_code error;
        // The archive being written may sit inside a directory being added
        if (stdfs::equivalent(source.path, file.temporary(), error)) continue;
        if (stdfs::equivalent(source.path, archive, error)) continue;
        if (!names.insert(source.name).second)
            throw std::runtime_error("two inputs are named " + source.name);
        if (source.name.size() >= MAX_16) throw std::runtime_error("name too long: " + source.name);

        Entry entry;
        entry.name = source.name;
        entry.flags = FLAG_UTF8;
        entry.offset = fit(static_cast<uint64_t>(out.tellp()));
        const bool directory = source.name.back() == '/';
        entry.method = directory ? STORED : DEFLATED;
        const std::string placeholder = headerFor(entry);
        out.write(placeholder.data(), static_cast<std::streamsize>(placeholder.size()));
        if (!directory) {
            std::ifstream in = openInput(source.path);
            const Totals totals = deflateStream(in, out, RAW);
            entry.crc = totals.crc;
            entry.size = fit(totals.read);
            entry.compressed = fit(totals.written);
            // Sizes are only known now
            const auto end = out.tellp();
            out.seekp(entry.offset);
            const std::string header = headerFor(entry);
            out.write(header.data(), static_cast<std::streamsize>(header.size()));
            out.seekp(end);
        }
        entries.push_back(std::move(entry));
    }

    const uint32_t start = fit(static_cast<uint64_t>(out.tellp()));
    for (const auto& entry : entries) {
        const std::string record = Header().u32(CENTRAL_SIGNATURE).u16(VERSION).u16(VERSION)
            .u16(entry.flags).u16(entry.method).u16(0).u16(EPOCH_DATE).u32(entry.crc)
            .u32(entry.compressed).u32(entry.size).u16(static_cast<uint32_t>(entry.name.size()))
            .u16(0).u16(0).u16(0).u16(0).u32(0).u32(entry.offset).text(entry.name).data();
        out.write(record.data(), static_cast<std::streamsize>(record.size()));
    }
    const uint32_t length = fit(static_cast<uint64_t>(out.tellp()) - start);
    const auto count = static_cast<uint32_t>(entries.size());
    const std::string end = Header().u32(END_SIGNATURE).u16(0).u16(0).u16(count).u16(count)
        .u32(length).u32(start).u16(0).data();
    out.write(end.data(), static_cast<std::streamsize>(end.size()));
    file.commit();
    return count;
}

inline std::string readAt(std::istream& in, uint64_t offset, size_t size) {
    std::string data(size, '\0');
    in.clear();
    in.seekg(static_cast<std::streamoff>(offset));
    in.read(data.data(), static_cast<std::streamsize>(size));
    if (static_cast<size_t>(in.gcount()) != size) throw std::runtime_error("truncated archive");
    return data;
}

/** The central directory, which is what says what an archive holds. */
inline std::vector<Entry> entries(std::istream& in) {
    in.seekg(0, std::ios::end);
    const auto length = static_cast<uint64_t>(in.tellg());
    if (length < END_SIZE) throw std::runtime_error("not a zip archive");
    const auto tailSize = static_cast<size_t>(std::min<uint64_t>(length, END_SIZE + MAX_COMMENT));
    const std::string tail = readAt(in, length - tailSize, tailSize);

    size_t end = tailSize - END_SIZE;
    while (little(tail, end, 4) != END_SIGNATURE) {
        if (end-- == 0) throw std::runtime_error("not a zip archive");
    }
    const uint32_t count = little(tail, end + 10, 2);
    const uint32_t directorySize = little(tail, end + 12, 4);
    const uint32_t directoryOffset = little(tail, end + 16, 4);
    if (count == MAX_16 || directoryOffset == MAX_32)
        throw std::runtime_error("Zip64 archives are not supported");
    const std::string directory = readAt(in, directoryOffset, directorySize);

    std::vector<Entry> result;
    size_t at = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (at + CENTRAL_SIZE > directory.size() || little(directory, at, 4) != CENTRAL_SIGNATURE)
            throw std::runtime_error("corrupt archive");
        Entry entry;
        entry.flags = static_cast<uint16_t>(little(directory, at + 8, 2));
        entry.method = static_cast<uint16_t>(little(directory, at + 10, 2));
        entry.crc = little(directory, at + 16, 4);
        entry.compressed = little(directory, at + 20, 4);
        entry.size = little(directory, at + 24, 4);
        const size_t nameSize = little(directory, at + 28, 2);
        const size_t skip = little(directory, at + 30, 2) + little(directory, at + 32, 2);
        entry.offset = little(directory, at + 42, 4);
        if (at + CENTRAL_SIZE + nameSize > directory.size())
            throw std::runtime_error("corrupt archive");
        entry.name = directory.substr(at + CENTRAL_SIZE, nameSize);
        at += CENTRAL_SIZE + nameSize + skip;
        result.push_back(std::move(entry));
    }
    return result;
}

/**
 * Where an entry goes under `directory`. Refuses names that would leave it:
 * absolute ones, drive letters, `..` and paths through an existing link.
 */
inline stdfs::path destination(const stdfs::path& directory, std::string name) {
    std::replace(name.begin(), name.end(), '\\', '/');
    const auto unsafe = [&name] { return std::runtime_error("unsafe entry name: " + name); };
    if (name.empty() || name.front() == '/' || name.find('\0') != std::string::npos) throw unsafe();

    stdfs::path result = directory;
    std::istringstream parts(name);
    for (std::string part; std::getline(parts, part, '/');) {
        if (part.empty() || part == ".") continue;
#ifdef _WIN32
        // Windows drops trailing dots and spaces, which turns ".. " into ".."
        if (part.find(':') != std::string::npos || part.back() == '.' || part.back() == ' ')
            throw unsafe();
#endif
        if (part == "..") throw unsafe();
        result /= toPath(part);
        if (fsys::isLink(result)) throw unsafe();
    }
    return result;
}

inline void extractEntry(std::istream& in, const Entry& entry, const stdfs::path& target) {
    if (entry.flags & FLAG_ENCRYPTED)
        throw std::runtime_error("encrypted entries are not supported: " + entry.name);
    if (entry.method != STORED && entry.method != DEFLATED)
        throw std::runtime_error("unsupported compression in " + entry.name);

    const std::string local = readAt(in, entry.offset, LOCAL_SIZE);
    if (little(local, 0, 4) != LOCAL_SIGNATURE) throw std::runtime_error("corrupt archive");
    in.seekg(static_cast<std::streamoff>(
        static_cast<uint64_t>(entry.offset) + LOCAL_SIZE + little(local, 26, 2) + little(local, 28, 2)));

    fsys::AtomicFile out(target);
    Totals totals;
    if (entry.method == DEFLATED) {
        totals = inflateStream(in, out.stream(), RAW, entry.compressed, entry.size);
    } else {
        std::vector<unsigned char> buffer(CHUNK_SIZE);
        while (totals.written < entry.compressed) {
            const size_t got = readChunk(in, buffer, entry.compressed - totals.written);
            if (got == 0) break;
            totals.crc = crc32(totals.crc, buffer.data(), static_cast<uInt>(got));
            writeChunk(out.stream(), buffer.data(), got);
            totals.written += got;
        }
    }
    if (totals.written != entry.size || totals.crc != entry.crc)
        throw std::runtime_error("checksum mismatch in " + entry.name);
    out.commit();
}

/** Checks every name before writing anything, then extracts. */
inline std::shared_ptr<RhoArray> extract(const stdfs::path& archive, const stdfs::path& directory,
                                         bool overwrite) {
    std::ifstream in = openInput(archive);
    const std::vector<Entry> contents = entries(in);
    std::vector<stdfs::path> targets;
    for (const auto& entry : contents) {
        targets.push_back(destination(directory, entry.name));
        const bool isDirectory = !entry.name.empty() && entry.name.back() == '/';
        if (!overwrite && !isDirectory && fsys::present(targets.back()))
            throw std::runtime_error(pathText(targets.back()) + " already exists");
    }

    auto written = std::make_shared<RhoArray>();
    for (size_t i = 0; i < contents.size(); ++i) {
        const bool isDirectory = contents[i].name.back() == '/';
        const stdfs::path folder = isDirectory ? targets[i] : targets[i].parent_path();
        if (!folder.empty()) stdfs::create_directories(folder);
        if (isDirectory) continue;
        extractEntry(in, contents[i], targets[i]);
        written->push(pathText(targets[i]));
    }
    return written;
}

inline std::shared_ptr<RhoArray> list(const stdfs::path& archive) {
    std::ifstream in = openInput(archive);
    auto names = std::make_shared<RhoArray>();
    for (const auto& entry : entries(in)) names->push(entry.name);
    return names;
}

}  // namespace zip

inline void registerZipModule(
    std::unordered_map<std::string,
        std::unordered_map<std::string, BuiltinFunc>>& modules_)
{
    using Args = const std::vector<RhoValue>&;
    using Body = RhoValue (*)(Args, SourceLocation);

    const auto add = [&modules_](const char* name, size_t least, size_t most, Body body) {
        const std::string full = std::string("zip.") + name;
        modules_["zip"][name] = [full, least, most, body](Args args, SourceLocation loc) -> RhoValue {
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

    add("create", 2, 2, [](Args args, SourceLocation loc) -> RhoValue {
        std::vector<std::filesystem::path> inputs;
        if (const auto* array = std::get_if<std::shared_ptr<RhoArray>>(&args[1])) {
            const std::vector<RhoValue> values((*array)->begin(), (*array)->end());
            for (size_t i = 0; i < values.size(); ++i)
                inputs.push_back(fsys::path(values, i, "input", loc));
        } else {
            inputs.push_back(fsys::path(args, 1, "input", loc));
        }
        return zip::create(fsys::path(args, 0, "archive", loc), inputs);
    });
    add("list", 1, 1, [](Args args, SourceLocation loc) -> RhoValue {
        return zip::list(fsys::path(args, 0, "archive", loc));
    });
    add("extract", 2, 3, [](Args args, SourceLocation loc) -> RhoValue {
        return zip::extract(fsys::path(args, 0, "archive", loc),
                            fsys::path(args, 1, "directory", loc),
                            fsys::flag(args, 2, "overwrite", loc));
    });
    add("gzip", 2, 2, [](Args args, SourceLocation loc) -> RhoValue {
        zip::gzip(fsys::path(args, 0, "source", loc), fsys::path(args, 1, "destination", loc));
        return true;
    });
    add("gunzip", 2, 2, [](Args args, SourceLocation loc) -> RhoValue {
        zip::gunzip(fsys::path(args, 0, "source", loc), fsys::path(args, 1, "destination", loc));
        return true;
    });
}

#endif  // RHODESIA_ZIP_MODULE_HPP
