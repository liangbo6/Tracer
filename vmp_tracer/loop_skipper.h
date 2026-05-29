#pragma once
#include <cstdint>
#include <unordered_map>

struct VirtualCPU;

class LoopSkipper {
public:
    explicit LoopSkipper(size_t threshold = 1000);

    bool Check(VirtualCPU* cpu, uint64_t block_rip);

    void Reset();
    size_t GetSkippedCount() const { return skipped_count_; }
    size_t GetThreshold() const { return threshold_; }

private:
    size_t threshold_;
    std::unordered_map<uint64_t, size_t> counts_;
    size_t skipped_count_;
};
