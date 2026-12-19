#include "record.h"

#include <algorithm>
#include <stdexcept>

namespace minimax::record {
using Error = std::runtime_error;

size_t max_width(const Schema& schema) {
    if (schema.empty()) throw Error("empty schema");
    size_t width = 0;
    for (const auto& col : schema) {
        if (col.max_bytes > page_size || width + col.width() > page_size - 8)
            throw Error("row too wide for a page");
        width += col.width();
    }
    return width;
}

Page empty_page() { return Page{'S','L','T','2'}; }

static bool legacy(const Page& page) {
    return std::equal(page.begin(), page.begin() + 4, "DATA");
}

static size_t offset(const Page& page, size_t slot) {
    return read_uint(page.data() + 6 + 2 * slot, 2);
}

size_t count(const Page& page, const Schema& schema) {
    if (legacy(page)) {
        const auto rows = read_uint(page.data() + 4, 4);
        if (rows > (page_size - 8) / max_width(schema)) throw Error("invalid legacy page");
        return rows;
    }
    const auto rows = read_uint(page.data() + 4, 2);
    if (!std::equal(page.begin(), page.begin() + 4, "SLT2") || 6 + 2 * rows > page_size)
        throw Error("invalid data page");
    if (rows && (offset(page, rows - 1) < 6 + 2 * rows || offset(page, rows - 1) >= page_size))
        throw Error("invalid free space");
    return rows;
}

bool append(Page& page, const Schema& schema, const Row& row) {
    if (legacy(page)) return false;
    if (row.size() != schema.size()) throw Error("wrong number of values");
    size_t bytes = 0;
    for (size_t i = 0; i < row.size(); ++i) {
        const auto& col = schema[i];
        if (col.is_int() ? !std::holds_alternative<int32_t>(row[i]) : !std::holds_alternative<std::string>(row[i]))
            throw Error("type mismatch for " + col.name);
        if (col.is_int()) bytes += 4;
        else {
            const auto size = std::get<std::string>(row[i]).size();
            if (size > col.max_bytes) throw Error("string too long for " + col.name);
            bytes += 2 + size;
        }
    }

    // 槽目录从页首向右增长，记录从页尾向左增长。
    const size_t rows = count(page, schema);
    const size_t end = rows ? offset(page, rows - 1) : page_size;
    if (6 + 2 * (rows + 1) + bytes > end) return false;
    auto* dest = page.data() + end - bytes;
    write_uint(page.data() + 6 + 2 * rows, end - bytes, 2);
    write_uint(page.data() + 4, rows + 1, 2);
    for (const auto& field : row) {
        if (auto number = std::get_if<int32_t>(&field)) {
            write_uint(dest, *number, 4);
            dest += 4;
        } else {
            const auto& text = std::get<std::string>(field);
            write_uint(dest, text.size(), 2);
            std::copy(text.begin(), text.end(), dest + 2);
            dest += 2 + text.size();
        }
    }
    return true;
}

Row decode(const Page& page, const Schema& schema, size_t slot) {
    const auto rows = count(page, schema);
    if (slot >= rows) throw Error("invalid row slot");
    const bool fixed = legacy(page);
    size_t pos, end;
    if (fixed) {
        const size_t width = max_width(schema);
        pos = 8 + slot * width;
        end = pos + width;
    } else {
        pos = offset(page, slot);
        end = slot ? offset(page, slot - 1) : page_size;
        if (pos < 6 + 2 * rows || pos >= end || end > page_size) throw Error("invalid slot offsets");
    }
    Row row;
    for (const auto& col : schema) {
        if (pos + (col.is_int() ? 4 : 2) > end) throw Error("truncated record");
        if (col.is_int()) {
            row.emplace_back(read_int(page.data() + pos));
            pos += 4;
        } else {
            const size_t size = read_uint(page.data() + pos, 2);
            if (size > col.max_bytes || pos + 2 + size > end) throw Error("invalid string length");
            row.emplace_back(std::string(reinterpret_cast<const char*>(page.data() + pos + 2), size));
            pos += fixed ? col.width() : 2 + size;
        }
    }
    if (pos != end) throw Error("invalid record length");
    return row;
}
}  // namespace minimax::record
