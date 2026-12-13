#include "buffer_pool.h"

#include <fstream>
#include <stdexcept>

namespace minimax {
namespace fs = std::filesystem;

uint32_t read_uint(const unsigned char* data, size_t bytes) {
    uint32_t value = 0;
    for (size_t i = 0; i < bytes; ++i)
        value |= uint32_t(data[i]) << (8 * i);
    return value;
}

int32_t read_int(const unsigned char* data) {
    const int64_t bits = read_uint(data, 4);
    return static_cast<int32_t>(bits > INT32_MAX ? bits - (1LL << 32) : bits);
}

void write_uint(unsigned char* data, uint32_t value, size_t bytes) {
    for (size_t i = 0; i < bytes; ++i)
        data[i] = static_cast<unsigned char>(value >> (8 * i));
}

void write_page(std::ostream& output, const Page& page) {
    if (!output.write(reinterpret_cast<const char*>(page.data()), page.size()))
        throw std::runtime_error("page write failed");
}

BufferPool::BufferPool(size_t capacity) : capacity_(capacity) {
    if (!capacity) throw std::runtime_error("buffer capacity must be positive");
}

Page BufferPool::read(const fs::path& path, size_t number) {
    Key key{path, number};
    auto found = frames_.find(key);
    if (found != frames_.end()) {
        ++stats_.hits;
        lru_.splice(lru_.begin(), lru_, found->second.position);
        return found->second.page;
    }
    ++stats_.misses;
    std::ifstream input(path, std::ios::binary);
    Page page;
    input.seekg(number * page_size);
    if (!input.read(reinterpret_cast<char*>(page.data()), page.size()))
        throw std::runtime_error("incomplete page or read failure: " + path.string());
    remember(key, page);
    return page;
}

void BufferPool::remember(const Key& key, const Page& page) {
    auto found = frames_.find(key);
    if (found != frames_.end()) {
        found->second.page = page;
        lru_.splice(lru_.begin(), lru_, found->second.position);
        return;
    }
    if (frames_.size() == capacity_) {
        frames_.erase(lru_.back());
        lru_.pop_back();
        ++stats_.evictions;
    }
    lru_.push_front(key);
    frames_.emplace(key, Frame{page, lru_.begin()});
}

void BufferPool::write(const fs::path& path, size_t number, const Page& page) {
    std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
    file.seekp(number * page_size);
    try {
        write_page(file, page);
        file.close();
        if (!file) throw std::runtime_error("cannot flush page");
    } catch (...) {
        invalidate(path);
        throw;
    }
    remember({path, number}, page);
}

void BufferPool::invalidate(const fs::path& path) {
    auto it = frames_.lower_bound({path, 0});
    while (it != frames_.end() && it->first.first == path) {
        lru_.erase(it->second.position);
        it = frames_.erase(it);
    }
}
}  // namespace minimax
