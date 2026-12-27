#pragma once

#include <cstdint>
#include <optional>
#include <span>

namespace robot::chassis {
    /// P(x) = ax² + bx + c (W)，x = |原始电流码| / 1000。
    struct power_curve_t {
        float a, b, c;
        [[nodiscard]] float power(float x) const { return (a * x + b) * x + c; }
    };

    struct request_t {
        power_curve_t curve;
        float limit; // 正向原始码上限，负向对称
        float drive;
        float yaw = 0;
    };

    struct allocation_t {
        float yaw_scale;
        float drive_scale;
        float power_w;
    };

    /// 完整需求超预算时先求旋转份额，再固定旋转、缩放平移。合成后限幅并向零取整。
    /// outputs 与 requests 等长，仅成功时有效。power_w 为最终各轮控制码的预测总功率。
    [[nodiscard]] std::optional<allocation_t> solve_power(std::span<const request_t> requests,
                                                         float budget_w, std::span<int16_t> outputs);
}
