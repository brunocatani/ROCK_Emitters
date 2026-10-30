#include "PCH.h"
#include "runtime/WeaponEmitterScene.h"
#include "runtime/ReticleRenderer.h"
#include "runtime/LaserHitLightScene.h"
#include "runtime/Fo4VrScene.h"
#include <atomic>
#include <Windows.h>

namespace rock_emitters {
namespace {
    using namespace weapon_emitter;
    // Single writer per slot: ROCK callback. Render threads only read atomic witnesses.
    struct Filter {
        std::atomic_uint64_t revision{}, updated{};
        std::atomic_uintptr_t root{};
        std::array<std::atomic_uintptr_t,64> shapes{};
        std::atomic_size_t count{};
    };
    std::array<Filter,rock::api::kMaxWeaponSlots>& filters() { static std::array<Filter,rock::api::kMaxWeaponSlots> value;return value; }
    std::string_view name(const RE::NiAVObject* node) { return node && node->name.c_str() ? node->name.c_str() : ""; }
    bool descendant(const RE::NiAVObject* node, const RE::NiAVObject* root) noexcept {
        for (unsigned i=0;node && i<64;++i,node=node->parent) if(node==root)return true;
        return false;
    }
    bool slotFiltering(const Filter& f) noexcept {
        return f.count.load(std::memory_order_acquire)!=0 && GetTickCount64()-f.updated.load(std::memory_order_acquire)<100;
    }
}
RE::NiNode* WeaponEmitterScene::slotRoot(RE::NiNode* skeleton, std::uint32_t slot) noexcept {
        if (!skeleton || slot>=rock::api::kMaxWeaponSlots)return nullptr;
        const std::string_view attachment=slot==0 ? "Weapon" : "WeaponLeft";
        std::array<RE::NiAVObject*,512> pending{};std::size_t size=1,visited=0,slots=0;pending[0]=skeleton;
        while(size && visited++<pending.size()) {
            auto* node=pending[--size];if(!node)continue;
            if (name(node)==attachment && node->IsNode() && !node->GetAppCulled()) return node->IsNode();
            if (auto* branch=node->IsNode()) {
                const auto& children=branch->GetRuntimeData().children;
                for(std::uint16_t i=0;i<children.capacity() && size<pending.size() && slots++<4096;++i) if(children[i]) pending[size++]=children[i].get();
            }
        }
        return nullptr;
}
void WeaponEmitterScene::restoreLights() noexcept {
    for(std::size_t i=0;i<_lightCount;++i) {
        auto& item=_lights[i];float current{};
        if(LaserHitLightScene::readNativeDimmer(item.node.get(),current) && current==0.0f)
            (void)LaserHitLightScene::writeNativeDimmer(item.node.get(),item.dimmer);
        item={};
    }
    _lightCount=0;
}
void WeaponEmitterScene::reset() noexcept {
    auto& f=filters()[_slot];f.revision.fetch_add(1,std::memory_order_acq_rel);f.count=0;f.root=0;f.updated=0;f.revision.fetch_add(1,std::memory_order_release);
    restoreLights();_effects={};_effectCount=0;_lightAnchor.reset();_root.reset();_caps={};_generation=0;_lastScan=0;
}
void WeaponEmitterScene::discover(RE::NiNode* root) {
    const auto previousCaps=_caps;const auto previousEffects=_effectCount,previousLights=_lightCount;
    restoreLights();_effects={};_effectCount=0;_lightAnchor.reset();_caps={};
    struct Entry {RE::NiAVObject* node{};bool laser{},light{};};
    std::array<Entry,1024> pending{};std::size_t size=1,visited=0,slots=0;pending[0]={root};
    while(size && visited++<pending.size()) {
        const auto entry=pending[--size];auto* node=entry.node;if(!node)continue;
        const auto nodeName=name(node);
        auto* shape=node->IsTriShape();
        const auto* property=shape?shape->GetRuntimeData().properties[1].get():nullptr;
        const std::string_view material=property && property->name.c_str()?property->name.c_str():"";
        const bool laser=entry.laser || laserRole(nodeName) || laserRole(material);
        const bool light=entry.light || lightRole(nodeName) || lightRole(material);
        // Hidden effects still establish capability, but a hidden physical
        // attachment branch is an unselected variant, not installed hardware.
        if(node!=root && node->IsNode() && node->GetAppCulled() && !contains(nodeName,"beam") && !contains(nodeName,"effect"))continue;
        if(laser)_caps.laser=true;
        if(light) {
            _caps.flashlight=true;
            if(!_lightAnchor || contains(nodeName,"AddOn"))_lightAnchor.reset(node);
        }
        float dimmer{};
        if(LaserHitLightScene::readNativeDimmer(node,dimmer) && _lightCount<_lights.size()) {
            _caps.flashlight=true;_lightAnchor.reset(node);
            _lights[_lightCount++]={RE::NiPointer<RE::NiAVObject>{node},dimmer};
        }
        if(shape && ReticleRenderer::isEffectShape(shape) && effectLeaf(nodeName,material,laser,light) && _effectCount<_effects.size())
            _effects[_effectCount++].reset(node);
        if(auto* branch=node->IsNode()) {
            const auto& children=branch->GetRuntimeData().children;
            for(std::uint16_t i=0;i<children.capacity() && size<pending.size() && slots++<4096;++i)
                if(children[i])pending[size++]={children[i].get(),laser,light};
        }
    }
    if(!_lastScan || previousCaps.laser!=_caps.laser || previousCaps.flashlight!=_caps.flashlight || previousEffects!=_effectCount || previousLights!=_lightCount)
        logger::info("Weapon emitters discovered slot={} generation={} laser={} flashlight={} suppressedShapes={} nativeLights={} visited={} truncated={}",
            _slot,_generation,_caps.laser,_caps.flashlight,_effectCount,_lightCount,visited,size!=0 || slots>=4096);
}
weapon_emitter::Capabilities WeaponEmitterScene::update(std::uint64_t generation, std::span<const rock::api::weapon::Emitter> emitters) {
    auto* skeleton=ReticleRenderer::firstPersonRoot();
    const auto now=GetTickCount64();
    if(_generation!=generation || !_root || !descendant(_root.get(),skeleton)) {
        reset();_generation=generation;_root.reset(slotRoot(skeleton,_slot));
    }
    if(!_root) return {};
    if(!_lastScan || now-_lastScan>=500) {discover(_root.get());_lastScan=now;}
    auto result=_caps;
    for(const auto& emitter:emitters) if(emitter.weaponGenerationKey==generation) {
        result.laser=result.laser || emitter.kind==rock::api::weapon::EmitterKind::Laser;
        result.flashlight=result.flashlight || emitter.kind==rock::api::weapon::EmitterKind::Flashlight;
    }
    for(std::size_t i=0;i<_lightCount;++i) {
        auto& item=_lights[i];float value{};
        if(descendant(item.node.get(),_root.get()) && LaserHitLightScene::readNativeDimmer(item.node.get(),value)) {
            if(value!=0.0f)item.dimmer=value;
            (void)LaserHitLightScene::writeNativeDimmer(item.node.get(),0.0f);
        }
    }
    auto& f=filters()[_slot];f.revision.fetch_add(1,std::memory_order_acq_rel);
    f.root=reinterpret_cast<std::uintptr_t>(_root.get());f.count=_effectCount;
    std::array<std::uintptr_t,64> addresses{};
    for(std::size_t i=0;i<_effectCount;++i)addresses[i]=reinterpret_cast<std::uintptr_t>(_effects[i].get());
    std::sort(addresses.begin(),addresses.begin()+_effectCount);
    for(std::size_t i=0;i<_effectCount;++i)f.shapes[i]=addresses[i];
    f.updated=now;f.revision.fetch_add(1,std::memory_order_release);
    return result;
}
bool WeaponEmitterScene::flashlightWorld(const rock::api::weapon::Grip& grip, RE::NiTransform& world) const noexcept {
    if(!_root)return false;
    RE::NiPoint3 forward{grip.muzzleDirectionGame.x,grip.muzzleDirectionGame.y,grip.muzzleDirectionGame.z};
    const auto length=forward.Length();if(!std::isfinite(length)||length<1e-5f)return false;forward/=length;
    RE::NiPoint3 up=std::abs(forward.z)<0.95f?RE::NiPoint3{0,0,1}:RE::NiPoint3{0,1,0};
    auto right=up.Cross(forward);right/=right.Length();up=forward.Cross(right);
    world={};world.scale=1;
    // Native cone lights project along world rotation row zero.
    world.rotate.entry[0][0]=forward.x;world.rotate.entry[0][1]=forward.y;world.rotate.entry[0][2]=forward.z;
    world.rotate.entry[1][0]=right.x;world.rotate.entry[1][1]=right.y;world.rotate.entry[1][2]=right.z;
    world.rotate.entry[2][0]=up.x;world.rotate.entry[2][1]=up.y;world.rotate.entry[2][2]=up.z;
    world.translate=_lightAnchor && descendant(_lightAnchor.get(),_root.get()) ? _lightAnchor->world.translate :
        RE::NiPoint3{grip.muzzleOriginGame.x,grip.muzzleOriginGame.y,grip.muzzleOriginGame.z};
    return fo4vr_scene::finiteTransform(world);
}
bool WeaponEmitterScene::filtering() noexcept {
    for(const auto& f:filters()) if(slotFiltering(f))return true;
    return false;
}
bool WeaponEmitterScene::suppressDraw(const RE::NiAVObject* shape) noexcept {
    if(!shape)return false;
    for(auto& f:filters()) {
        const auto revision=f.revision.load(std::memory_order_acquire);
        if((revision&1) || !slotFiltering(f))continue;
        const auto count=(std::min)(f.count.load(),f.shapes.size());
        std::size_t lo=0,hi=count;const auto key=reinterpret_cast<std::uintptr_t>(shape);
        while(lo<hi){const auto middle=lo+(hi-lo)/2;const auto value=f.shapes[middle].load();if(value<key)lo=middle+1;else hi=middle;}
        const bool match=lo<count && f.shapes[lo].load()==key;
        const auto root=f.root.load();
        if(match && root && descendant(shape,reinterpret_cast<const RE::NiAVObject*>(root)) && revision==f.revision.load(std::memory_order_acquire))return true;
    }
    return false;
}
}
