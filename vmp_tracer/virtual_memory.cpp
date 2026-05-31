// virtual_memory.cpp — Paged virtual memory for SMC tracking and emulated memory access.

#include "virtual_memory.h"
#include <cstring>
#include <algorithm>

// Map a data region by copying it page-by-page into the virtual address space.
// Handles non-page-aligned base addresses by copying partial pages correctly.
void VirtualMemory::MapRegion(uint64_t base_addr, const uint8_t* data, size_t size) {
    uint64_t start_page = base_addr >> 12;
    uint64_t end_page = (base_addr + size + 4095) >> 12;
    for (uint64_t p = start_page; p < end_page; ++p) {
        auto& page = pages_[p];
        uint64_t page_start = p << 12;
        uint64_t dst_offset = (std::max)(page_start, base_addr) - page_start;
        uint64_t copy_size = (std::min)((page_start + 4096) - (base_addr + dst_offset), base_addr + size - (page_start + dst_offset));
        if (data && copy_size > 0) {
            uint64_t src_offset = (std::max)(page_start, base_addr) - base_addr;
            uint64_t dst_offset_page = page_start < base_addr ? 0 : (page_start - base_addr);
            std::memcpy(page.data + dst_offset_page, data + src_offset, copy_size);
        }
    }
}

void VirtualMemory::MarkCodePage(uint64_t addr) {
    uint64_t page_key = addr >> 12;
    pages_[page_key].code_page = true;
}

bool VirtualMemory::IsPageDirty(uint64_t addr) const {
    auto it = pages_.find(addr >> 12);
    return it != pages_.end() && it->second.dirty;
}

void VirtualMemory::ClearDirty(uint64_t addr) {
    auto it = pages_.find(addr >> 12);
    if (it != pages_.end()) {
        it->second.dirty = false;
    }
}

std::vector<uint64_t> VirtualMemory::GetDirtyPages() const {
    std::vector<uint64_t> dirty;
    for (auto& [key, page] : pages_) {
        if (page.dirty) {
            dirty.push_back(key);
        }
    }
    return dirty;
}

VirtualMemory::Page* VirtualMemory::GetOrCreatePage(uint64_t addr) {
    uint64_t page_key = addr >> 12;
    return &pages_[page_key];
}

const VirtualMemory::Page* VirtualMemory::GetPage(uint64_t addr) const {
    auto it = pages_.find(addr >> 12);
    return it != pages_.end() ? &it->second : nullptr;
}
