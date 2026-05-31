// pe_loader.h — PE32+ loader: maps sections, resolves imports, applies relocations.
//
// Loads a PE64 executable file into memory via VirtualAlloc.
// Handles:
//   - Section mapping (PAGE_EXECUTE_READWRITE)
//   - Import resolution (LoadLibraryA + GetProcAddress)
//   - Base relocation (IMAGE_REL_BASED_DIR64)
//   - Code range tracking (for SMC and NativeBridge boundaries)
//
// Preferred base address is attempted first; falls back to any available address
// if the preferred base is occupied (ASLR relocation).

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
    uint64_t image_base_;       // Preferred base from PE header
    uint64_t actual_base_;      // Actual base after VirtualAlloc (may differ)
    uint64_t entry_point_;      // Entry point VA (adjusted for actual_base)

    std::vector<Range> code_ranges_;  // Executable sections (characteristics & 0x20)
    std::vector<Range> all_ranges_;   // All sections

    struct Section {
        uint32_t vaddr;         // Virtual address (RVA)
        uint32_t vsize;         // Virtual size
        uint32_t roff;          // Raw offset in file
        uint32_t rsize;         // Raw size in file
        uint32_t characteristics;
    };
    std::vector<Section> sections_;
};
