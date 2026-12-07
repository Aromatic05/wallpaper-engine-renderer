#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <Eigen/Dense>

namespace wallpaper
{

inline constexpr uint32_t kShadowCascadeCount = 3;
inline constexpr uint32_t kShadowAtlasSize    = 2048;

struct SceneShadowState {
    bool                          active { false };
    uint32_t                      atlas_size { kShadowAtlasSize };
    std::array<Eigen::Matrix4f, 3> cascade_vp {
        Eigen::Matrix4f::Identity(),
        Eigen::Matrix4f::Identity(),
        Eigen::Matrix4f::Identity(),
    };
    // 2x2 atlas layout: (offset_x, offset_y, scale_x, scale_y) in UV space [0, 1].
    std::array<Eigen::Vector4f, 3> atlas_transforms {
        Eigen::Vector4f { 0.0f, 0.0f, 0.5f, 0.5f },
        Eigen::Vector4f { 0.5f, 0.0f, 0.5f, 0.5f },
        Eigen::Vector4f { 0.0f, 0.5f, 0.5f, 0.5f },
    };
    bool            has_directional { false };
    Eigen::Vector3f directional_dir { 0.0f, -1.0f, 0.0f };
    Eigen::Vector3f directional_color { 0.0f, 0.0f, 0.0f };

    bool            has_spot { false };
    Eigen::Vector3f spot_pos { 0.0f, 0.0f, 0.0f };
    Eigen::Vector3f spot_dir { 0.0f, 0.0f, -1.0f };
    Eigen::Vector4f spot_color_radius { 0.0f, 0.0f, 0.0f, 1.0f };
    // (cosInner, cosOuter, exponent, hasCookie)
    Eigen::Vector4f spot_cone { 0.9396926f, 0.8660254f, 2.0f, 0.0f };
    Eigen::Matrix4f spot_vp { Eigen::Matrix4f::Identity() };
};

inline Eigen::Matrix4d BuildLightLookAt(const Eigen::Vector3d& eye,
                                        const Eigen::Vector3d& target,
                                        const Eigen::Vector3d& up_hint) {
    const Eigen::Vector3d f = (target - eye).normalized();
    const Eigen::Vector3d s = f.cross(up_hint).normalized();
    const Eigen::Vector3d u = s.cross(f);

    Eigen::Matrix4d m = Eigen::Matrix4d::Identity();
    m(0, 0) = s.x();  m(0, 1) = s.y();  m(0, 2) = s.z();  m(0, 3) = -s.dot(eye);
    m(1, 0) = u.x();  m(1, 1) = u.y();  m(1, 2) = u.z();  m(1, 3) = -u.dot(eye);
    m(2, 0) = -f.x(); m(2, 1) = -f.y(); m(2, 2) = -f.z(); m(2, 3) = f.dot(eye);
    return m;
}

// Vulkan clip-space orthographic projection (x, y in [-1, 1], z in [0, 1]).
inline Eigen::Matrix4d BuildVulkanOrtho(double left, double right, double bottom, double top,
                                        double near_z, double far_z) {
    Eigen::Matrix4d m = Eigen::Matrix4d::Zero();
    const double    rl = right - left;
    const double    tb = top - bottom;
    const double    fn = far_z - near_z;
    m(0, 0)            = 2.0 / rl;
    m(1, 1)            = 2.0 / tb;
    m(2, 2)            = -1.0 / fn;
    m(0, 3)            = -(right + left) / rl;
    m(1, 3)            = -(top + bottom) / tb;
    m(2, 3)            = -near_z / fn;
    m(3, 3)            = 1.0;
    return m;
}

inline Eigen::Matrix4f ComputeSpotLightViewProjection(const Eigen::Vector3f& pos,
                                                      const Eigen::Vector3f& dir,
                                                      float                  outer_cone_deg,
                                                      float                  radius) {
    const Eigen::Vector3d eye = pos.cast<double>();
    Eigen::Vector3d       fwd = dir.cast<double>();
    if (fwd.norm() <= 1e-6) fwd = { 0.0, 0.0, -1.0 };
    else fwd.normalize();
    const Eigen::Vector3d up =
        std::abs(fwd.y()) < 0.99 ? Eigen::Vector3d::UnitY() : Eigen::Vector3d::UnitX();
    const Eigen::Matrix4d view = BuildLightLookAt(eye, eye + fwd, up);

    const double fov_rad = std::clamp(static_cast<double>(outer_cone_deg) * 2.0, 5.0, 170.0) *
                           (std::numbers::pi / 180.0);
    const double f      = 1.0 / std::tan(fov_rad * 0.5);
    const double near_z = 0.1;
    const double far_z  = std::max(near_z + 1.0, static_cast<double>(radius));

    Eigen::Matrix4d proj = Eigen::Matrix4d::Zero();
    proj(0, 0)           = f;
    proj(1, 1)           = f;
    proj(2, 2)           = far_z / (near_z - far_z);
    proj(2, 3)           = (near_z * far_z) / (near_z - far_z);
    proj(3, 2)           = -1.0;
    return (proj * view).cast<float>();
}

inline std::array<Eigen::Matrix4f, kShadowCascadeCount> ComputeDirectionalShadowCascades(
    const Eigen::Matrix4d&      cam_view,
    const Eigen::Matrix4d&      cam_proj,
    const Eigen::Vector3f&      light_dir,
    const std::array<float, 3>& cascade_distances,
    uint32_t                    tile_resolution = kShadowAtlasSize / 2) {
    std::array<Eigen::Matrix4f, kShadowCascadeCount> result;

    Eigen::Vector3d ldir = light_dir.cast<double>();
    if (ldir.norm() <= 1e-6) ldir = { 0.0, -1.0, 0.0 };
    else ldir.normalize();
    const Eigen::Vector3d light_up =
        std::abs(ldir.y()) < 0.99 ? Eigen::Vector3d::UnitY() : Eigen::Vector3d::UnitX();

    const Eigen::Matrix4d inv_view =
        std::abs(cam_view.determinant()) > 1e-9 ? Eigen::Matrix4d(cam_view.inverse())
                                                : Eigen::Matrix4d(Eigen::Matrix4d::Identity());
    const Eigen::Vector3d cam_pos     = inv_view.block<3, 1>(0, 3);
    const Eigen::Vector3d cam_right   = inv_view.block<3, 1>(0, 0).normalized();
    const Eigen::Vector3d cam_up      = inv_view.block<3, 1>(0, 1).normalized();
    const Eigen::Vector3d cam_forward = -inv_view.block<3, 1>(0, 2).normalized();

    const bool   is_perspective = std::abs(cam_proj(3, 2)) > 1e-6;
    const double tan_half_fovx =
        std::abs(cam_proj(0, 0)) > 1e-6 ? std::min(10.0, 1.0 / std::abs(cam_proj(0, 0))) : 1.0;
    const double tan_half_fovy =
        std::abs(cam_proj(1, 1)) > 1e-6 ? std::min(10.0, 1.0 / std::abs(cam_proj(1, 1))) : 1.0;

    double prev_split = 0.05;
    for (uint32_t c = 0; c < kShadowCascadeCount; ++c) {
        const double next_split =
            std::max(prev_split + 0.5, static_cast<double>(cascade_distances[c]));

        std::array<Eigen::Vector3d, 8> corners;
        const std::array<double, 2>    zs { prev_split, next_split };
        int                            idx = 0;
        for (double z : zs) {
            const double half_w = is_perspective ? (z * tan_half_fovx) : tan_half_fovx;
            const double half_h = is_perspective ? (z * tan_half_fovy) : tan_half_fovy;
            const Eigen::Vector3d slice_center = cam_pos + cam_forward * z;
            for (double sy : { -1.0, 1.0 }) {
                for (double sx : { -1.0, 1.0 }) {
                    corners[idx++] =
                        slice_center + cam_right * (sx * half_w) + cam_up * (sy * half_h);
                }
            }
        }

        Eigen::Vector3d center = Eigen::Vector3d::Zero();
        for (const auto& pt : corners) center += pt;
        center /= 8.0;

        double radius = 1.0;
        for (const auto& pt : corners) {
            radius = std::max(radius, (pt - center).norm());
        }
        radius = std::ceil(radius * 16.0) / 16.0;

        // Texel-grid snapping to prevent shimmering when the camera moves.
        const double          texel_size = (2.0 * radius) / std::max(1u, tile_resolution);
        const Eigen::Matrix4d temp_view  = BuildLightLookAt(center - ldir * (radius * 2.0), center, light_up);
        const Eigen::Vector3d center_ls  = (temp_view * Eigen::Vector4d(center.x(), center.y(), center.z(), 1.0)).head<3>();
        const double          snap_x     = std::floor(center_ls.x() / texel_size) * texel_size - center_ls.x();
        const double          snap_y     = std::floor(center_ls.y() / texel_size) * texel_size - center_ls.y();
        const Eigen::Vector3d ls_right   = temp_view.block<1, 3>(0, 0).transpose();
        const Eigen::Vector3d ls_up      = temp_view.block<1, 3>(1, 0).transpose();
        const Eigen::Vector3d snapped_center = center + ls_right * snap_x + ls_up * snap_y;

        const Eigen::Matrix4d light_view =
            BuildLightLookAt(snapped_center - ldir * (radius * 2.0), snapped_center, light_up);
        const Eigen::Matrix4d light_proj =
            BuildVulkanOrtho(-radius, radius, -radius, radius, 0.0, 4.0 * radius);
        result[c] = (light_proj * light_view).cast<float>();

        prev_split = next_split;
    }

    return result;
}

} // namespace wallpaper
