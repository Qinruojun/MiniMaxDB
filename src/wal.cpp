#include "wal.h"
#include "storage.h"

#include <algorithm>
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

uint32_t checksum(std::string_view bytes, uint32_t hash = 2166136261u) {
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

// MMW2 的文件增量包含最终长度、校验和以及按页号递增的页后镜像。
// 对比时只保留两页，避免将整张表复制到日志缓冲区。
std::string delta(const fs::path& before, const fs::path& after) {
    const auto size = fs::file_size(after);
    const auto old_size = fs::exists(before) ? fs::file_size(before) : 0;
    std::ifstream current(after, std::ios::binary);
    std::ifstream old(before, std::ios::binary);
    std::string out;
    append_number(out, size);
    append_number(out, 0);
    uint32_t hash = 2166136261u;
    char page[page_size], prior[page_size];
    for (uint64_t offset = 0; offset < size; offset += page_size) {
        const auto n = std::min<uint64_t>(page_size, size - offset);
        if (!current.read(page, n)) throw Error("cannot read staged file");
        std::string_view bytes(page, n);
        hash = checksum(bytes, hash);
        if (old_size >= offset + n) {
            if (!old.read(prior, n)) throw Error("cannot read previous file");
            if (bytes == std::string_view(prior, n)) continue;
        }
        append_number(out, offset);
        out.append(bytes);
    }
    write_uint(reinterpret_cast<unsigned char*>(out.data()) + 8, hash, 4);
    return out;
}

struct Patch {
    uint64_t size;
    uint64_t hash;
    std::vector<std::pair<uint64_t, std::string_view>> pages;
};

Patch decode_patch(std::string_view input, bool table) {
    Patch patch{number(input), number(input), {}};
    if (!patch.size || patch.size > uint64_t(UINT32_MAX) * page_size ||
        (table && patch.size % page_size)) throw Error("invalid WAL file length");
    while (!input.empty()) {
        auto offset = number(input);
        if (offset >= patch.size || offset % page_size ||
            (!patch.pages.empty() && offset <= patch.pages.back().first))
            throw Error("invalid WAL page offset");
        patch.pages.emplace_back(offset, take(input, std::min<uint64_t>(page_size, patch.size - offset)));
    }
    return patch;
}

void install(const fs::path& target, const fs::path& staged, const fs::path& temp,
             const Patch& patch) {
    if (!staged.empty()) {
        // 正常提交直接发布已生成的新文件，无需再次复制全表。
        sync_path(staged);
        fs::rename(staged, target);
        return;
    }
    // 恢复既可基于旧文件，也可基于上次重放已经替换的新文件。
    fs::remove(temp);
    if (fs::exists(target)) fs::copy_file(target, temp);
    else std::ofstream(temp, std::ios::binary).close();
    fs::resize_file(temp, patch.size);
    std::fstream file(temp, std::ios::in | std::ios::out | std::ios::binary);
    for (const auto& [offset, data] : patch.pages) {
        file.seekp(offset);
        file.write(data.data(), data.size());
    }
    file.close();
    if (!file) throw Error("cannot apply WAL pages");
    std::ifstream input(temp, std::ios::binary);
    uint32_t hash = 2166136261u;
    char page[page_size];
    while (input.read(page, page_size) || input.gcount())
        hash = checksum(std::string_view(page, input.gcount()), hash);
    if (!input.eof() || hash != patch.hash) throw Error("recovered file checksum mismatch");
    sync_path(temp);
    fs::rename(temp, target);
}

struct Images {
    std::string_view legacy{};
    Patch data{}, rows{};
};

// 先验证整个日志，再写任何数据页。所有替换都可以安全重做。
Versions replay(const fs::path& db, std::string_view input, const fs::path& work = {}) {
    const auto meta = db / ".minimax";
    const auto magic = take(input, 4);
    if (magic != "MMW2" && magic != "MMW1") throw Error("invalid WAL header");
    const auto hash = take(input, 4);
    const auto expected = read_uint(reinterpret_cast<const unsigned char*>(hash.data()), 4);
    if (checksum(input) != expected) throw Error("WAL checksum mismatch");
    auto catalog = field(input);
    auto versions = decode_versions(catalog);
    std::map<std::string, Images> images;
    while (!input.empty()) {
        const std::string name(field(input));
        if (!versions.count(name) || images.count(name)) throw Error("invalid WAL table");
        auto& image = images[name];
        if (magic == "MMW1") {
            image.legacy = field(input);
            if (image.legacy.empty() || image.legacy.size() % page_size)
                throw Error("invalid legacy WAL table");
        } else {
            image.data = decode_patch(field(input), true);
            image.rows = decode_patch(field(input), false);
        }
    }
    if (images.empty()) throw Error("empty WAL");
    Storage installed(db);
    for (const auto& [name, data] : images) {
        const auto table = db / (name + ".tbl");
        if (!data.legacy.empty()) {
            write_file(meta / "install", data.legacy);
            fs::rename(meta / "install", table);
        } else {
            const auto staged = [&](const std::string& ext) {
                return work.empty() ? fs::path{} : work / (name + ext);
            };
            install(table, staged(".tbl"), meta / "install", data.data);
#ifdef MINIMAX_TESTING
            if (on_stage) on_stage(Stage::InstalledData);
#endif
            install(meta / (name + ".rows"), staged(".rows"), meta / "install", data.rows);
        }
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

uint64_t commit(const fs::path& db, const fs::path& work, const std::set<std::string>& writes,
            Versions current) {
    if (writes.empty()) return 0;
    const auto meta = db / ".minimax";
    for (const auto& name : writes)
        if (++current[name] == 0) throw Error("table version overflow");

    std::string catalog = "MMV1";
    for (const auto& [name, version] : current) {
        append(catalog, name);
        append_number(catalog, version);
    }
    std::string log = "MMW2";
    log.resize(8);  // 预留 4 字节校验和
    append(log, catalog);
    for (const auto& name : writes) {
        append(log, name);
        append(log, delta(db / (name + ".tbl"), work / (name + ".tbl")));
        append(log, delta(meta / (name + ".rows"), work / (name + ".rows")));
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
        return log.size();
    } catch (const std::exception& error) {
        throw Error(std::string("WAL published; check commit outcome before retry: ") + error.what());
    }
}
}  // namespace minimax::wal
