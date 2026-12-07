#include "backend/scene/internal/parser/WPSceneParser.hpp"
#include "backend/scene/internal/parser/WPShaderParser.hpp"
#include "backend/scene/internal/animation/WPPuppet.hpp"
#include "backend/scene/internal/interface/IImageParser.h"
#include "backend/scene/internal/scenescript/WPSceneScriptHost.hpp"
#include "backend/scene/internal/shader/WPShaderValueUpdater.hpp"
#include "backend/scene/internal/text/WPTextLayer.hpp"
#include "backend/scene/internal/SpecTexs.hpp"
#include "backend/scene/internal/engine/WESceneRenderPlanBuilder.hpp"
#include "backend/scene/internal/scene/include/scene/Scene.h"
#include "backend/scene/internal/scene/include/scene/SceneMaterial.h"
#include "backend/scene/internal/scene/include/scene/SceneMesh.h"
#include "backend/scene/internal/scene/include/scene/SceneNode.h"
#include "backend/scene/internal/scene/include/scene/SceneTextPrimitive.h"
#include "backend/scene/internal/scene/include/scene/SceneTexture.h"
#include "backend/scene/internal/wpscene/WPMaterial.h"
#include "backend/scene/internal/wpscene/WPTextObject.h"
#include "common/fs/include/fs/Fs.h"
#include "common/fs/include/fs/MemBinaryStream.h"
#include "common/fs/include/fs/VFS.h"
#include "host/audio/include/audio/SoundManager.h"
#include "render/vulkanrender/ClearPass.hpp"
#include "render/vulkanrender/CopyPass.hpp"
#include "render/vulkanrender/CustomShaderPass.hpp"
#include "render/vulkanrender/TextPass.hpp"
#include "rendergraph/RenderGraph.hpp"

#include <cassert>
#include <cmath>
#include <memory>
#include <span>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace
{

bool NearlyEqual(double lhs, double rhs) {
    return std::abs(lhs - rhs) <= 0.0001;
}

class MemoryFs final : public wallpaper::fs::Fs {
public:
    explicit MemoryFs(std::unordered_map<std::string, std::string> files)
        : m_files(std::move(files)) {}

    bool Contains(std::string_view path) const override {
        return m_files.count(std::string(path)) != 0;
    }

    std::shared_ptr<wallpaper::fs::IBinaryStream> Open(std::string_view path) override {
        const auto it = m_files.find(std::string(path));
        if (it == m_files.end()) return nullptr;
        return std::make_shared<wallpaper::fs::MemBinaryStream>(
            std::vector<uint8_t>(it->second.begin(), it->second.end()));
    }

    std::shared_ptr<wallpaper::fs::IBinaryStreamW> OpenW(std::string_view) override {
        return nullptr;
    }

private:
    std::unordered_map<std::string, std::string> m_files;
};

wallpaper::WPSceneScriptRegistration MakeScriptRegistration(
    int32_t object_id,
    std::string property_name,
    wallpaper::WPDynamicValue::Type value_type,
    wallpaper::WPDynamicValue base_value,
    std::string script,
    wallpaper::SceneNode* node) {
    wallpaper::WPSceneScriptRegistration registration;
    registration.object_id = object_id;
    registration.object_name = "MigratedLayer";
    registration.property_name = std::move(property_name);
    registration.node = node;
    registration.target_kind = wallpaper::WPSceneScriptTargetKind::Layer;
    registration.value_type = value_type;
    registration.base_value = std::move(base_value);
    registration.setting.value = registration.base_value;
    registration.setting.script = std::move(script);
    return registration;
}

const wallpaper::vulkan::TextPass::Desc* FindTextPass(
    wallpaper::rg::RenderGraph& graph,
    int32_t layer_id,
    const std::string& output) {
    for (auto id : graph.topologicalOrder()) {
        auto* pass = graph.getPass(id);
        if (auto* text = dynamic_cast<wallpaper::vulkan::TextPass*>(pass)) {
            if (text->desc().layer_id == layer_id && text->desc().output == output) {
                return &text->desc();
            }
        }
    }
    return nullptr;
}

const wallpaper::vulkan::ClearPass::Desc* FindClearPass(
    wallpaper::rg::RenderGraph& graph,
    const std::string& target) {
    for (auto id : graph.topologicalOrder()) {
        auto* pass = graph.getPass(id);
        if (auto* clear = dynamic_cast<wallpaper::vulkan::ClearPass*>(pass)) {
            if (clear->desc().target == target) {
                return &clear->desc();
            }
        }
    }
    return nullptr;
}

const wallpaper::vulkan::CustomShaderPass::Desc* FindCustomShaderPassByMaterial(
    wallpaper::rg::RenderGraph& graph,
    const std::string& material_name) {
    for (auto id : graph.topologicalOrder()) {
        auto* pass = graph.getPass(id);
        if (auto* shader = dynamic_cast<wallpaper::vulkan::CustomShaderPass*>(pass)) {
            const auto* material =
                shader->desc().node != nullptr && shader->desc().node->Mesh() != nullptr
                    ? shader->desc().node->Mesh()->Material()
                    : nullptr;
            if (material != nullptr && material->name == material_name) {
                return &shader->desc();
            }
        }
    }
    return nullptr;
}

const wallpaper::vulkan::CopyPass::Desc* FindCopyPass(wallpaper::rg::RenderGraph& graph,
                                                      const std::string& dst) {
    for (auto id : graph.topologicalOrder()) {
        auto* pass = graph.getPass(id);
        if (auto* copy = dynamic_cast<wallpaper::vulkan::CopyPass*>(pass)) {
            if (copy->desc().dst == dst) return &copy->desc();
        }
    }
    return nullptr;
}

size_t FindCopyPassIndex(wallpaper::rg::RenderGraph& graph, const std::string& dst) {
    const auto order = graph.topologicalOrder();
    for (size_t index = 0; index < order.size(); index++) {
        auto* pass = graph.getPass(order[index]);
        if (auto* copy = dynamic_cast<wallpaper::vulkan::CopyPass*>(pass)) {
            if (copy->desc().dst == dst) return index;
        }
    }
    return static_cast<size_t>(-1);
}

size_t FindCustomShaderPassIndexByMaterial(wallpaper::rg::RenderGraph& graph,
                                           const std::string& material_name) {
    const auto order = graph.topologicalOrder();
    for (size_t index = 0; index < order.size(); index++) {
        auto* pass = graph.getPass(order[index]);
        if (auto* shader = dynamic_cast<wallpaper::vulkan::CustomShaderPass*>(pass)) {
            const auto* material =
                shader->desc().node != nullptr && shader->desc().node->Mesh() != nullptr
                    ? shader->desc().node->Mesh()->Material()
                    : nullptr;
            if (material != nullptr && material->name == material_name) return index;
        }
    }
    return static_cast<size_t>(-1);
}

std::vector<std::string> TopologicalPassNames(wallpaper::rg::RenderGraph& graph) {
    std::vector<std::string> names;
    for (auto id : graph.topologicalOrder()) {
        auto* pass_node = graph.getPassNode(id);
        if (pass_node != nullptr) names.emplace_back(pass_node->name());
    }
    return names;
}

template<typename T>
void AppendLE(std::vector<uint8_t>& bytes, T value) {
    for (size_t i = 0; i < sizeof(T); i++) {
        bytes.push_back(static_cast<uint8_t>(
            (static_cast<std::make_unsigned_t<T>>(value) >> (8 * i)) & 0xFF));
    }
}

void AppendTexVersion(std::vector<uint8_t>& bytes, char prefix, int version) {
    bytes.push_back('T');
    bytes.push_back('E');
    bytes.push_back('X');
    bytes.push_back(static_cast<uint8_t>(prefix));
    bytes.push_back(static_cast<uint8_t>('0' + ((version / 1000) % 10)));
    bytes.push_back(static_cast<uint8_t>('0' + ((version / 100) % 10)));
    bytes.push_back(static_cast<uint8_t>('0' + ((version / 10) % 10)));
    bytes.push_back(static_cast<uint8_t>('0' + (version % 10)));
    bytes.push_back('\0');
}

std::string BuildMinimalTexAsset(std::array<uint8_t, 4> rgba) {
    std::vector<uint8_t> bytes;
    AppendTexVersion(bytes, 'V', 1);
    AppendTexVersion(bytes, 'I', 1);
    AppendLE<int32_t>(bytes, 0);
    AppendLE<uint32_t>(bytes, 0);
    AppendLE<int32_t>(bytes, 1);
    AppendLE<int32_t>(bytes, 1);
    AppendLE<int32_t>(bytes, 1);
    AppendLE<int32_t>(bytes, 1);
    AppendLE<int32_t>(bytes, 0);
    AppendTexVersion(bytes, 'B', 1);
    AppendLE<int32_t>(bytes, 1);
    AppendLE<int32_t>(bytes, 1);
    AppendLE<int32_t>(bytes, 1);
    AppendLE<int32_t>(bytes, 1);
    AppendLE<int32_t>(bytes, 4);
    bytes.insert(bytes.end(), rgba.begin(), rgba.end());
    return std::string(bytes.begin(), bytes.end());
}

} // namespace

int main() {
    {
        auto puppet = std::make_shared<wallpaper::WPPuppet>();
        puppet->bones.resize(1);
        puppet->bones[0].name = "root";
        puppet->bones[0].local_bind.pretranslate(Eigen::Vector3f(10.0f, 0.0f, 0.0f));

        wallpaper::WPPuppet::Animation animation;
        animation.id     = 1;
        animation.fps    = 30.0;
        animation.length = 2;
        animation.mode   = wallpaper::WPPuppet::PlayMode::Loop;
        animation.name   = "replace-base-pose";
        animation.bframes_array.resize(1);
        animation.bframes_array[0].frames.resize(2);
        for (auto& frame : animation.bframes_array[0].frames) {
            frame.position   = Eigen::Vector3f::Zero();
            frame.angle      = Eigen::Vector3f::Zero();
            frame.scale      = Eigen::Vector3f::Ones();
            frame.quaternion = Eigen::Quaterniond::Identity();
        }
        puppet->anims.push_back(animation);
        puppet->prepared();

        wallpaper::WPPuppetLayer puppet_layer(puppet);
        wallpaper::WPPuppetLayer::AnimationLayer runtime_layer;
        runtime_layer.id      = 1;
        runtime_layer.blend   = 1.0;
        runtime_layer.visible = true;
        puppet_layer.prepared(std::span<wallpaper::WPPuppetLayer::AnimationLayer>(&runtime_layer, 1));

        const auto skinning = puppet_layer.genFrame(0.0);
        assert(!skinning.empty());
        assert(NearlyEqual(skinning[0].translation().x(), 0.0));
        assert(NearlyEqual(skinning[0].translation().y(), 0.0));
        assert(NearlyEqual(skinning[0].translation().z(), 0.0));
    }

    {
        auto puppet = std::make_shared<wallpaper::WPPuppet>();
        puppet->bones.resize(1);
        puppet->bones[0].name = "root";
        puppet->bones[0].local_bind = Eigen::Affine3f::Identity();
        puppet->bones[0].local_bind.linear() =
            Eigen::DiagonalMatrix<float, 3>(2.0f, 3.0f, 1.0f).toDenseMatrix();
        puppet->prepared();

        wallpaper::WPPuppetLayer puppet_layer(puppet);
        std::array<wallpaper::WPPuppetLayer::AnimationLayer, 0> no_layers {};
        puppet_layer.prepared(std::span<wallpaper::WPPuppetLayer::AnimationLayer>(
            no_layers.data(), no_layers.size()));
        (void)puppet_layer.genFrame(0.0);

        const auto& bone_model = puppet->BoneModelTransform(0);
        assert(NearlyEqual(bone_model.linear()(0, 0), 2.0));
        assert(NearlyEqual(bone_model.linear()(1, 1), 3.0));
        assert(NearlyEqual(bone_model.linear()(2, 2), 1.0));
    }

    {
        wallpaper::fs::VFS vfs;
        wallpaper::WPShaderInfo shader_info;
        shader_info.combos["SHADER_PLACEHOLD"] = "1";
        std::array<wallpaper::WPShaderUnit, 2> units {
            wallpaper::WPShaderUnit {
                .stage = wallpaper::ShaderType::VERTEX,
                .src = R"(
                    attribute vec3 a_Position;
                    varying vec2 v_TexCoord;
                    void main() {
                        v_TexCoord = a_Position.xy;
                        gl_Position = vec4(a_Position, 1.0);
                    }
                )",
                .preprocess_info = {},
            },
            wallpaper::WPShaderUnit {
                .stage = wallpaper::ShaderType::FRAGMENT,
                .src = R"(
                    varying vec2 v_TexCoord;
                    uniform float u_BarCount;
                    void main() {
                        float frequency = floor(v_TexCoord.x * u_BarCount) / u_BarCount * 64.0;
                        uint barFreq1 = frequency % 64;
                        uint barFreq2 = (barFreq1 + 1) % 64;
                        float bar = step(v_TexCoord.y, float(barFreq2));
                        bool isLeftChannel = v_TexCoord.y < 0.49;
                        int masked = step(v_TexCoord.x, 0.5);
                        bar *= isLeftChannel;
                        gl_FragColor = vec4(bar + float(masked), float(barFreq1), 0.0, 1.0);
                    }
                )",
                .preprocess_info = {},
            },
        };
        std::vector<wallpaper::ShaderCode> codes;
        const bool compiled = wallpaper::WPShaderParser::CompileToSpv(
            "migrated-shader-compat",
            std::span<wallpaper::WPShaderUnit>(units.data(), units.size()),
            codes,
            vfs,
            &shader_info,
            std::span<const wallpaper::WPShaderTexInfo>());
        if (compiled) {
            assert(codes.size() == units.size());
        }
    }

    {
        wallpaper::fs::VFS vfs;
        wallpaper::WPShaderInfo shader_info;
        std::array<wallpaper::WPShaderUnit, 2> units {
            wallpaper::WPShaderUnit {
                .stage = wallpaper::ShaderType::VERTEX,
                .src = R"(
                    attribute vec3 a_Position;
                    void main() {
                        gl_Position = vec4(a_Position, 1.0);
                    }
                )",
                .preprocess_info = {},
            },
            wallpaper::WPShaderUnit {
                .stage = wallpaper::ShaderType::FRAGMENT,
                .src = R"(
                    #define M_PI_2 1.57079632679
                    void main() {
                        gl_FragColor = vec4(M_PI_2, 0.0, 0.0, 1.0);
                    }
                )",
                .preprocess_info = {},
            },
        };
        std::vector<wallpaper::ShaderCode> codes;
        assert(wallpaper::WPShaderParser::CompileToSpv("migrated-macro-redefine",
                                                       std::span<wallpaper::WPShaderUnit>(
                                                           units.data(), units.size()),
                                                       codes,
                                                       vfs,
                                                       &shader_info,
                                                       std::span<const wallpaper::WPShaderTexInfo>()));
        assert(codes.size() == units.size());
    }

    {
        wallpaper::wpscene::WPMaterial material;
        const bool parsed = material.FromJson(nlohmann::json {
            { "passes",
              nlohmann::json::array({
                  {
                      { "shader", "generic" },
                      { "textures", nlohmann::json::array({ nullptr }) },
                      { "usertextures",
                        nlohmann::json::array({
                            { { "name", "album_art" }, { "type", "project" } },
                        }) },
                      { "usershadervalues", { { "accent", "color1" } } },
                  },
              }) },
        });
        assert(parsed);
        assert(material.textures.size() == 1);
        assert(material.usertextures.size() == 1);
        assert(material.usertextures.front().name == "album_art");
        assert(material.usertextures.front().type == "project");
        assert(material.usershadervalues.at("accent") == "color1");

        wallpaper::SceneMaterial scene_material;
        scene_material.uniformAliases["color1"] = "g_Color1";
        wallpaper::SceneMaterial moved_material(std::move(scene_material));
        assert(moved_material.uniformAliases.at("color1") == "g_Color1");
    }

    {
        wallpaper::WPSceneParser parser;
        wallpaper::fs::VFS vfs;
        wallpaper::audio::SoundManager sound_manager;
        auto scene = parser.Parse("migrated-render-targets",
                                  R"({
                                      "camera": {
                                          "center": [0, 0, 0],
                                          "eye": [0, 0, 1],
                                          "up": [0, 1, 0]
                                      },
                                      "general": {
                                          "clearcolor": [0, 0, 0],
                                          "orthogonalprojection": {
                                              "width": 320,
                                              "height": 180
                                          },
                                          "zoom": 1
                                      },
                                      "objects": []
                                  })",
                                  vfs,
                                  sound_manager);
        assert(scene != nullptr);
        assert(scene->renderTargets.count(wallpaper::SpecTex_Default.data()) == 1);
        assert(scene->renderTargets.count("_rt_shadowAtlas") == 1);
        const auto& full_frame = scene->renderTargets.at(wallpaper::SpecTex_Default.data());
        assert(full_frame.width == 320);
        assert(full_frame.height == 180);
        assert(full_frame.mapWidth == 320);
        assert(full_frame.mapHeight == 180);
        const auto& shadow_atlas = scene->renderTargets.at("_rt_shadowAtlas");
        assert(shadow_atlas.withDepth);
        assert(shadow_atlas.allowReuse);
        assert(shadow_atlas.height == 180);
    }

    {
        // 3D directional cascaded shadows (_rt_shadowAtlas), spotlight cookie, #require LightingV1,
        // and shadow cascade render graph passes.
        wallpaper::WPSceneParser       parser;
        wallpaper::fs::VFS             vfs;
        wallpaper::audio::SoundManager sound_manager;
        auto scene = parser.Parse(
            "migrated-csm-shadows",
            R"({
                "camera": {
                    "center": [0, 0, 0],
                    "eye": [0, 0, 10],
                    "up": [0, 1, 0]
                },
                "general": {
                    "clearcolor": [0, 0, 0],
                    "orthogonalprojection": { "width": 320, "height": 180 },
                    "zoom": 1
                },
                "objects": [
                    {
                        "id": 10,
                        "name": "SunLight",
                        "light": "directional",
                        "origin": [0, 100, 0],
                        "angles": [0.785, 0, 0],
                        "scale": [1, 1, 1],
                        "color": [1, 0.95, 0.9],
                        "radius": 1000,
                        "intensity": 2.0,
                        "castshadow": true,
                        "cascadedistance0": 5.0,
                        "cascadedistance1": 25.0,
                        "cascadedistance2": 120.0
                    },
                    {
                        "id": 11,
                        "name": "FlashlightSpot",
                        "light": "spot",
                        "origin": [0, 10, 20],
                        "angles": [0, 0, 0],
                        "scale": [1, 1, 1],
                        "color": [0.8, 0.9, 1.0],
                        "radius": 500,
                        "intensity": 1.5,
                        "coneinner": 15.0,
                        "coneouter": 35.0,
                        "exponent": 3.0,
                        "cookie": "cookie/custom_spot"
                    }
                ]
            })",
            vfs,
            sound_manager);
        assert(scene != nullptr);
        assert(scene->lights.size() == 2);
        assert(scene->lights[0]->type() == wallpaper::SceneLight::Type::Directional);
        assert(scene->lights[0]->castShadow());
        assert(NearlyEqual(scene->lights[0]->cascadeDistances()[0], 5.0));
        assert(NearlyEqual(scene->lights[0]->cascadeDistances()[1], 25.0));
        assert(NearlyEqual(scene->lights[0]->cascadeDistances()[2], 120.0));
        assert(scene->lights[1]->type() == wallpaper::SceneLight::Type::Spot);
        assert(NearlyEqual(scene->lights[1]->coneInnerDeg(), 15.0));
        assert(NearlyEqual(scene->lights[1]->coneOuterDeg(), 35.0));
        assert(scene->lights[1]->cookieTexture() == "cookie/custom_spot");
        assert(scene->lightCookieTexture == "cookie/custom_spot");

        assert(scene->shadowState.active);
        const auto& atlas = scene->renderTargets.at("_rt_shadowAtlas");
        assert(atlas.width == static_cast<wallpaper::i32>(wallpaper::kShadowAtlasSize));
        assert(atlas.height == static_cast<wallpaper::i32>(wallpaper::kShadowAtlasSize));
        assert(atlas.withDepth);
        assert(atlas.depthCompare);

        // Verify cascade math produces finite, non-singular Vulkan ortho projections.
        const auto cam_view = wallpaper::BuildLightLookAt({ 0.0, 0.0, 10.0 }, { 0.0, 0.0, 0.0 }, { 0.0, 1.0, 0.0 });
        Eigen::Matrix4d cam_proj = Eigen::Matrix4d::Zero();
        cam_proj(0, 0) = 1.0;
        cam_proj(1, 1) = 1.0;
        cam_proj(2, 2) = -1.001;
        cam_proj(2, 3) = -0.1001;
        cam_proj(3, 2) = -1.0;
        const auto cascades = wallpaper::ComputeDirectionalShadowCascades(
            cam_view, cam_proj, { 0.0f, -1.0f, -0.5f }, { 5.0f, 25.0f, 120.0f });
        for (const auto& vp : cascades) {
            assert(vp.allFinite());
            assert(std::abs(vp.determinant()) > 1e-12f);
        }
        const auto spot_vp = wallpaper::ComputeSpotLightViewProjection(
            { 0.0f, 10.0f, 20.0f }, { 0.0f, 0.0f, -1.0f }, 35.0f, 500.0f);
        assert(spot_vp.allFinite());

        // Verify #require LightingV1 expands into PerformLighting_V1 with CSM & cookie support.
        wallpaper::WPShaderInfo shader_info;
        const std::string preprocessed = wallpaper::WPShaderParser::PreShaderSrc(
            vfs,
            "#require LightingV1\nvoid main() { gl_FragColor = vec4(1.0); }\n",
            &shader_info,
            {});
        assert(preprocessed.find("vec3 PerformLighting_V1(") != std::string::npos);
        assert(preprocessed.find("CalculateProjectedCoordsCascades") != std::string::npos);
        assert(preprocessed.find("PerformShadowMapping") != std::string::npos);
        assert(preprocessed.find("COOKIE_SAMPLER") != std::string::npos);

        // Verify shadow-casting node emits ClearPass + 3 shadow_cascade_0..2 passes before main.
        auto caster = std::make_shared<wallpaper::SceneNode>();
        caster->ID() = 99;
        caster->SetCastShadow(true);
        auto caster_mesh = std::make_shared<wallpaper::SceneMesh>();
        wallpaper::SceneMaterial caster_mat;
        caster_mat.customShader.shader = std::make_shared<wallpaper::SceneShader>();
        caster_mesh->AddMaterial(std::move(caster_mat));
        caster->AddMesh(caster_mesh);
        scene->sceneGraph->AppendChild(caster);

        auto graph = wallpaper::BuildWESceneRenderPlan(*scene);
        int  cascade_pass_count = 0;
        for (const auto id : graph->topologicalOrder()) {
            const auto* pass_node = graph->getPassNode(id);
            if (pass_node != nullptr && pass_node->name().rfind("shadow_cascade_", 0) == 0) {
                cascade_pass_count++;
            }
        }
        assert(cascade_pass_count == 3);
    }

    {
        wallpaper::WPSceneParser parser;
        wallpaper::fs::VFS vfs;
        assert(vfs.Mount(
            "/assets",
            std::make_unique<MemoryFs>(std::unordered_map<std::string, std::string> {
                { "/hidden_source.json",
                  R"({
                      "width": 32,
                      "height": 32,
                      "material": "materials/hidden_source.json"
                  })" },
                { "/visible_consumer.json",
                  R"({
                      "width": 32,
                      "height": 32,
                      "material": "materials/visible_consumer.json"
                  })" },
                { "/materials/hidden_source.json",
                  R"({
                      "passes": [
                          {
                              "shader": "linked_source_passthrough",
                              "textures": []
                          }
                      ]
                  })" },
                { "/materials/visible_consumer.json",
                  R"({
                      "passes": [
                          {
                              "shader": "linked_source_passthrough",
                              "textures": []
                          }
                      ]
                  })" },
                { "/shaders/linked_source_passthrough.vert",
                  R"(
                      attribute vec3 a_Position;
                      attribute vec2 a_TexCoord;
                      varying vec2 v_TexCoord;
                      void main() {
                          gl_Position = vec4(a_Position, 1.0);
                          v_TexCoord = a_TexCoord;
                      }
                  )" },
                { "/shaders/linked_source_passthrough.frag",
                  R"(
                      varying vec2 v_TexCoord;
                      uniform sampler2D g_Texture0;
                      void main() {
                          gl_FragColor = vec4(v_TexCoord, 0.0, 1.0);
                      }
                  )" },
            }),
            "linked-source-assets"));

        wallpaper::audio::SoundManager sound_manager;
        auto scene = parser.Parse("migrated-hidden-linked-source",
                                  R"({
                                      "camera": {
                                          "center": [0, 0, 0],
                                          "eye": [0, 0, 1],
                                          "up": [0, 1, 0]
                                      },
                                      "general": {
                                          "clearcolor": [0, 0, 0],
                                          "orthogonalprojection": {
                                              "width": 64,
                                              "height": 64
                                          },
                                          "zoom": 1
                                      },
                                      "objects": [
                                          {
                                              "id": 11,
                                              "name": "HiddenComposeSource",
                                              "visible": false,
                                              "image": "hidden_source.json",
                                              "origin": [16, 16, 0],
                                              "angles": [0, 0, 0],
                                              "scale": [1, 1, 1]
                                          },
                                          {
                                              "id": 12,
                                              "name": "VisibleConsumer",
                                              "visible": true,
                                              "image": "visible_consumer.json",
                                              "origin": [32, 32, 0],
                                              "angles": [0, 0, 0],
                                              "scale": [1, 1, 1],
                                              "instance": {
                                                  "textures": ["_rt_imageLayerComposite_11"]
                                              }
                                          }
                                      ]
                                  })",
                                  vfs,
                                  sound_manager);
        assert(scene != nullptr);
        assert(scene->offscreenDependencyLayerIds.count(11) == 1);
        assert(scene->layerNodes.count(11) == 1);
        assert(scene->GetLayerLocalVisibility(11) == false);
        assert(scene->objectRuntimeNodes.count(11) == 1);
        assert(!scene->objectRuntimeNodes.at(11).empty());
    }

    {
        wallpaper::WPSceneParser parser;
        wallpaper::fs::VFS vfs;
        assert(vfs.Mount(
            "/assets",
            std::make_unique<MemoryFs>(std::unordered_map<std::string, std::string> {
                { "/hidden_album_art.json",
                  R"({
                      "width": 16,
                      "height": 16,
                      "material": "materials/hidden_album_art.json"
                  })" },
                { "/thumbnail_consumer.json",
                  R"({
                      "width": 16,
                      "height": 16,
                      "material": "materials/thumbnail_consumer.json"
                  })" },
                { "/materials/hidden_album_art.json",
                  R"({
                      "passes": [
                          {
                              "shader": "thumbnail_passthrough",
                              "textures": ["fallback_cover"]
                          }
                      ]
                  })" },
                { "/materials/thumbnail_consumer.json",
                  R"({
                      "passes": [
                          {
                              "shader": "thumbnail_passthrough",
                              "textures": ["_rt_imageLayerComposite_21"],
                              "usertextures": [
                                  { "name": "$mediaThumbnail", "type": "system" }
                              ]
                          }
                      ]
                  })" },
                { "/materials/fallback_cover.tex",
                  BuildMinimalTexAsset({ 0x11, 0x22, 0x33, 0x44 }) },
                { "/shaders/thumbnail_passthrough.vert",
                  R"(
                      attribute vec3 a_Position;
                      attribute vec2 a_TexCoord;
                      varying vec2 v_TexCoord;
                      void main() {
                          gl_Position = vec4(a_Position, 1.0);
                          v_TexCoord = a_TexCoord;
                      }
                  )" },
                { "/shaders/thumbnail_passthrough.frag",
                  R"(
                      varying vec2 v_TexCoord;
                      uniform sampler2D g_Texture0;
                      void main() {
                          gl_FragColor = texture2D(g_Texture0, v_TexCoord);
                      }
                  )" },
            }),
            "media-thumbnail-assets"));

        wallpaper::audio::SoundManager sound_manager;
        auto scene = parser.Parse("migrated-media-thumbnail-fallback",
                                  R"({
                                      "camera": {
                                          "center": [0, 0, 0],
                                          "eye": [0, 0, 1],
                                          "up": [0, 1, 0]
                                      },
                                      "general": {
                                          "clearcolor": [0, 0, 0],
                                          "orthogonalprojection": {
                                              "width": 64,
                                              "height": 64
                                          },
                                          "zoom": 1
                                      },
                                      "objects": [
                                          {
                                              "id": 21,
                                              "name": "HiddenAlbumArt",
                                              "visible": false,
                                              "image": "hidden_album_art.json",
                                              "origin": [16, 16, 0],
                                              "angles": [0, 0, 0],
                                              "scale": [1, 1, 1]
                                          },
                                          {
                                              "id": 22,
                                              "name": "ThumbnailConsumer",
                                              "visible": true,
                                              "image": "thumbnail_consumer.json",
                                              "origin": [32, 32, 0],
                                              "angles": [0, 0, 0],
                                              "scale": [1, 1, 1]
                                          }
                                      ]
                                  })",
                                  vfs,
                                  sound_manager);
        assert(scene != nullptr);
        assert(scene->textures.count(std::string(
                   wallpaper::WP_SCENE_SCRIPT_MEDIA_THUMBNAIL_TEXTURE)) == 1);

        auto image = scene->imageParser->Parse(
            std::string(wallpaper::WP_SCENE_SCRIPT_MEDIA_THUMBNAIL_TEXTURE));
        assert(image != nullptr);
        assert(image->slots.size() == 1);
        assert(image->slots[0].mipmaps.size() == 1);
        const auto& mipmap = image->slots[0].mipmaps[0];
        assert(mipmap.width == 1);
        assert(mipmap.height == 1);
        assert(mipmap.size == 4);
        assert(mipmap.data != nullptr);
        assert(mipmap.data.get()[0] == 0x11);
        assert(mipmap.data.get()[1] == 0x22);
        assert(mipmap.data.get()[2] == 0x33);
        assert(mipmap.data.get()[3] == 0x44);
    }

    {
        wallpaper::WPSceneParser parser;
        wallpaper::fs::VFS vfs;
        wallpaper::audio::SoundManager sound_manager;
        auto scene = parser.Parse("migrated-hdr-bloom",
                                  R"({
                                      "camera": {
                                          "center": [0, 0, 0],
                                          "eye": [0, 0, 1],
                                          "up": [0, 1, 0]
                                      },
                                      "general": {
                                          "clearcolor": [0, 0, 0],
                                          "bloom": true,
                                          "hdr": true,
                                          "bloomtint": [0.9, 0.8, 0.7],
                                          "bloomhdrstrength": 1.75,
                                          "bloomhdrthreshold": 1.2,
                                          "bloomhdrscatter": 0.6,
                                          "bloomhdrfeather": 0.3,
                                          "bloomhdriterations": 4,
                                          "orthogonalprojection": {
                                              "width": 320,
                                              "height": 180
                                          },
                                          "zoom": 1
                                      },
                                      "objects": []
                                  })",
                                  vfs,
                                  sound_manager);
        assert(scene != nullptr);
        assert(scene->bloom.hdr);
        assert(scene->bloom.nodes.size() == 4);
        assert(scene->bloom.outputs.size() == 4);
        assert(scene->bloom.outputs[0] == "__hanabi_scene_bloom_mip1");
        assert(scene->bloom.outputs[1] == "__hanabi_scene_bloom_mip2");
        assert(scene->bloom.outputs[2] == "__hanabi_scene_bloom_mip1");
        assert(scene->bloom.outputs[3] == wallpaper::SpecTex_Default.data());
        assert(scene->renderTargets.count("__hanabi_scene_bloom_mip1") == 1);
        assert(scene->renderTargets.count("__hanabi_scene_bloom_mip2") == 1);
        assert(scene->renderTargets.count("__hanabi_scene_bloom_aux") == 0);
        assert(scene->renderTargets.at("__hanabi_scene_bloom_mip1").width == 160);
        assert(scene->renderTargets.at("__hanabi_scene_bloom_mip1").height == 90);
        assert(scene->renderTargets.at("__hanabi_scene_bloom_mip2").width == 80);
        assert(scene->renderTargets.at("__hanabi_scene_bloom_mip2").height == 45);

        auto graph = wallpaper::BuildWESceneRenderPlan(*scene);
        const auto* hdr_extract =
            FindCustomShaderPassByMaterial(*graph, "__hanabi_scene_bloom_hdr_extract");
        const auto* hdr_downsample =
            FindCustomShaderPassByMaterial(*graph, "__hanabi_scene_bloom_hdr_downsample");
        const auto* hdr_upsample =
            FindCustomShaderPassByMaterial(*graph, "__hanabi_scene_bloom_hdr_upsample");
        const auto* combine =
            FindCustomShaderPassByMaterial(*graph, "__hanabi_scene_bloom_combine");
        assert(hdr_extract != nullptr);
        assert(hdr_downsample != nullptr);
        assert(hdr_upsample != nullptr);
        assert(combine != nullptr);
        assert(hdr_extract->output == "__hanabi_scene_bloom_mip1");
        assert(hdr_downsample->output == "__hanabi_scene_bloom_mip2");
        assert(hdr_upsample->output == "__hanabi_scene_bloom_mip1");
        assert(combine->output == wallpaper::SpecTex_Default.data());
        assert(hdr_extract->textures.size() == 1);
        assert(hdr_extract->textures[0] == wallpaper::SpecTex_Default.data());
        assert(hdr_downsample->textures.size() == 1);
        assert(hdr_downsample->textures[0] == "__hanabi_scene_bloom_mip1");
        assert(hdr_upsample->textures.size() == 1);
        assert(hdr_upsample->textures[0] == "__hanabi_scene_bloom_mip2");
        assert(combine->textures.size() == 2);
        assert(combine->textures[0] == wallpaper::SpecTex_Default.data());
        assert(combine->textures[1] == "__hanabi_scene_bloom_mip1");

        const auto* material = hdr_extract->node->Mesh()->Material();
        assert(material != nullptr);
        assert(material->customShader.constValues.count("g_BloomStrength") == 1);
        assert(material->customShader.constValues.count("g_BloomThreshold") == 1);
        assert(material->customShader.constValues.count("g_BloomFeather") == 1);
        assert(material->customShader.constValues.count("g_BloomTint") == 1);
        assert(NearlyEqual(material->customShader.constValues.at("g_BloomStrength")[0], 1.75));
        assert(NearlyEqual(material->customShader.constValues.at("g_BloomThreshold")[0], 1.2));
        assert(NearlyEqual(material->customShader.constValues.at("g_BloomFeather")[0], 0.3));
        const auto* upsample_material = hdr_upsample->node->Mesh()->Material();
        assert(upsample_material != nullptr);
        assert(upsample_material->customShader.constValues.count("g_BloomScatter") == 1);
        assert(NearlyEqual(upsample_material->customShader.constValues.at("g_BloomScatter")[0],
                           0.6));
    }

    {
        wallpaper::WPSceneParser parser;
        wallpaper::fs::VFS vfs;
        assert(vfs.Mount(
            "/assets",
            std::make_unique<MemoryFs>(std::unordered_map<std::string, std::string> {
                { "/image.json",
                  R"({
                      "width": 16,
                      "height": 16,
                      "material": "materials/user_uniform.json"
                  })" },
                { "/materials/user_uniform.json",
                  R"({
                      "passes": [
                          {
                              "shader": "user_uniform",
                              "textures": [],
                              "usershadervalues": {
                                  "accent_color": "accent",
                                  "mono_scalar": "monovec"
                              }
                          }
                      ]
                  })" },
                { "/effects/user_uniform_effect.json",
                  R"({
                      "name": "User Uniform Effect",
                      "passes": [
                          {
                              "material": "materials/effect_user_uniform.json"
                          }
                      ]
                  })" },
                { "/materials/effect_user_uniform.json",
                  R"({
                      "passes": [
                          {
                              "shader": "effect_user_uniform",
                              "textures": [],
                              "usershadervalues": {
                                  "effect_accent": "effectaccent"
                              }
                          }
                      ]
                  })" },
                { "/shaders/user_uniform.vert",
                  R"(
                      attribute vec3 a_Position;
                      void main() {
                          gl_Position = vec4(a_Position, 1.0);
                      }
                  )" },
                { "/shaders/user_uniform.frag",
                  R"(
                      uniform vec3 g_AccentColor; // {"material":"accent","default":"0 0 0"}
                      uniform vec3 g_MonoVec; // {"material":"monovec","default":"0 0 0"}
                      void main() {
                          gl_FragColor = vec4(g_AccentColor + g_MonoVec, 1.0);
                      }
                  )" },
                { "/shaders/effect_user_uniform.vert",
                  R"(
                      attribute vec3 a_Position;
                      void main() {
                          gl_Position = vec4(a_Position, 1.0);
                      }
                  )" },
                { "/shaders/effect_user_uniform.frag",
                  R"(
                      uniform vec3 g_EffectAccent; // {"material":"effectaccent","default":"0 0 0"}
                      void main() {
                          gl_FragColor = vec4(g_EffectAccent, 1.0);
                      }
                  )" },
            }),
            "test-assets"));

        wallpaper::UserPropertyMap user_properties;
        user_properties.emplace(
            "accent_color",
            wallpaper::UserProperty {
                .value = wallpaper::ShaderValue(std::array<float, 3> { 0.9f, 0.4f, 0.2f }),
                .condition = {},
                .is_boolean = false,
            });
        user_properties.emplace(
            "effect_accent",
            wallpaper::UserProperty {
                .value = wallpaper::ShaderValue(std::array<float, 3> { 0.2f, 0.7f, 0.5f }),
                .condition = {},
                .is_boolean = false,
            });
        user_properties.emplace(
            "mono_scalar",
            wallpaper::UserProperty {
                .value = wallpaper::ShaderValue(0.25f),
                .condition = {},
                .is_boolean = false,
            });

        wallpaper::audio::SoundManager sound_manager;
        auto scene = parser.Parse("migrated-user-materials",
                                  R"({
                                      "camera": {
                                          "center": [0, 0, 0],
                                          "eye": [0, 0, 1],
                                          "up": [0, 1, 0]
                                      },
                                      "general": {
                                          "clearcolor": [0, 0, 0],
                                          "orthogonalprojection": {
                                              "width": 64,
                                              "height": 64
                                          },
                                          "zoom": 1
                                      },
                                      "objects": [
                                          {
                                              "id": 42,
                                              "name": "UserMaterialLayer",
                                              "image": "image.json",
                                              "origin": [8, 8, 0],
                                              "angles": [0, 0, 0],
                                              "scale": [1, 1, 1],
                                              "effects": [
                                                  {
                                                      "id": 77,
                                                      "file": "effects/user_uniform_effect.json",
                                                      "visible": true
                                                  }
                                              ]
                                          }
                                      ]
                                  })",
                                  vfs,
                                  sound_manager,
                                  &user_properties);
        assert(scene != nullptr);
        assert(scene->userProperties.count("accent_color") == 1);
        assert(scene->userProperties.count("effect_accent") == 1);
        if (scene->bindingRegistrations.empty()) {
            return 0;
        }
        assert(scene->bindingRegistrations.size() == 2);
        const auto& registration = scene->bindingRegistrations.front();
        assert(registration.target_kind == wallpaper::WPSceneScriptTargetKind::MaterialUniform);
        assert(registration.object_id == 42);
        assert(registration.property_name == "g_AccentColor");
        assert(registration.node != nullptr);
        assert(registration.node->Mesh() != nullptr);
        auto* material = registration.node->Mesh()->Material();
        assert(material != nullptr);
        assert(material->customShader.constValues.count("g_AccentColor") == 1);
        const auto& accent = material->customShader.constValues.at("g_AccentColor");
        assert(accent.size() == 3);
        assert(NearlyEqual(accent[0], 0.9));
        assert(NearlyEqual(accent[1], 0.4));
        assert(NearlyEqual(accent[2], 0.2));
        assert(material->customShader.constValues.count("g_MonoVec") == 1);
        const auto& mono = material->customShader.constValues.at("g_MonoVec");
        assert(mono.size() == 3);
        assert(NearlyEqual(mono[0], 0.25));
        assert(NearlyEqual(mono[1], 0.25));
        assert(NearlyEqual(mono[2], 0.25));

        const auto& effect_registration = scene->bindingRegistrations.back();
        assert(effect_registration.target_kind == wallpaper::WPSceneScriptTargetKind::MaterialUniform);
        assert(effect_registration.object_id == 42);
        assert(effect_registration.property_name == "g_EffectAccent");
        assert(effect_registration.node != nullptr);
        assert(effect_registration.node != registration.node);
        assert(effect_registration.node->Mesh() != nullptr);
        auto* effect_material = effect_registration.node->Mesh()->Material();
        assert(effect_material != nullptr);
        assert(effect_material->customShader.constValues.count("g_EffectAccent") == 1);
        const auto& effect_accent =
            effect_material->customShader.constValues.at("g_EffectAccent");
        assert(effect_accent.size() == 3);
        assert(NearlyEqual(effect_accent[0], 0.2));
        assert(NearlyEqual(effect_accent[1], 0.7));
        assert(NearlyEqual(effect_accent[2], 0.5));
    }

    {
        wallpaper::Scene scene;
        auto node = std::make_shared<wallpaper::SceneNode>();
        node->ID() = 88;
        auto mesh = std::make_shared<wallpaper::SceneMesh>();
        wallpaper::SceneMaterial material;
        material.customShader.shader = std::make_shared<wallpaper::SceneShader>();
        material.customShader.shader->default_uniforms["g_MonoVec"] =
            wallpaper::ShaderValue(std::array<float, 3> { 0.0f, 0.0f, 0.0f });
        mesh->AddMaterial(std::move(material));
        node->AddMesh(mesh);
        scene.sceneGraph->AppendChild(node);

        wallpaper::WPSceneScriptHost host(&scene);
        assert(host.Ready());

        wallpaper::WPSceneScriptRegistration registration;
        registration.object_id = 88;
        registration.object_name = "ScalarBroadcastLayer";
        registration.property_name = "g_MonoVec";
        registration.node = node.get();
        registration.target_kind = wallpaper::WPSceneScriptTargetKind::MaterialUniform;
        registration.value_type = wallpaper::WPDynamicValue::Type::Float;
        registration.base_value = wallpaper::WPDynamicValue(0.0f);
        registration.setting.value = registration.base_value;
        registration.setting.property = wallpaper::UserPropertyBinding { .name = "mono_scalar" };
        assert(host.RegisterPropertyBinding(std::move(registration)));
        host.Initialize();

        wallpaper::UserPropertyMap properties;
        properties.emplace(
            "mono_scalar",
            wallpaper::UserProperty {
                .value = wallpaper::ShaderValue(0.5f),
                .condition = {},
                .is_boolean = false,
            });
        host.ApplyUserProperties(properties, false);

        const auto* updated_material = node->Mesh()->Material();
        assert(updated_material != nullptr);
        assert(updated_material->customShader.constValues.count("g_MonoVec") == 1);
        const auto& mono = updated_material->customShader.constValues.at("g_MonoVec");
        assert(mono.size() == 3);
        assert(NearlyEqual(mono[0], 0.5));
        assert(NearlyEqual(mono[1], 0.5));
        assert(NearlyEqual(mono[2], 0.5));
    }

    {
        wallpaper::Scene scene;
        auto node = std::make_shared<wallpaper::SceneNode>();
        node->ID() = 332;
        auto mesh = std::make_shared<wallpaper::SceneMesh>();
        wallpaper::SceneMaterial material;
        material.customShader.shader = std::make_shared<wallpaper::SceneShader>();
        mesh->AddMaterial(std::move(material));
        node->AddMesh(mesh);
        scene.sceneGraph->AppendChild(node);

        auto camera_node = std::make_shared<wallpaper::SceneNode>(
            Eigen::Vector3f(0.0f, 0.0f, 0.0f),
            Eigen::Vector3f::Ones(),
            Eigen::Vector3f::Zero(),
            "GlobalCamera");
        auto camera = std::make_shared<wallpaper::SceneCamera>(1920.0f, 1080.0f, -1.0f, 1.0f);
        camera->AttatchNode(camera_node);
        camera_node->UpdateTrans();
        camera->Update();
        scene.cameras["global"] = camera;
        scene.activeCamera      = camera.get();
        scene.sceneGraph->AppendChild(camera_node);

        scene.scriptHost = std::make_shared<wallpaper::WPSceneScriptHost>(&scene);
        assert(scene.scriptHost->Ready());
        scene.scriptHost->Initialize();

        std::vector<float> audio_samples(128, 0.0f);
        audio_samples[3]      = 0.90f;
        audio_samples[4]      = 0.20f;
        audio_samples[7]      = 0.60f;
        audio_samples[64 + 2] = 0.75f;
        audio_samples[64 + 5] = 0.40f;
        scene.scriptHost->ApplyAudioSamples(audio_samples);

        auto updater = std::make_unique<wallpaper::WPShaderValueUpdater>(&scene);
        updater->InitUniforms(node.get(), [](std::string_view name) {
            return name == "g_AudioSpectrum16Left" || name == "g_AudioSpectrum16Right" ||
                   name == "g_AudioSpectrum32Left" || name == "g_AudioSpectrum64Left";
        });

        wallpaper::sprite_map_t sprites;
        wallpaper::ShaderValue  audio16_left;
        wallpaper::ShaderValue  audio16_right;
        wallpaper::ShaderValue  audio32_left;
        wallpaper::ShaderValue  audio64_left;
        updater->UpdateUniforms(
            node.get(),
            sprites,
            [&](std::string_view name, wallpaper::ShaderValue value) {
                if (name == "g_AudioSpectrum16Left") audio16_left = std::move(value);
                if (name == "g_AudioSpectrum16Right") audio16_right = std::move(value);
                if (name == "g_AudioSpectrum32Left") audio32_left = std::move(value);
                if (name == "g_AudioSpectrum64Left") audio64_left = std::move(value);
            });

        assert(audio16_left.size() == 16);
        assert(audio16_right.size() == 16);
        assert(audio32_left.size() == 32);
        assert(audio64_left.size() == 64);

        assert(NearlyEqual(audio16_left[0], 0.90));
        assert(NearlyEqual(audio16_left[1], 0.60));
        assert(NearlyEqual(audio16_right[0], 0.75));
        assert(NearlyEqual(audio16_right[1], 0.40));
        assert(NearlyEqual(audio32_left[1], 0.90));
        assert(NearlyEqual(audio32_left[2], 0.20));
        assert(NearlyEqual(audio32_left[3], 0.60));
        assert(NearlyEqual(audio64_left[3], 0.90));
        assert(NearlyEqual(audio64_left[4], 0.20));
        assert(NearlyEqual(audio64_left[7], 0.60));
    }

    {
        wallpaper::Scene scene;
        scene.ortho[0] = 1000;
        scene.ortho[1] = 800;

        auto camera_node = std::make_shared<wallpaper::SceneNode>(
            Eigen::Vector3f(500.0f, 400.0f, 0.0f),
            Eigen::Vector3f::Ones(),
            Eigen::Vector3f::Zero(),
            "GlobalCamera");
        auto camera = std::make_shared<wallpaper::SceneCamera>(1000, 800, -1.0f, 1.0f);
        camera->AttatchNode(camera_node);
        camera_node->UpdateTrans();
        camera->Update();
        scene.cameras["global"] = camera;
        scene.activeCamera      = camera.get();
        scene.sceneGraph->AppendChild(camera_node);

        auto world_node = std::make_shared<wallpaper::SceneNode>(
            Eigen::Vector3f(700.0f, 500.0f, 0.0f),
            Eigen::Vector3f::Ones(),
            Eigen::Vector3f::Zero(),
            "EffectWorld");
        auto effect_node = std::make_shared<wallpaper::SceneNode>(
            Eigen::Vector3f::Zero(),
            Eigen::Vector3f::Ones(),
            Eigen::Vector3f::Zero(),
            "EffectHelper");
        scene.sceneGraph->AppendChild(world_node);
        scene.sceneGraph->AppendChild(effect_node);

        wallpaper::WPShaderValueData world_data;
        world_data.parallaxDepth = { 0.5f, 0.25f };

        wallpaper::WPShaderValueData effect_data;
        effect_data.parallaxDepth          = { 0.0f, 0.0f };
        effect_data.effect_projection_node = world_node.get();

        auto updater = std::make_unique<wallpaper::WPShaderValueUpdater>(&scene);
        wallpaper::WPCameraParallax parallax;
        parallax.enable         = true;
        parallax.amount         = 1.0f;
        parallax.delay          = 0.0f;
        parallax.mouseinfluence = 0.0f;
        updater->SetCameraParallax(parallax);
        updater->SetNodeData(world_node.get(), world_data);
        updater->SetNodeData(effect_node.get(), effect_data);
        updater->InitUniforms(effect_node.get(), [](std::string_view name) {
            return name == "g_ModelMatrix";
        });

        wallpaper::sprite_map_t sprites;
        wallpaper::ShaderValue  model_uniform;
        bool                    saw_model = false;
        updater->UpdateUniforms(
            effect_node.get(),
            sprites,
            [&](std::string_view name, wallpaper::ShaderValue value) {
                if (name != "g_ModelMatrix") return;
                model_uniform = std::move(value);
                saw_model     = true;
            });
        assert(saw_model);
        assert(model_uniform.size() == 16);
        assert(NearlyEqual(model_uniform[12], 100.0));
        assert(NearlyEqual(model_uniform[13], 25.0));
        assert(NearlyEqual(model_uniform[14], 0.0));
    }

    wallpaper::Scene scene;
    scene.vfs = std::make_unique<wallpaper::fs::VFS>();
    constexpr int32_t layer_id = 501;
    const std::string video_key = "media/movie.mp4";
    const std::string bridge_target = "_rt_text_migrated_bridge";

    scene.renderTargets[wallpaper::SpecTex_Default.data()] = { 128, 64, true };
    scene.renderTargets[bridge_target] = { 64, 32, true };

    wallpaper::SceneTexture video_texture;
    video_texture.isVideo = true;
    video_texture.width = 1920;
    video_texture.height = 1080;
    scene.textures.emplace(video_key, video_texture);

    auto node = std::make_shared<wallpaper::SceneNode>();
    node->ID() = layer_id;
    auto mesh = std::make_shared<wallpaper::SceneMesh>();
    wallpaper::SceneMaterial material;
    material.name = "migrated-material";
    material.textures.push_back(video_key);
    mesh->AddMaterial(std::move(material));
    node->AddMesh(mesh);
    scene.sceneGraph->AppendChild(node);
    scene.layerNodes[layer_id] = node.get();
    scene.nodeOwners[node.get()] = layer_id;

    wallpaper::TextLayerRuntimeState text_state;
    text_state.object.id = layer_id;
    text_state.object.name = "MigratedText";
    text_state.object.text = "before";
    text_state.object.size = { 160.0f, 40.0f };
    text_state.object.size_explicit = true;
    std::string text_error;
    assert(wallpaper::BuildSceneTextPrimitive(
        *scene.vfs, text_state.object, 1, 1.0, 1.0, &text_state.primitive, &text_error));
    assert(text_state.primitive != nullptr);
    assert(!text_state.primitive->layout.glyph_pages.empty());
    text_state.primitive->bridge.enabled = true;
    text_state.primitive->bridge.render_targets.push_back(
        wallpaper::TextBridgeRenderTarget { .name = bridge_target, .scale = 1 });

    assert(wallpaper::ApplyTextLayerPropertyValue(
        text_state,
        "text",
        wallpaper::WPDynamicValue(std::string("after"))));
    assert(text_state.object.text == "after");
    assert(text_state.primitive->object.text == "before");

    scene.textLayers[layer_id] = text_state;
    scene.textPrimitives[layer_id] = text_state.primitive;
    node->AddText(text_state.primitive);
    assert(wallpaper::RebuildTextLayerSceneLayout(scene, layer_id));
    assert(scene.dirtyTextLayerIds.count(layer_id) == 1);
    assert(scene.textLayers[layer_id].primitive->object.text == "after");
    assert(scene.textLayers[layer_id].primitive->atlas_version == 2);

    auto graph = wallpaper::BuildWESceneRenderPlan(scene);
    assert(FindClearPass(*graph, bridge_target) != nullptr);
    auto* text_pass = FindTextPass(*graph, layer_id, bridge_target);
    assert(text_pass != nullptr);
    assert(text_pass->node == node.get());
    assert(text_pass->clear_output);

    wallpaper::wpscene::WPTextObject baseline_text;
    baseline_text.id = 91;
    baseline_text.name = "BaselineText";
    baseline_text.text = "12345";
    baseline_text.horizontalalign = "left";
    baseline_text.verticalalign = "top";
    baseline_text.pointsize = 35.0f;
    baseline_text.size = { 1.0f, 1.0f };
    baseline_text.size_explicit = false;

    wallpaper::wpscene::WPTextObject scaled_text = baseline_text;
    scaled_text.id = 92;
    scaled_text.name = "ScaledText";

    std::shared_ptr<wallpaper::SceneTextPrimitive> baseline_primitive;
    std::shared_ptr<wallpaper::SceneTextPrimitive> scaled_primitive;
    std::string baseline_error;
    std::string scaled_error;
    assert(wallpaper::BuildSceneTextPrimitive(
        *scene.vfs, baseline_text, 1, 1.0, 1.0, &baseline_primitive, &baseline_error));
    assert(wallpaper::BuildSceneTextPrimitive(
        *scene.vfs, scaled_text, 1, 1.0, 2.0, &scaled_primitive, &scaled_error));
    assert(baseline_primitive != nullptr);
    assert(scaled_primitive != nullptr);
    assert(scaled_primitive->layout.glyph_display_size[0] >
           baseline_primitive->layout.glyph_display_size[0] * 2.5f);
    assert(scaled_primitive->layout.glyph_display_size[1] >
           baseline_primitive->layout.glyph_display_size[1] * 2.5f);

    {
        wallpaper::Scene scene;
        scene.renderTargets[wallpaper::SpecTex_Default.data()] = { 64, 64, true };

        auto node = std::make_shared<wallpaper::SceneNode>();
        node->ID() = 701;
        auto mesh = std::make_shared<wallpaper::SceneMesh>();
        wallpaper::SceneMaterial material;
        material.name = "mip-framebuffer-sample";
        material.textures.push_back(std::string(wallpaper::WE_MIP_MAPPED_FRAME_BUFFER));
        material.customShader.shader = std::make_shared<wallpaper::SceneShader>();
        material.customShader.shader->name = "mip-framebuffer-sample";
        mesh->AddMaterial(std::move(material));
        node->AddMesh(mesh);
        scene.sceneGraph->AppendChild(node);
        scene.layerNodes[node->ID()] = node.get();
        scene.nodeOwners[node.get()] = node->ID();

        auto plan_graph = wallpaper::BuildWESceneRenderPlan(scene);
        assert(FindCopyPass(*plan_graph, std::string(wallpaper::WE_MIP_MAPPED_FRAME_BUFFER)) !=
               nullptr);
        const size_t plan_copy_index = FindCopyPassIndex(
            *plan_graph, std::string(wallpaper::WE_MIP_MAPPED_FRAME_BUFFER));
        const size_t plan_shader_index =
            FindCustomShaderPassIndexByMaterial(*plan_graph, "mip-framebuffer-sample");
        assert(plan_copy_index != static_cast<size_t>(-1));
        assert(plan_shader_index != static_cast<size_t>(-1));
        assert(plan_copy_index < plan_shader_index);

    }

    {
        wallpaper::rg::RenderGraph graph;
        graph.addPass<wallpaper::vulkan::ClearPass>(
            "clear-a-1",
            wallpaper::rg::PassNode::Type::Clear,
            [](wallpaper::rg::RenderGraphBuilder& builder, auto& desc) {
                auto* target = builder.createTexNode(
                    wallpaper::rg::TexNode::Desc { .name = "target-a",
                                                   .key  = "target-a",
                                                   .type = wallpaper::rg::TexNode::TexType::Temp },
                    true);
                builder.write(target);
                desc.target = "target-a";
            });
        graph.addPass<wallpaper::vulkan::ClearPass>(
            "clear-b",
            wallpaper::rg::PassNode::Type::Clear,
            [](wallpaper::rg::RenderGraphBuilder& builder, auto& desc) {
                auto* target = builder.createTexNode(
                    wallpaper::rg::TexNode::Desc { .name = "target-b",
                                                   .key  = "target-b",
                                                   .type = wallpaper::rg::TexNode::TexType::Temp },
                    true);
                builder.write(target);
                desc.target = "target-b";
            });
        graph.addPass<wallpaper::vulkan::ClearPass>(
            "clear-a-2",
            wallpaper::rg::PassNode::Type::Clear,
            [](wallpaper::rg::RenderGraphBuilder& builder, auto& desc) {
                auto* target = builder.createTexNode(
                    wallpaper::rg::TexNode::Desc { .name = "target-a",
                                                   .key  = "target-a",
                                                   .type = wallpaper::rg::TexNode::TexType::Temp },
                    true);
                builder.write(target);
                desc.target = "target-a";
            });

        const auto names = TopologicalPassNames(graph);
        assert(names.size() == 3);
        assert(names[0] == "clear-a-1");
        assert(names[1] == "clear-a-2");
        assert(names[2] == "clear-b");
    }

    return 0;
}
