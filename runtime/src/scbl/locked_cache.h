// (scbl-nx) The locked cache's users checked for sharing a buffer (locked_cache.cpp, SCBL_LC_CHECK=1).
#pragma once
#include <cstdint>
namespace lcache {
extern const bool g_check;
void note_load(uint32_t dst, uint32_t bytes);  // LCLoadDMABlocks into dst
void note_store(uint32_t src, uint32_t lr);  // LCStoreDMABlocks out of src
}  // namespace lcache
