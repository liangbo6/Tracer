#include "loop_skipper.h"
#include "virtual_cpu.h"

LoopSkipper::LoopSkipper(size_t threshold)
    : threshold_(threshold), skipped_count_(0) {}

bool LoopSkipper::Check(VirtualCPU* cpu, uint64_t block_rip) {
    auto& count = counts_[block_rip];
    if (++count > threshold_) {
        cpu->rip = 0;
        skipped_count_++;
        return false;
    }
    return true;
}

void LoopSkipper::Reset() {
    counts_.clear();
    skipped_count_ = 0;
}
