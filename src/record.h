#pragma once

#include "storage.h"

namespace minimax::record {
size_t max_width(const Schema& schema);
Page empty_page();
size_t count(const Page& page, const Schema& schema);
bool append(Page& page, const Schema& schema, const Row& row);
Row decode(const Page& page, const Schema& schema, size_t slot);
}  // namespace minimax::record
