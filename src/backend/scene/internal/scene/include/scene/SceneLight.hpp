#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include <memory>
#include <Eigen/Dense>
#include "SceneNode.h"

namespace wallpaper
{

class SceneLight {
public:
    enum class Type {
        Point,
        Directional,
        Spot,
        Tube,
    };

    static Type ParseType(std::string_view name) {
        if (name == "directional") return Type::Directional;
        if (name == "spot") return Type::Spot;
        if (name == "tube") return Type::Tube;
        return Type::Point;
    }

    SceneLight(Eigen::Vector3f color, float radius, float intensity)
        : m_color(color), m_radius(radius), m_intensity(intensity) {
        m_premultiplied_color = m_color * m_intensity * m_radius * m_radius;
    }
    ~SceneLight() = default;

    Eigen::Vector3f color() const { return m_color; }
    float           radius() const { return m_radius; }
    float           intensity() const { return m_intensity; }
    Type            type() const { return m_type; }
    float           exponent() const { return m_exponent; }
    float           coneInnerDeg() const { return m_cone_inner_deg; }
    float           coneOuterDeg() const { return m_cone_outer_deg; }
    bool            castShadow() const { return m_cast_shadow; }
    const std::array<float, 3>& cascadeDistances() const { return m_cascade_distances; }
    float           lightSourceSize() const { return m_light_source_size; }
    const std::string& cookieTexture() const { return m_cookie_texture; }
    SceneNode*      node() const { return m_node.get(); }

    Eigen::Vector3f worldDirection() const {
        if (m_node == nullptr) return Eigen::Vector3f { 0.0f, -1.0f, 0.0f };
        m_node->UpdateTrans();
        const Eigen::Vector3d dir =
            m_node->ModelTrans().block<3, 3>(0, 0) * Eigen::Vector3d { 0.0, 0.0, -1.0 };
        const double len = dir.norm();
        if (len <= 1e-6) return Eigen::Vector3f { 0.0f, -1.0f, 0.0f };
        return (dir / len).cast<float>();
    }

    // g_LightsColorRadius stores the non-radius-premultiplied light color in rgb and the authored
    // radius in w. Derive that color from the constructor-time premultiplied payload so the model
    // and legacy 2D light uniforms stay numerically tied to the same parsed light energy.
    Eigen::Vector3f colorIntensity() const {
        const float radius_sq = m_radius * m_radius;
        if (radius_sq <= 1e-6f) return m_color * m_intensity;
        return m_premultiplied_color / radius_sq;
    }

    Eigen::Vector3f premultipliedColor() const { return m_premultiplied_color; }

    void setNode(std::shared_ptr<SceneNode> node) { m_node = node; }
    void setType(Type type) { m_type = type; }
    void setExponent(float exponent) { m_exponent = exponent; }
    void setConeAngles(float inner_deg, float outer_deg) {
        m_cone_inner_deg = inner_deg;
        m_cone_outer_deg = outer_deg;
    }
    void setCastShadow(bool cast_shadow) { m_cast_shadow = cast_shadow; }
    void setCascadeDistances(float d0, float d1, float d2) {
        m_cascade_distances = { d0, d1, d2 };
    }
    void setLightSourceSize(float size) { m_light_source_size = size; }
    void setCookieTexture(std::string cookie) { m_cookie_texture = std::move(cookie); }

private:
    Eigen::Vector3f m_color { Eigen::Vector3f::Zero() };
    float           m_radius { 0.0f };
    float           m_intensity { 1.0f };
    Type            m_type { Type::Point };
    float           m_exponent { 2.0f };
    float           m_cone_inner_deg { 20.0f };
    float           m_cone_outer_deg { 30.0f };
    bool            m_cast_shadow { false };
    std::array<float, 3> m_cascade_distances { 3.0f, 10.0f, 100.0f };
    float           m_light_source_size { 0.0f };
    std::string     m_cookie_texture;

    Eigen::Vector3f            m_premultiplied_color { Eigen::Vector3f::Zero() };
    std::shared_ptr<SceneNode> m_node { nullptr };
};
} // namespace wallpaper
