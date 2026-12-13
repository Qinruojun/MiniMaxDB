#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <list>
#include <map>
#include <ostream>

namespace minimax {
constexpr size_t page_size = 4096;
using Page = std::array<unsigned char, page_size>;

uint32_t read_uint(const unsigned char* data, size_t bytes);
int32_t read_int(const unsigned char* data);
void write_uint(unsigned char* data, uint32_t value, size_t bytes);
void write_page(std::ostream& output, const Page& page);

struct CacheStats {
    size_t hits = 0;
    size_t misses = 0;
    size_t evictions = 0;
};

// 单进程、写穿缓存。调用者取得页副本，淘汰时不会留下悬空引用。
class BufferPool {
public:
    explicit BufferPool(size_t capacity = 64);
    BufferPool(const BufferPool&) = delete;
    BufferPool& operator=(const BufferPool&) = delete;
    Page read(const std::filesystem::path& path, size_t number);
    void write(const std::filesystem::path& path, size_t number, const Page& page);
    void invalidate(const std::filesystem::path& path);
    CacheStats stats() const { return stats_; }

private:
    using Key = std::pair<std::filesystem::path, size_t>;
    using Recency = std::list<Key>;
    struct Frame {
        Page page;
        Recency::iterator position;
    };
    void remember(const Key& key, const Page& page);
    size_t capacity_;
    CacheStats stats_;
    Recency lru_;
    std::map<Key, Frame> frames_;
};
}  // namespace minimax
