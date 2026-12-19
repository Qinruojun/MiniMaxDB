#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <string>

namespace minimax::wal {
using Versions = std::map<std::string, uint64_t>;

// 每次独立 open，保证同进程内的不同会话也互斥。
class Lock {
public:
    explicit Lock(const std::filesystem::path& file, bool wait = true);
    ~Lock();
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
    bool acquired() const { return fd_ >= 0; }
private:
    int fd_ = -1;
};

// 调用方须持有数据库锁。没有版本记录的旧表从版本 0 开始。
Versions recover(const std::filesystem::path& db);
uint64_t commit(const std::filesystem::path& db, const std::filesystem::path& work,
            const std::set<std::string>& writes, Versions current);

#ifdef MINIMAX_TESTING
enum class Stage { BeforePublish, Published, InstalledData, InstalledTable };
extern thread_local void (*on_stage)(Stage);
#endif
}  // namespace minimax::wal
