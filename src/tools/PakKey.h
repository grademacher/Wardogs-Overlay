#pragma once
// Pak AES key callback scanner (pure, testable).
//
// Unreal's pak encryption key is installed at runtime by a callback that
// materialises the 32-byte key with immediate stores. On MSVC-built shipping
// binaries this is a run of eight `mov dword ptr [reg+disp], imm32`
// instructions writing 32 contiguous bytes. This header decodes that exact
// shape out of a byte buffer (a copy of the module's executable section read
// over DMA) and returns every 32-byte key such a run builds. It touches no
// process memory itself: the caller supplies the bytes, so it is a pure
// function and unit-testable on a synthetic buffer.
//
// Robustness rules (the live buffer has unreadable, zero-filled holes and
// arbitrary code):
//   - every read is bounds-checked; a truncated instruction at the tail just
//     ends the decode, never reads past the span;
//   - a run needs all eight displacements of one contiguous 32-byte block,
//     same base register, consecutive in the byte stream; immediates may be
//     emitted in any displacement order (the compiler reorders), and the key
//     is concatenated in ascending displacement order, little-endian;
//   - results are de-duplicated by key bytes.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

namespace Wardogs::PakKey {

using Key = std::array<std::uint8_t, 32>;

struct Candidate {
    std::size_t offset;  // byte offset of the first instruction of the run
    Key key;
};

// One decoded `mov dword ptr [base+disp], imm32` (opcode C7 /0).
struct MovImm32 {
    bool ok = false;
    std::size_t length = 0;  // total instruction length in bytes
    int base = -1;           // base register 0..15 (REX.B extended), -1 if none
    std::int32_t disp = 0;
    std::uint32_t imm = 0;
};

// Decode a single mov-imm32-to-memory at data[at]. Returns ok=false for
// anything that is not that instruction, or that would read past the span.
inline MovImm32 DecodeMovImm32(std::span<const std::uint8_t> data, std::size_t at) {
    MovImm32 m;
    std::size_t j = at;
    const std::size_t n = data.size();
    std::uint8_t rexB = 0;
    // Optional REX prefix without the W bit (0x40..0x47). REX.W (0x48+) would
    // make the store 64-bit and is not the key-callback shape.
    if (j < n && data[j] >= 0x40 && data[j] <= 0x47) { rexB = data[j] & 0x01; ++j; }
    if (j >= n || data[j] != 0xC7) return m;  // not mov r/m32, imm32
    ++j;
    if (j >= n) return m;
    const std::uint8_t modrm = data[j++];
    const int mod = modrm >> 6, reg = (modrm >> 3) & 7, rm = modrm & 7;
    if (reg != 0) return m;   // opcode extension /0 only
    if (mod == 3) return m;   // register-direct, not a memory store
    int base = rm | (rexB << 3);
    bool ripRelative = false;
    bool sibDisp32 = false;
    if (rm == 4) {  // SIB byte follows
        if (j >= n) return m;
        const std::uint8_t sib = data[j++];
        const int index = (sib >> 3) & 7;
        if (index != 4) return m;  // reject scaled-index forms (not a flat base+disp)
        base = (sib & 7) | (rexB << 3);
        if (mod == 0 && (sib & 7) == 5) sibDisp32 = true;  // [disp32] / [base+disp32]
    } else if (mod == 0 && rm == 5) {
        ripRelative = true;  // [rip+disp32] — not a fixed base, skip
    }
    if (ripRelative) return m;
    std::int32_t disp = 0;
    if (mod == 1) {
        if (j >= n) return m;
        disp = static_cast<std::int8_t>(data[j++]);
    } else if (mod == 2 || sibDisp32) {
        if (j + 4 > n) return m;
        std::int32_t d; std::memcpy(&d, &data[j], 4); j += 4;
        disp = d;
    }
    if (j + 4 > n) return m;  // imm32
    std::uint32_t imm; std::memcpy(&imm, &data[j], 4); j += 4;
    m.ok = true; m.length = j - at; m.base = base; m.disp = disp; m.imm = imm;
    return m;
}

// Scan a byte buffer for key-callback runs. Caps the number of candidates to
// keep the output bounded regardless of input.
inline std::vector<Candidate> FindKeyCallbackCandidates(std::span<const std::uint8_t> data,
                                                        std::size_t maxCandidates = 200) {
    std::vector<Candidate> out;
    const std::size_t n = data.size();
    for (std::size_t i = 0; i < n; ++i) {
        const MovImm32 first = DecodeMovImm32(data, i);
        if (!first.ok) continue;
        // Gather up to eight consecutive same-base mov-imm32 stores.
        std::array<MovImm32, 8> run{};
        std::size_t count = 0, pos = i;
        while (count < 8) {
            const MovImm32 mv = DecodeMovImm32(data, pos);
            if (!mv.ok || mv.base != first.base) break;
            run[count++] = mv;
            pos += mv.length;
        }
        if (count < 8) continue;
        // The eight displacements must be a permutation of {d, d+4, ..., d+28}.
        std::int32_t minDisp = run[0].disp;
        for (std::size_t k = 1; k < 8; ++k) minDisp = std::min(minDisp, run[k].disp);
        std::array<bool, 8> seen{};
        std::array<std::uint32_t, 8> slot{};
        bool contiguous = true;
        for (std::size_t k = 0; k < 8; ++k) {
            const std::int64_t rel = std::int64_t(run[k].disp) - minDisp;
            if (rel < 0 || rel > 28 || rel % 4 != 0 || seen[rel / 4]) { contiguous = false; break; }
            seen[rel / 4] = true;
            slot[rel / 4] = run[k].imm;
        }
        if (!contiguous) continue;
        Key key{};
        for (std::size_t s = 0; s < 8; ++s) std::memcpy(&key[s * 4], &slot[s], 4);
        // De-duplicate by key bytes.
        bool dup = false;
        for (const auto& c : out) if (c.key == key) { dup = true; break; }
        if (dup) continue;
        out.push_back({i, key});
        if (out.size() >= maxCandidates) break;
    }
    return out;
}

// Format a key as the CUE4Parse-style 0x + 64 lowercase hex string.
inline std::string ToHex(const Key& key) {
    static const char* d = "0123456789abcdef";
    std::string s = "0x";
    for (std::uint8_t b : key) { s.push_back(d[b >> 4]); s.push_back(d[b & 0xF]); }
    return s;
}

}  // namespace Wardogs::PakKey
