#pragma once
#include <cstdint>
#include <vector>
#include <string>

class PELoader {
public:
    PELoader();
    ~PELoader();

    bool Load(const char* path);
    bool LoadFromBuffer(const uint8_t* data, size_t size);

    uint64_t GetEntryPoint() const { return entry_point_; }
    uint64_t GetImageBase() const { return image_base_; }
    uint64_t GetActualBase() const { return actual_base_; }
    size_t GetMappedSize() const { return mapped_size_; }

    bool IsInRange(uint64_t va) const;
    const uint8_t* GetPointer(uint64_t va) const;

private:
    struct Range {
        uint64_t base;
        uint64_t end;
    };

    bool ParseHeaders(const uint8_t* data, size_t size);
    bool MapSections(const uint8_t* data, size_t size);
    bool ResolveImports(const uint8_t* data, size_t size);
    bool ApplyRelocations(const uint8_t* data, size_t size);

    uint8_t* mapped_base_;
    size_t mapped_size_;
    uint64_t image_base_;
    uint64_t actual_base_;
    uint64_t entry_point_;

    std::vector<Range> code_ranges_;
    std::vector<Range> all_ranges_;

    struct Section {
        uint32_t vaddr;
        uint32_t vsize;
        uint32_t roff;
        uint32_t rsize;
        uint32_t characteristics;
    };
    std::vector<Section> sections_;
};
