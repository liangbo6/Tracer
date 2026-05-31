// virtual_memory.h — Paged virtual memory with SMC (self-modifying code) tracking.
//
// Maps regions in page-sized (4096-byte) units. Each Page tracks:
//   code_page: whether this page contains executable code
//   dirty: set when Write() modifies a code page's data
//
// Two SMC detection paths:
//   1. memcmp in ExecutionEngine (primary) — compares cached code bytes byte-by-byte
//   2. Page-dirty (secondary) — MarkCodePage/IsPageDirty track which pages changed
//
// Read/Write are template methods that handle arbitrary-sized values.
// Write() marks code pages as dirty for SMC detection.

#pragma once
#include <cstdint>
#include <vector>
#include <unordered_map>

class VirtualMemory {
public:
    VirtualMemory() = default;
    ~VirtualMemory() = default;

    // Map a data region into the virtual address space (page-aligned copy)
    void MapRegion(uint64_t base_addr, const uint8_t* data, size_t size);

    // Read a value from virtual memory (returns T{} if page not mapped)
    template<typename T>
    T Read(uint64_t addr) const {
        const auto* page = GetPage(addr);
        if (!page) return T{};
        uint64_t offset = addr & 0xFFF;
        T val;
        std::memcpy(&val, page->data + offset, sizeof(T));
        return val;
    }

    // Write a value to virtual memory. Marks the page dirty if it's a code page.
    template<typename T>
    void Write(uint64_t addr, T value) {
        auto* page = GetOrCreatePage(addr);
        if (!page) return;
        uint64_t offset = addr & 0xFFF;
        std::memcpy(page->data + offset, &value, sizeof(T));
        if (page->code_page) {
            page->dirty = true;
        }
    }

    // Mark a page as containing executable code (for SMC tracking)
    void MarkCodePage(uint64_t addr);
    // Check if a code page has been written since last ClearDirty
    bool IsPageDirty(uint64_t addr) const;
    void ClearDirty(uint64_t addr);
    // Get all dirty page numbers for SMC invalidation
    std::vector<uint64_t> GetDirtyPages() const;

private:
    struct Page {
        uint8_t data[4096]{};
        bool code_page : 1;
        bool dirty : 1;
        Page() : data{}, code_page(false), dirty(false) {}
    };

    Page* GetOrCreatePage(uint64_t addr);
    const Page* GetPage(uint64_t addr) const;

    mutable std::unordered_map<uint64_t, Page> pages_;
};
