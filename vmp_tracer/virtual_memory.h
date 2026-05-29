#pragma once
#include <cstdint>
#include <vector>
#include <unordered_map>

class VirtualMemory {
public:
    VirtualMemory() = default;
    ~VirtualMemory() = default;

    void MapRegion(uint64_t base_addr, const uint8_t* data, size_t size);

    template<typename T>
    T Read(uint64_t addr) const {
        const auto* page = GetPage(addr);
        if (!page) return T{};
        uint64_t offset = addr & 0xFFF;
        T val;
        std::memcpy(&val, page->data + offset, sizeof(T));
        return val;
    }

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

    void MarkCodePage(uint64_t addr);
    bool IsPageDirty(uint64_t addr) const;
    void ClearDirty(uint64_t addr);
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
