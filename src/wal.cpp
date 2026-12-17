#include "wal.h"
#include "storage.h"

#include <cerrno>
#include <fcntl.h>
#include <string_view>
#include <system_error>
#include <unistd.h>
#ifndef _WIN32
#include <sys/file.h>
#endif

namespace minimax::wal {
namespace fs = std::filesystem;
using Error = std::runtime_error;
#ifdef MINIMAX_TESTING
thread_local void (*on_stage)(Stage) = nullptr;
#endif

Lock::Lock(const fs::path& file, bool wait) {
#ifndef _WIN32
    fd_ = ::open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd_ < 0) throw std::system_error(errno, std::generic_category(), "open lock");
    while (::flock(fd_, LOCK_EX | (wait ? 0 : LOCK_NB)) < 0) {
        if (errno == EINTR) continue;
        const int error = errno;
        ::close(fd_);
        fd_ = -1;
        if (!wait && error == EWOULDBLOCK) return;
        throw std::system_error(error, std::generic_category(), "lock database");
    }
#else
    (void)file;
    (void)wait;
    throw Error("database locking requires Linux or WSL");
#endif
}

Lock::~Lock() {
    if (fd_ >= 0) ::close(fd_);
}

namespace {
void sync_path(const fs::path& path) {
#ifndef _WIN32
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) throw std::system_error(errno, std::generic_category(), path.string());
    const int result = ::fsync(fd);
    const int error = errno;
    ::close(fd);
    if (result < 0) throw std::system_error(error, std::generic_category(), path.string());
#else
    (void)path;
    throw Error("durable commits require Linux or WSL");
#endif
}

std::string read_file(const fs::path& file) {
    std::ifstream input(file, std::ios::binary);
    std::string bytes(fs::file_size(file), '\0');
    if (!input.read(bytes.data(), bytes.size())) throw Error("cannot read " + file.string());
    return bytes;
}

void write_file(const fs::path& file, std::string_view bytes) {
    std::ofstream output(file, std::ios::binary);
    output.write(bytes.data(), bytes.size());
    output.close();
    if (!output) throw Error("cannot write " + file.string());
    sync_path(file);
}

// WAL 包含完整的新版本目录及被修改表的提交后镜像，均用长度前缀编码。
uint32_t checksum(std::string_view bytes) {
    uint32_t hash = 2166136261u;
    for (unsigned char c : bytes) hash = (hash ^ c) * 16777619u;
    return hash;
}

void append_number(std::string& bytes, uint64_t n) {
    for (int i = 0; i < 8; ++i) {
        bytes.push_back(static_cast<char>(n & 255));
        n >>= 8;
    }
}

void append(std::string& bytes, std::string_view field) {
    append_number(bytes, field.size());
    bytes.append(field);
}

std::string_view take(std::string_view& input, uint64_t n) {
    if (n > input.size()) throw Error("truncated WAL");
    auto field = input.substr(0, n);
    input.remove_prefix(n);
    return field;
}

uint64_t number(std::string_view& input) {
    auto field = take(input, 8);
    uint64_t n = 0;
    for (int i = 7; i >= 0; --i) n = (n << 8) | static_cast<unsigned char>(field[i]);
    return n;
}

std::string_view field(std::string_view& input) {
    const auto size = number(input);
    return take(input, size);
}

Versions decode_versions(std::string_view input) {
    Versions versions;
    if (take(input, 4) != "MMV1") throw Error("invalid version catalog");
    while (!input.empty()) {
        const std::string name(field(input));
        auto version = number(input);
        if (identifier(name) != name || !version || !versions.emplace(name, version).second)
            throw Error("invalid version entry");
    }
    return versions;
}

// 先验证整个日志，再写任何数据页。所有替换都可以安全重做。
Versions replay(const fs::path& db, std::string_view input, const fs::path& work = {}) {
    const auto meta = db / ".minimax";
    if (take(input, 4) != "MMW1") throw Error("invalid WAL header");
    const auto hash = take(input, 4);
    const auto expected = read_uint(reinterpret_cast<const unsigned char*>(hash.data()), 4);
    if (checksum(input) != expected) throw Error("WAL checksum mismatch");
    auto catalog = field(input);
    auto versions = decode_versions(catalog);
    std::map<std::string, std::string_view> images;
    while (!input.empty()) {
        const std::string name(field(input));
        auto data = field(input);
        if (!versions.count(name) || data.empty() || data.size() % page_size ||
            !images.emplace(name, data).second) throw Error("invalid WAL table");
    }
    if (images.empty()) throw Error("empty WAL");
    Storage installed(db);
    for (const auto& [name, data] : images) {
        const auto table = db / (name + ".tbl");
        write_file(meta / "install", data);
        fs::rename(meta / "install", table);
        // 正常提交时复用事务中已经建好的索引。恢复时只信任表头，按需重建。
        for (const auto& index : installed.info(name).indexes) {
            const auto file = name + ".tbl." + index.name + ".idx";
            if (!work.empty() && fs::exists(work / file)) {
                sync_path(work / file);
                fs::rename(work / file, db / file);
            } else {
                fs::remove(db / file);
            }
        }
#ifdef MINIMAX_TESTING
        if (on_stage) on_stage(Stage::InstalledTable);
#endif
    }
    write_file(meta / "install", catalog);
    fs::rename(meta / "install", meta / "versions");
    sync_path(db);
    sync_path(meta);
    fs::remove(meta / "wal");
    sync_path(meta);
    return versions;
}
}  // namespace

Versions recover(const fs::path& db) {
    const auto meta = db / ".minimax";
    fs::remove(meta / "pending");
    if (fs::exists(meta / "wal")) return replay(db, read_file(meta / "wal"));
    if (!fs::exists(meta / "versions")) return {};
    return decode_versions(read_file(meta / "versions"));
}

void commit(const fs::path& db, const fs::path& work, const std::set<std::string>& writes,
            Versions current) {
    if (writes.empty()) return;
    const auto meta = db / ".minimax";
    for (const auto& name : writes)
        if (++current[name] == 0) throw Error("table version overflow");

    std::string catalog = "MMV1";
    for (const auto& [name, version] : current) {
        append(catalog, name);
        append_number(catalog, version);
    }
    std::string log = "MMW1";
    log.resize(8);  // 预留 4 字节校验和
    append(log, catalog);
    for (const auto& name : writes) {
        append(log, name);
        append(log, read_file(work / (name + ".tbl")));
    }
    auto hash = checksum(std::string_view(log).substr(8));
    write_uint(reinterpret_cast<unsigned char*>(log.data()) + 4, hash, 4);
    sync_path(db);
    write_file(meta / "pending", log);
#ifdef MINIMAX_TESTING
    if (on_stage) on_stage(Stage::BeforePublish);
#endif
    fs::rename(meta / "pending", meta / "wal");
    try {
        sync_path(meta);
#ifdef MINIMAX_TESTING
        if (on_stage) on_stage(Stage::Published);
#endif
        replay(db, log, work);
    } catch (const std::exception& error) {
        throw Error(std::string("WAL published; check commit outcome before retry: ") + error.what());
    }
}
}  // namespace minimax::wal
