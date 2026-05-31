// pe_loader.cpp — PE32+ loader for Windows x64 executables.
//
// Load pipeline:
//   ParseHeaders  → PE signature, section table, image size
//   MapSections   → VirtualAlloc at preferred base, copy section data
//   ResolveImports → LoadLibraryA + GetProcAddress for each import
//   ApplyRelocations → IMAGE_REL_BASED_DIR64 fixups if actual_base != image_base
//
// After loading, the PE is executable via direct pointer dereference
// (reinterpret_cast<const uint8_t*>(virtual_address)) because all sections
// are mapped with PAGE_EXECUTE_READWRITE.

#include "pe_loader.h"
#include <cstring>
#include <cstdio>
#include <algorithm>

#ifndef _WIN32
#error "PELoader requires Windows"
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>



PELoader::PELoader()
    : mapped_base_(nullptr), mapped_size_(0),
      image_base_(0), actual_base_(0), entry_point_(0) {}

PELoader::~PELoader() {
    if (mapped_base_) {
        VirtualFree(mapped_base_, 0, MEM_RELEASE);
    }
}

bool PELoader::Load(const char* path) {
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || !f) return false;
    fseek(f, 0, SEEK_END);
    long file_size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t* buf = new uint8_t[file_size];
    fread(buf, 1, file_size, f);
    fclose(f);
    bool ok = LoadFromBuffer(buf, file_size);
    delete[] buf;
    return ok;
}

bool PELoader::LoadFromBuffer(const uint8_t* data, size_t size) {
    if (!ParseHeaders(data, size)) return false;
    if (!MapSections(data, size)) return false;
    if (!ResolveImports(data, size)) return false;
    if (actual_base_ != image_base_) {
        if (!ApplyRelocations(data, size)) {
            printf("PELoader: relocation skipped (no .reloc section)\n");
        }
    }
    // Set per-section page protection — must be LAST because imports
    // and relocations write to the mapped image.
    if (!ApplySectionProtection()) return false;
    return true;
}

static uint32_t Read32(const uint8_t* data, size_t offset) {
    uint32_t val;
    memcpy(&val, data + offset, sizeof(val));
    return val;
}

static uint64_t Read64(const uint8_t* data, size_t offset) {
    uint64_t val;
    memcpy(&val, data + offset, sizeof(val));
    return val;
}

static uint16_t Read16(const uint8_t* data, size_t offset) {
    uint16_t val;
    memcpy(&val, data + offset, sizeof(val));
    return val;
}

bool PELoader::ParseHeaders(const uint8_t* data, size_t size) {
    if (size < 0x40) return false;
    uint32_t e_lfanew = Read32(data, 0x3C);
    if (e_lfanew + 4 >= size) return false;
    if (memcmp(data + e_lfanew, "PE\0\0", 4) != 0) return false;

    uint32_t fh = e_lfanew + 4;
    uint32_t oh = fh + 20;
    uint16_t magic = Read16(data, oh);
    if (magic != 0x20B) {
        printf("PELoader: only PE32+ supported (magic=%04X)\n", magic);
        return false;
    }

    entry_point_ = static_cast<uint64_t>(Read32(data, oh + 16));
    image_base_ = Read64(data, oh + 24);
    uint32_t size_of_image = Read32(data, oh + 56);
    uint32_t size_of_headers = Read32(data, oh + 60);
    (void)size_of_headers;

    uint16_t num_sections = Read16(data, fh + 2);
    uint16_t oh_size = Read16(data, fh + 16);

    // Collect sections
    uint32_t shdr = oh + oh_size;
    for (uint16_t i = 0; i < num_sections; ++i) {
        Section sec;
        memcpy(&sec.vaddr, data + shdr + 12, 4);
        memcpy(&sec.vsize, data + shdr + 8, 4);
        memcpy(&sec.rsize, data + shdr + 16, 4);
        memcpy(&sec.roff, data + shdr + 20, 4);
        memcpy(&sec.characteristics, data + shdr + 36, 4);

        uint32_t sec_end = sec.vaddr + (sec.vsize ? sec.vsize : sec.rsize);
        Range r = { image_base_ + sec.vaddr, image_base_ + sec_end };
        all_ranges_.push_back(r);

        if (sec.characteristics & 0x20) {
            code_ranges_.push_back(r);
        }

        sections_.push_back(sec);
        shdr += 40;
    }

    mapped_size_ = size_of_image;
    return true;
}

bool PELoader::MapSections(const uint8_t* data, size_t size) {
    // Try to allocate at preferred image base (PAGE_READWRITE — apply real
    // protection later via VirtualProtect per section characteristics).
    mapped_base_ = (uint8_t*)VirtualAlloc(
        (LPVOID)(intptr_t)image_base_,
        mapped_size_,
        MEM_RESERVE | MEM_COMMIT,
        PAGE_READWRITE
    );

    if (!mapped_base_) {
        // Fall back to any address
        mapped_base_ = (uint8_t*)VirtualAlloc(
            nullptr,
            mapped_size_,
            MEM_RESERVE | MEM_COMMIT,
            PAGE_READWRITE
        );
        if (!mapped_base_) return false;
    }

    // Map headers
    memcpy(mapped_base_, data, 0x1000);

    // Map each section
    for (const auto& sec : sections_) {
        if (sec.rsize == 0) continue;
        if (sec.roff + sec.rsize > size) continue;

        uint8_t* dest = mapped_base_ + sec.vaddr;
        size_t copy_size = std::min<size_t>(sec.rsize, sec.vsize);
        memcpy(dest, data + sec.roff, copy_size);
    }

    if (mapped_base_ == (uint8_t*)(intptr_t)image_base_) {
        actual_base_ = image_base_;
    } else {
        actual_base_ = (uint64_t)(intptr_t)mapped_base_;
    }

    printf("PELoader: mapped at 0x%llx (preferred 0x%llx)\n",
           (unsigned long long)actual_base_,
           (unsigned long long)image_base_);

    // Shift ranges to actual base
    uint64_t delta = actual_base_ - image_base_;
    if (delta != 0) {
        for (auto& r : all_ranges_) {
            r.base += delta;
            r.end += delta;
        }
        for (auto& r : code_ranges_) {
            r.base += delta;
            r.end += delta;
        }
        entry_point_ += delta;
    }

    return true;
}

bool PELoader::ResolveImports(const uint8_t* data, size_t size) {
    uint32_t e_lfanew = Read32(data, 0x3C);
    uint32_t fh = e_lfanew + 4;
    uint32_t oh = fh + 20;
    uint16_t oh_size = Read16(data, fh + 16);

    // Import directory: DataDirectory[1]
    uint32_t dd_offset = oh + 112 + 1 * 8;
    uint32_t import_rva = Read32(data, dd_offset);
    uint32_t import_size = Read32(data, dd_offset + 4);
    if (import_rva == 0) {
        printf("PELoader: no imports to resolve\n");
        return true;
    }

    uint64_t delta = actual_base_ - image_base_;

    // Find which section contains import table
    uint32_t import_file_off = 0;
    for (const auto& sec : sections_) {
        if (import_rva >= sec.vaddr && import_rva < sec.vaddr + sec.vsize) {
            import_file_off = sec.roff + (import_rva - sec.vaddr);
            break;
        }
    }
    if (import_file_off == 0) return false;

    size_t offset = import_file_off;
    while (offset + 20 <= size) {
        uint32_t oft_rva = Read32(data, offset);       // OriginalFirstThunk
        uint32_t ts      = Read32(data, offset + 4);   // TimeDateStamp
        uint32_t fwc     = Read32(data, offset + 8);   // ForwarderChain
        uint32_t name_rva = Read32(data, offset + 12); // Name
        uint32_t ft_rva  = Read32(data, offset + 16);  // FirstThunk

        if (oft_rva == 0 && name_rva == 0 && ft_rva == 0) break;

        // Use OriginalFirstThunk (ILT) or fall back to FirstThunk (IAT)
        uint32_t thunk_rva = oft_rva ? oft_rva : ft_rva;

        // Find DLL name
        uint32_t name_file_off = 0;
        for (const auto& sec : sections_) {
            if (name_rva >= sec.vaddr && name_rva < sec.vaddr + sec.vsize) {
                name_file_off = sec.roff + (name_rva - sec.vaddr);
                break;
            }
        }

        std::string dll_name;
        if (name_file_off) {
            const char* name_start = (const char*)data + name_file_off;
            dll_name = name_start;
        }

        if (dll_name.empty()) {
            offset += 20;
            continue;
        }

        HMODULE hMod = LoadLibraryA(dll_name.c_str());
        if (!hMod) {
            printf("PELoader: failed to load %s (error %u)\n",
                   dll_name.c_str(), GetLastError());
            offset += 20;
            continue;
        }

        uint32_t thunk_file_off = 0;
        for (const auto& sec : sections_) {
            if (thunk_rva >= sec.vaddr && thunk_rva < sec.vaddr + sec.vsize) {
                thunk_file_off = sec.roff + (thunk_rva - sec.vaddr);
                break;
            }
        }

        if (!thunk_file_off) {
            offset += 20;
            continue;
        }

        uint32_t thunk_idx = 0;
        while (true) {
            uint64_t entry = Read64(data, thunk_file_off + thunk_idx * 8);
            if (entry == 0) break;

            FARPROC func_addr = nullptr;
            std::string func_name;

            if (entry & 0x8000000000000000ULL) {
                uint16_t ordinal = entry & 0xFFFF;
                func_addr = GetProcAddress(hMod, (LPCSTR)(uintptr_t)ordinal);
                char buf[64];
                snprintf(buf, sizeof(buf), "ord_%u", ordinal);
                func_name = buf;
            } else {
                uint32_t import_name_file_off = 0;
                for (const auto& sec : sections_) {
                    if (entry >= sec.vaddr && entry < sec.vaddr + sec.vsize) {
                        import_name_file_off = sec.roff + (entry - sec.vaddr);
                        break;
                    }
                }
                if (import_name_file_off) {
                    func_name = (const char*)(data + import_name_file_off + 2);
                    func_addr = GetProcAddress(hMod, func_name.c_str());
                }
            }

            if (!func_addr) {
                printf("PELoader: failed to resolve %s!%s\n",
                       dll_name.c_str(), func_name.c_str());
                thunk_idx++;
                continue;
            }

            // Write resolved address to IAT in mapped memory
            // ft_rva is the RVA of the IAT for this DLL
            uint64_t iat_ptr = actual_base_ + ft_rva;
            *(uint64_t*)(iat_ptr + thunk_idx * 8) = (uint64_t)(intptr_t)func_addr;

            // Also write to ILT (OriginalFirstThunk) if different
            if (oft_rva && oft_rva != ft_rva) {
                uint64_t ilt_ptr = actual_base_ + oft_rva;
                *(uint64_t*)(ilt_ptr + thunk_idx * 8) = (uint64_t)(intptr_t)func_addr;
            }

            thunk_idx++;
        }

        offset += 20;
    }

    return true;
}

bool PELoader::ApplyRelocations(const uint8_t* data, size_t size) {
    uint64_t delta = actual_base_ - image_base_;
    if (delta == 0) return true;

    // Find .reloc in sections
    uint32_t reloc_rva = 0;
    uint32_t reloc_size = 0;
    for (const auto& sec : sections_) {
        if (sec.characteristics & 0x02000000) { // IMAGE_SCN_MEM_DISCARDABLE
            // .reloc is typically discardable
            // Instead, find by name
        }
    }

    // Find relocation directory
    uint32_t e_lfanew = Read32(data, 0x3C);
    uint32_t fh = e_lfanew + 4;
    uint32_t oh = fh + 20;
    uint16_t oh_size = Read16(data, fh + 16);

    // Base Relocation Directory: DataDirectory[5]
    uint32_t dd_offset = oh + 112 + 5 * 8;
    reloc_rva = Read32(data, dd_offset);
    reloc_size = Read32(data, dd_offset + 4);

    if (reloc_rva == 0) return false;

    uint32_t reloc_file_off = 0;
    for (const auto& sec : sections_) {
        if (reloc_rva >= sec.vaddr && reloc_rva < sec.vaddr + sec.vsize) {
            reloc_file_off = sec.roff + (reloc_rva - sec.vaddr);
            break;
        }
    }
    if (reloc_file_off == 0) return false;

    // For PE32+, relocations are IMAGE_REL_BASED_DIR64 (type 0xA)
    // Each relocation block: page RVA (4), block size (4), entries (2 bytes each)
    size_t reloc_offset = reloc_file_off;
    while (reloc_offset + 8 <= size) {
        uint32_t page_rva = Read32(data, reloc_offset);
        uint32_t block_size = Read32(data, reloc_offset + 4);
        if (page_rva == 0 || block_size == 0) break;

        uint32_t num_entries = (block_size - 8) / 2;
        for (uint32_t i = 0; i < num_entries; ++i) {
            uint16_t entry = Read16(data, reloc_offset + 8 + i * 2);
            uint16_t type = (entry >> 12) & 0xF;
            uint16_t off = entry & 0xFFF;

            if (type == 0) continue; // IMAGE_REL_BASED_ABSOLUTE

            uint64_t addr = actual_base_ + (uint64_t)page_rva + off;
            uint64_t* ptr = (uint64_t*)(intptr_t)addr;

            if (type == 0xA) { // IMAGE_REL_BASED_DIR64
                *ptr += delta;
            }
        }

        reloc_offset += block_size;
    }

    printf("PELoader: applied relocations (delta=0x%llx)\n",
           (unsigned long long)delta);
    return true;
}

// Convert PE section characteristics flags to Windows page protection.
// IMAGE_SCN_MEM_EXECUTE  = 0x20000000
// IMAGE_SCN_MEM_READ     = 0x40000000
// IMAGE_SCN_MEM_WRITE    = 0x80000000
static DWORD SectionProtection(uint32_t characteristics) {
    bool x = (characteristics & 0x20000000) != 0;
    bool r = (characteristics & 0x40000000) != 0;
    bool w = (characteristics & 0x80000000) != 0;

    if (x && r && w) return PAGE_EXECUTE_READWRITE;
    if (x && r)      return PAGE_EXECUTE_READ;
    if (x && w)      return PAGE_EXECUTE_READWRITE;  // executable + writable (SMC)
    if (x)           return PAGE_EXECUTE_READ;       // execute implies read
    if (r && w)      return PAGE_READWRITE;
    if (r)           return PAGE_READONLY;
    if (w)           return PAGE_READWRITE;
    return PAGE_READONLY;
}

bool PELoader::ApplySectionProtection() {
    for (const auto& sec : sections_) {
        if (sec.vsize == 0) continue;

        DWORD new_prot = SectionProtection(sec.characteristics);

        // VirtualProtect operates on page boundaries — round down/up.
        uint64_t addr = actual_base_ + sec.vaddr;
        uint64_t page_start = addr & ~0xFFFULL;
        uint64_t page_end   = (addr + sec.vsize + 0xFFFULL) & ~0xFFFULL;
        SIZE_T region_size  = page_end - page_start;

        DWORD old_prot;
        if (!VirtualProtect((LPVOID)(intptr_t)page_start, region_size, new_prot, &old_prot)) {
            printf("PELoader: VirtualProtect failed for section at 0x%llx (err=%u)\n",
                   (unsigned long long)actual_base_ + sec.vaddr, GetLastError());
            return false;
        }
    }
    return true;
}

bool PELoader::IsInRange(uint64_t va) const {
    for (const auto& r : all_ranges_) {
        if (va >= r.base && va < r.end) return true;
    }
    return false;
}

const uint8_t* PELoader::GetPointer(uint64_t va) const {
    if (!IsInRange(va)) return nullptr;
    uint64_t offset = va - actual_base_;
    return mapped_base_ + offset;
}
