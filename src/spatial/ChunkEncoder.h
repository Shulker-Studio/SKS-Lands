#pragma once

#include <cstdint>

namespace sks::lands {

inline constexpr int32_t kDefaultGlobalAreaChunkThreshold = 4096;

// Floor division by 16 using arithmetic right shift (never truncating division).
[[nodiscard]] constexpr int32_t blockToChunk(int32_t coord) noexcept { return coord >> 4; }

[[nodiscard]] constexpr uint64_t encodeChunkKey(int32_t cx, int32_t cz) noexcept {
    return (static_cast<uint64_t>(static_cast<uint32_t>(cx)) << 32) | static_cast<uint32_t>(cz);
}

[[nodiscard]] constexpr int32_t decodeChunkX(uint64_t key) noexcept {
    return static_cast<int32_t>(static_cast<uint32_t>(key >> 32));
}

[[nodiscard]] constexpr int32_t decodeChunkZ(uint64_t key) noexcept {
    return static_cast<int32_t>(static_cast<uint32_t>(key & 0xFFFF'FFFFu));
}

[[nodiscard]] constexpr uint64_t encodeBlockChunkKey(int32_t blockX, int32_t blockZ) noexcept {
    return encodeChunkKey(blockToChunk(blockX), blockToChunk(blockZ));
}

} // namespace sks::lands
