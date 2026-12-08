#include "SpecTexs.hpp"
#include "render/vulkanrender/CustomShaderPass.hpp"
#include "render/vulkanrender/include/vulkanrender/SceneToRenderGraph.hpp"
#include "rendergraph/RenderGraph.hpp"
#include "scene/Scene.h"
#include "scene/SceneCamera.h"
#include "scene/SceneImageEffectLayer.h"
#include "scene/SceneMesh.h"
#include "scene/SceneNode.h"

#include <cassert>
#include <memory>
#include <string>
#include <vector>

namespace rg = wallpaper::rg;
namespace vk = wallpaper::vulkan;

using wallpaper::BlendMode;
using wallpaper::Scene;
using wallpaper::SceneCamera;
using wallpaper::SceneImageEffect;
using wallpaper::SceneImageEffectLayer;
using wallpaper::SceneImageEffectNode;
using wallpaper::SceneMaterial;
using wallpaper::SceneMesh;
using wallpaper::SceneNode;
using wallpaper::SpecTex_Default;

namespace
{
std::shared_ptr<SceneMesh> MakeMesh(const std::string& name, std::vector<std::string> textures) {
    auto mesh = std::make_shared<SceneMesh>();
    SceneMaterial material;
    material.name     = name;
    material.textures = std::move(textures);
    material.blenmode = BlendMode::Translucent;
    mesh->AddMaterial(std::move(material));
    return mesh;
}

std::shared_ptr<SceneNode> MakeNode(const std::string& name, std::vector<std::string> textures) {
    auto node = std::make_shared<SceneNode>();
    node->AddMesh(MakeMesh(name, std::move(textures)));
    return node;
}

const vk::CustomShaderPass::Desc* FindShaderByMaterial(rg::RenderGraph&   graph,
                                                       const std::string& material_name) {
    for (auto id : graph.topologicalOrder()) {
        auto* pass = graph.getPass(id);
        if (auto* shader = dynamic_cast<vk::CustomShaderPass*>(pass)) {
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
} // namespace

int main() {
    Scene scene;
    const std::string ping_a = std::string(wallpaper::WE_EFFECT_PPONG_PREFIX_A) + "compose144";
    const std::string ping_b = std::string(wallpaper::WE_EFFECT_PPONG_PREFIX_B) + "compose144";

    scene.renderTargets[SpecTex_Default.data()] = { 2560, 1600, true };
    scene.renderTargets[ping_a]                 = { 7680, 4320, true };
    scene.renderTargets[ping_b]                 = { 7680, 4320, true };

    auto effect_cam_node = std::make_shared<SceneNode>();
    scene.cameras["effect"] = std::make_shared<SceneCamera>(2, 2, -1.0f, 1.0f);
    scene.cameras["effect"]->AttatchNode(effect_cam_node);

    auto owner = MakeNode("composelayer-copybackground", { std::string(SpecTex_Default) });
    owner->ID() = 144;
    owner->SetCamera("compose_cam");

    auto compose_cam = std::make_shared<SceneCamera>(7680, 4320, -1.0f, 1.0f);
    compose_cam->AttatchNode(owner);

    auto layer =
        std::make_shared<SceneImageEffectLayer>(owner.get(), 7680.0f, 4320.0f, ping_a, ping_b);
    layer->SetFinalBlend(BlendMode::Translucent);
    layer->SetFullscreen(false);
    layer->SetSourceContributionPolicy(SceneImageEffectLayer::SourcePolicy::OwnerNodeAndProxyChildren);
    layer->FinalNode().CopyTrans(*owner);
    layer->FinalMesh().ChangeMeshDataFrom(scene.default_effect_mesh);
    layer->FinalNode().AddMesh(MakeMesh("final-composite", { ping_a }));

    auto shine_node = MakeNode("shine-combine", { std::string(wallpaper::WE_EFFECT_PPONG_PREFIX_A) });
    auto effect     = std::make_shared<SceneImageEffect>();
    effect->SetLocalVisible(true);
    effect->nodes.push_back(SceneImageEffectNode {
        .authored_output    = std::string(wallpaper::WE_EFFECT_PPONG_PREFIX_B),
        .output             = std::string(wallpaper::WE_EFFECT_PPONG_PREFIX_B),
        .authored_textures  = { std::string(wallpaper::WE_EFFECT_PPONG_PREFIX_A) },
        .sceneNode          = shine_node,
        .can_composite_final = false,
    });
    layer->AddEffect(effect);

    compose_cam->AttatchImgEffect(layer);
    scene.cameras["compose_cam"] = std::move(compose_cam);
    scene.sceneGraph->AppendChild(owner);

    // Copybackground compose layers sampling `_rt_default` (`_rt_FullFrameBuffer`) must evaluate
    // `g_ModelViewProjectionMatrix` against the active screen camera so `composelayer.vert` samples
    // the exact framebuffer region behind the compose quad.
    auto fb_graph = wallpaper::sceneToRenderGraph(scene);
    const auto* fb_owner_pass = FindShaderByMaterial(*fb_graph, "composelayer-copybackground");
    assert(fb_owner_pass != nullptr);
    assert(fb_owner_pass->output == ping_a);
    assert(fb_owner_pass->use_active_camera_for_uniforms);

    // Owner materials that do not sample `_rt_default` keep their own source camera uniforms.
    owner->Mesh()->Material()->textures = { "ordinary.png" };
    auto non_fb_graph = wallpaper::sceneToRenderGraph(scene);
    const auto* non_fb_owner_pass =
        FindShaderByMaterial(*non_fb_graph, "composelayer-copybackground");
    assert(non_fb_owner_pass != nullptr);
    assert(non_fb_owner_pass->output == ping_a);
    assert(! non_fb_owner_pass->use_active_camera_for_uniforms);

    return 0;
}
