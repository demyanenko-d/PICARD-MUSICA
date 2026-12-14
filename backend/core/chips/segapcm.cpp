// SPDX-License-Identifier: MIT
#include "core/chips/segapcm.h"

#include <cstring>

namespace soundsinth::chips {

void SegaPcm::init(uint32_t intf, ReadFn read, SizeFn size, void* ctx) {
    std::memset(ram_, 0xff, sizeof(ram_));
    std::memset(low_, 0, sizeof(low_));
    intf_       = intf;
    bank_shift_ = intf & 0xffu;
    read_       = read;
    size_       = size;
    ctx_        = ctx;
    rom_size_   = 0;
    set_masks(0x7ffff);
}

void SegaPcm::set_masks(uint32_t rmask) {
    rgn_mask_           = rmask;
    const uint32_t mask = (intf_ >> 16) != 0 ? intf_ >> 16 : 0x70u;
    bank_mask_          = mask & (rmask >> bank_shift_);
}

// Маски по длине образа: она известна, когда пришёл блок ПЗУ.
void SegaPcm::masks() {
    const uint32_t size = size_ != nullptr ? size_(ctx_) : 0u;
    if (size == 0 || size == rom_size_) return;
    rom_size_      = size;
    uint32_t rmask = 1;
    while (rmask < size) {
        rmask *= 2;
    }
    set_masks(rmask - 1u);
}

void SegaPcm::next(int32_t& l, int32_t& r) {
    masks();
    l = r = 0;
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        uint8_t* const regs = ram_ + 8u * ch;
        if ((regs[kChFlags] & kFlagStopped) != 0) continue;
        const uint32_t base = (regs[kChFlags] & bank_mask_) << bank_shift_;
        uint32_t addr       = (static_cast<uint32_t>(regs[kChPosHi]) << 16) | (static_cast<uint32_t>(regs[kChPosLo]) << 8) | low_[ch];
        const uint32_t loop = (static_cast<uint32_t>(regs[kChLoopHi]) << 16) | (static_cast<uint32_t>(regs[kChLoopLo]) << 8);
        const uint32_t end  = static_cast<uint8_t>(regs[kChEnd] + 1u);
        if ((addr >> 16) == end) {
            if ((regs[kChFlags] & kFlagNoLoop) != 0) {
                regs[kChFlags] |= kFlagStopped;
                low_[ch]        = 0;
                continue;
            }
            addr = loop;
        }
        const int32_t v  = static_cast<int32_t>(read_(ctx_, base + ((addr >> 8) & rgn_mask_))) - 0x80;
        l               += v * (regs[kChVolL] & 0x7f);
        r               += v * (regs[kChVolR] & 0x7f);
        addr             = (addr + regs[kChStep]) & 0xffffffu;
        regs[kChPosLo]   = static_cast<uint8_t>(addr >> 8);
        regs[kChPosHi]   = static_cast<uint8_t>(addr >> 16);
        low_[ch]         = static_cast<uint8_t>(addr);
    }
}

uint32_t SegaPcm::heard() const {
    uint32_t n = 0;
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        const uint8_t* const regs  = ram_ + 8u * ch;
        n                         += (regs[kChFlags] & kFlagStopped) == 0 && (regs[kChVolL] | regs[kChVolR]) != 0 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
