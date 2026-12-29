#pragma once

#include "ll/api/service/Service.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace sks::lands {

struct LandSnapshot {
    int64_t     id = 0;
    std::string ownerId;
    std::string name;
    int32_t     priority = 0;
};

class ILandService : public ll::service::ServiceImpl<ILandService, 1> {
public:
    ~ILandService() override = default;

    // ===== Spatial queries (@threadsafe: internal std::shared_lock; never touches mPermCache or BDS Level) =====
    [[nodiscard]] virtual std::optional<LandSnapshot> getLandAt(
        int32_t dimId,
        int32_t x,
        int32_t y,
        int32_t z
    ) const = 0;
    [[nodiscard]] virtual std::optional<int64_t> getLandIdAt(
        int32_t dimId,
        int32_t x,
        int32_t y,
        int32_t z
    ) const = 0;
    [[nodiscard]] virtual std::optional<std::string> getOwnerIdAt(
        int32_t dimId,
        int32_t x,
        int32_t y,
        int32_t z
    ) const = 0;
    [[nodiscard]] virtual std::optional<std::string> getLandNameAt(
        int32_t dimId,
        int32_t x,
        int32_t y,
        int32_t z
    ) const = 0;

    // ===== Permission checks (@mainthread: must NOT be called from worker threads; flagBit accepts low 32 bits) =====
    [[nodiscard]] virtual bool canEditBlock(
        std::string_view playerXuid,
        int32_t          dimId,
        int32_t          x,
        int32_t          y,
        int32_t          z
    ) const = 0;
    [[nodiscard]] virtual bool canInteract(
        std::string_view playerXuid,
        int32_t          dimId,
        int32_t          x,
        int32_t          y,
        int32_t          z
    ) const = 0;
    [[nodiscard]] virtual bool hasFlagAt(
        std::string_view playerXuid,
        int32_t          dimId,
        int32_t          x,
        int32_t          y,
        int32_t          z,
        uint64_t         flagBit
    ) const = 0;
};

} // namespace sks::lands
