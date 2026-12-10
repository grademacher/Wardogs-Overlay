#pragma once
// Grenade and mortar indicator (design 2026-12-10): projectile kinds and the
// per-frame shapes carried on Frame.
#include <cstdint>
#include "core/Reader.h"

namespace Wardogs {
enum class ProjectileKind : std::uint8_t {Grenade,MortarShell};
// A projectile read this frame and judged active. fuse is NaN when the kind has none.
struct ActiveProjectile {std::uint64_t actor{};ProjectileKind kind{};Vector position{};float fuse{};};
// Predicted landing of a mortar shell; secondsLeft > 0.
struct ShellImpact {std::uint64_t actor{};Vector point{};double secondsLeft{};};
}
