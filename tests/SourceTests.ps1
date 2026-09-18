param(
    [Parameter(Mandatory = $true)]
    [string]$Root,
    [Parameter(Mandatory = $true)]
    [string]$RockRoot
)

$ErrorActionPreference = 'Stop'
$failures = [System.Collections.Generic.List[string]]::new()

function Read-Source(
    [string]$Base,
    [string]$RelativePath
) {
    $path = Join-Path $Base $RelativePath
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        $failures.Add("Missing source file: $path")
        return ''
    }
    return Get-Content -LiteralPath $path -Raw
}

function Require-Match(
    [string]$Name,
    [string]$Text,
    [string]$Pattern,
    [string]$Message
) {
    if ($Text -notmatch $Pattern) {
        $failures.Add("$Name`: $Message")
    }
}

function Reject-Match(
    [string]$Name,
    [string]$Text,
    [string]$Pattern,
    [string]$Message
) {
    if ($Text -match $Pattern) {
        $failures.Add("$Name`: $Message")
    }
}

$main = Read-Source $Root 'src/ROCKEmittersMain.cpp'
$runtime = Read-Source $Root 'src/runtime/LaserRuntime.cpp'
$runtimeHeader = Read-Source $Root 'src/runtime/LaserRuntime.h'
$policy = Read-Source $Root 'src/runtime/MuzzleRayPolicy.cpp'
$dotPolicy = Read-Source $Root 'src/runtime/LaserDotPolicy.cpp'
$dotPolicyHeader = Read-Source $Root 'src/runtime/LaserDotPolicy.h'
$dotScene = Read-Source $Root 'src/runtime/LaserDotScene.cpp'
$dotSceneHeader = Read-Source $Root 'src/runtime/LaserDotScene.h'
$hitLightScene = Read-Source $Root 'src/runtime/LaserHitLightScene.cpp'
$hitLightSceneHeader = Read-Source $Root 'src/runtime/LaserHitLightScene.h'
$sceneSupport = Read-Source $Root 'src/runtime/Fo4VrScene.h'
$config = Read-Source $Root 'src/runtime/EmitterConfig.cpp'
$configHeader = Read-Source $Root 'src/runtime/EmitterConfig.h'
$cmake = Read-Source $Root 'CMakeLists.txt'
$loaderGate = Read-Source $Root 'cmake/VerifyFo4VrLoader.cmake'
$providerHeader = Read-Source (Join-Path $RockRoot '../../my_frameworks_and_sdks/RPS_SDK/SDK/ROCK/include') 'ROCK/Weapon.h'
$providerGlue = Read-Source $RockRoot 'src/physics-interaction/core/PhysicsInteractionProvider.inl'

Require-Match 'Plugin loader' $main `
    'IsEditor\(\)[\s\S]*REL::Module::IsVR\(\)[\s\S]*requiredRuntime\s*=\s*F4SE::RUNTIME_1_10_138[\s\S]*RuntimeVersion\(\)\s*<\s*requiredRuntime[\s\S]*REL::Module::get\(\)\.version\(\)[\s\S]*executableVersion\s*!=\s*F4SE::RUNTIME_VR_1_2_72' `
    'Query must keep the F4SE compatibility and executable version domains separate.'
Reject-Match 'Plugin loader' $main `
    'RuntimeVersion\(\)\s*[=!<>]+\s*F4SE::RUNTIME_VR' `
    'QueryInterface::RuntimeVersion() must never be compared with a VR executable constant.'
Require-Match 'Configure gate' $cmake `
    'rock_emitters_verify_fo4vr_loader' `
    'Every configure must run the build-enforced FO4VR loader regression.'
Require-Match 'Configure gate implementation' $loaderGate `
    'RuntimeVersion\\\\\(\\\\\)[\s\S]*F4SE::RUNTIME_VR' `
    'The configure gate must reject cross-domain runtime comparisons.'

Require-Match 'Runtime capability negotiation' $runtime `
    '_client\.acquire\(5,_core\)[\s\S]*_client\.acquire\(1,_weapon\)[\s\S]*_client\.acquire\(1,_collision\)[\s\S]*_client\.acquire\(2,_diagnostics\)' `
    'The consumer must negotiate only the ROCK services needed for the universal muzzle ray.'
Require-Match 'Runtime muzzle query' $runtime `
    'getEquippedWeaponGripStateV1[\s\S]*MuzzleWorldValid[\s\S]*buildMuzzleRay\(\s*toVector\(weaponState\.muzzleOriginGame\),\s*toVector\(weaponState\.muzzleDirectionGame\)' `
    'Each frame must consume ROCK muzzle origin and direction only when the validity flag is set.'
Require-Match 'Runtime exact raycast publication' $runtime `
    'request\.startGame\s*=\s*\{\s*ray\.visualOrigin\.x,\s*ray\.visualOrigin\.y,\s*ray\.visualOrigin\.z[\s\S]*queryWorldRaycastV1[\s\S]*resolveDistanceEmissionScale\([\s\S]*_laserDot\.show\(\s*hitPose,\s*effectiveEmissionScale\s*\)[\s\S]*_hitLight\.show\([\s\S]*hitPose[\s\S]*publishDebugOverlayV1' `
    'The dot, hit light, and debug visualizer must share one exact visible-muzzle-origin raycast.'
if ([regex]::Matches($runtime, 'queryWorldRaycastV1\s*\(').Count -ne 1) {
    $failures.Add('Runtime: the universal test must contain exactly one world-raycast call site.')
}
Require-Match 'Runtime fixed storage' $runtime `
    'kMaxDebugLines\s*=\s*5[\s\S]*std::array<[\s\S]{0,160}rock::api::diagnostics::DebugOverlayLineV1[\s\S]{0,160}kMaxDebugLines' `
    'The single ray and impact marker must use bounded fixed storage.'
Require-Match 'Runtime production dot' $runtime `
    'hitEffectEnabled\s*&&\s*raycast\.hit\s*!=\s*0[\s\S]*buildLaserDotPose\([\s\S]*raycast\.hitDistanceGame[\s\S]*settings\.dotRadiusGame[\s\S]*settings\.dotSurfaceOffsetGame[\s\S]*settings\.dotEnabled[\s\S]*resolveDistanceEmissionScale\(\s*raycast\.hitDistanceGame,\s*settings\.dotEmissionScale,\s*settings\.dotNearEmissionScale,\s*effectiveEmissionScale\)[\s\S]*_laserDot\.show\(\s*hitPose,\s*effectiveEmissionScale\s*\)' `
    'A valid raycast hit and distance must drive the bounded range-aware production dot.'
Require-Match 'Runtime production hit light' $runtime `
    'hitEffectEnabled\s*=\s*settings\.dotEnabled\s*\|\|\s*settings\.hitLightEnabled[\s\S]*settings\.hitLightEnabled[\s\S]*_hitLight\.show\(\s*hitPose,\s*settings\.hitLightIntensity,\s*settings[\s\S]{0,120}\.hitLightSurfaceOffsetGame' `
    'The independently enabled point light must reuse the same validated hit pose without another raycast.'
Require-Match 'Runtime footprint diagnostic' $runtime `
    'stage=dot-visible[\s\S]*configuredRadius=\{:\.3f\}[\s\S]*renderRadius=\{:\.3f\}[\s\S]*farEmission=\{:\.3f\}[\s\S]*nearEmission=\{:\.3f\}[\s\S]*effectiveEmission=\{:\.3f\}[\s\S]*hitPose\.configuredRadiusGame[\s\S]*hitPose\.renderRadiusGame[\s\S]*settings\.dotEmissionScale[\s\S]*settings\.dotNearEmissionScale[\s\S]*effectiveEmissionScale' `
    'The bounded visible-stage diagnostic must report both radii and all distance-emission inputs.'
Require-Match 'Runtime debug isolation' $runtime `
    'if\s*\(!settings\.debugVisualizer\)\s*\{\s*clearOverlay\(\);\s*return;\s*\}[\s\S]*publishDebugOverlayV1' `
    'The ROCK visualizer must remain available but independent from production rendering.'
Require-Match 'Runtime scene reset' ($runtime + $runtimeHeader) `
    'void LaserRuntime::resetHitEffects\(\)[\s\S]*_laserDot\.reset\(\)[\s\S]*_hitLight\.reset\(\)[\s\S]*_worldGeneration\s*!=\s*snapshot\.worldGeneration[\s\S]*resetHitEffects\(\)[\s\S]*LaserDotScene _laserDot[\s\S]*LaserHitLightScene _hitLight' `
    'World-generation changes must release both persistent scene objects and renderer registration.'
Require-Match 'Runtime bounded stage diagnostics' ($runtime + $runtimeHeader) `
    '_weaponDiagnosticMask\s*=\s*0[\s\S]*logDiagnosticOnce[\s\S]*_weaponDiagnosticMask\s*&\s*stage[\s\S]*_weaponDiagnosticMask\s*\|=\s*stage' `
    'Each weapon generation must log the deepest failed or visible laser stage once without per-frame spam.'
foreach ($diagnosticStage in @(
        'stage=grip-query-failed',
        'stage=muzzle-unavailable',
        'stage=ray-invalid',
        'stage=raycast-miss',
        'stage=hit-pose-invalid',
        'stage=dot-scene-rejected',
        'stage=dot-visible',
        'stage=hit-light-scene-rejected',
        'stage=hit-light-visible'
    )) {
    Require-Match "Runtime diagnostic $diagnosticStage" $runtime `
        ([regex]::Escape($diagnosticStage)) `
        "The laser trace must distinguish $diagnosticStage."
}
Reject-Match 'Runtime stale emitter route' ($runtime + $runtimeHeader) `
    'copyWeaponEmittersV1|setWeaponPartTargetsV1|getWeaponPartGripStateV1|getRawWandButtonStateV1|HandInputSuppression|TriggerLatch|ModuleState' `
    'The universal test must not retain emitter discovery, part grips, trigger ownership, or module state.'
Reject-Match 'Runtime exact origin' ($runtime + $policy + $dotPolicy) `
    'RayStartBias|startBias|queryStart' `
    'The test raycast and visible beam must both begin at the exact projectile-node barrel tip.'
Reject-Match 'Runtime physics ownership' $runtime `
    'snapshot\.(bhkWorld|hknpWorld)|snapshot->(bhkWorld|hknpWorld)|reinterpret_cast<[^>]*(bhkWorld|hknpWorld)' `
    'The addon must never dereference ROCK legacy physics witnesses.'

Require-Match 'Dot procedural geometry' ($dotScene + $dotSceneHeader) `
    'kSphereSegments\s*=\s*16[\s\S]*kSphereStacks\s*=\s*8[\s\S]*kSphereLayerCount\s*=\s*3[\s\S]*using CreateTriShape[\s\S]*buildSphereMesh\(\)[\s\S]*NiPointer<RE::BSTriShape>[\s\S]*createTriShape\([\s\S]*NiAlphaProperty' `
    'The production marker must be a bounded three-shell procedural sphere.'
Reject-Match 'Dot superseded planar geometry' ($dotScene + $dotPolicy + $dotPolicyHeader) `
    'kDisc|DiscMesh|DiscLayer|buildDiscMesh|tangentX|tangentY' `
    'The surface-aligned planar marker and its obsolete tangent basis must not remain as a fallback.'
Require-Match 'Dot verified factories' $dotScene `
    'kCreateTriShapeSlot\s*=\s*2[\s\S]*kCreateDefaultEffectPropertySlot\s*=\s*42[\s\S]*kCreateTriShapeRva\s*=\s*0x29389E0[\s\S]*kCreateDefaultEffectPropertyRva\s*=\s*0x2939800[\s\S]*REL::ID\(583240\)[\s\S]*REL::ID\(187043\)' `
    'FO4VR scene factories must fail closed against the verified 1.2.72 vtable and function addresses.'
Require-Match 'Dot scene shader ownership' $dotScene `
    'NiPointer<RE::NiShadeProperty>\s+effectProperty[\s\S]*kVertexAlpha[\s\S]*kVertexColors[\s\S]*kOwnEmit[\s\S]*kNoFade[\s\S]*kTwoSided[\s\S]*kZBufferTest[\s\S]*flags\.reset\([\s\S]*kZBufferWrite[\s\S]*properties\[0\]\s*=\s*std::move\(alphaProperty\)[\s\S]*properties\[1\]\s*=\s*std::move\(effectProperty\)' `
    'The shape must retain smart-pointer-owned shader state, depth-test against the world, and avoid translucent depth writes.'
Require-Match 'Dot additive intensity' $dotScene `
    'kSphereLayers[\s\S]*1\.0f[\s\S]*0\.075f[\s\S]*0\.42f[\s\S]*0\.275f[\s\S]*0\.14f[\s\S]*0\.5f[\s\S]*SetSrcBlendMode\(\s*RE::NiAlphaProperty::AlphaFunction::kSrcAlpha\)[\s\S]*SetDestBlendMode\(\s*RE::NiAlphaProperty::AlphaFunction::kOne\)' `
    'The two-sided sphere must keep its broad additive shell below HDR white while concentrating energy into the core.'
Require-Match 'Dot stable angular footprint' $dotPolicy `
    'kStableFootprintDistanceGame\s*=\s*300\.0f[\s\S]*renderRadiusFor\([\s\S]*std::max\(\s*1\.0f,\s*hitDistanceGame\s*/\s*kStableFootprintDistanceGame[\s\S]*\.configuredRadiusGame\s*=\s*radiusGame[\s\S]*\.renderRadiusGame\s*=\s*renderRadiusGame' `
    'The far dot must replace subpixel collapse with a small distance-stabilized geometry footprint.'
Require-Match 'Dot bounded near emission curve' ($dotPolicy + $dotPolicyHeader) `
    'kNearEmissionDistanceGame\s*=\s*150\.0f[\s\S]*kFarEmissionDistanceGame\s*=\s*650\.0f[\s\S]*kMaximumEmissionScale\s*=\s*16\.0f[\s\S]*resolveDistanceEmissionScale\([\s\S]*nearEmissionScale\s*<\s*farEmissionScale[\s\S]*distanceProgress\s*\*\s*distanceProgress[\s\S]*nearEmissionScale\s*\+\s*\(farEmissionScale\s*-\s*nearEmissionScale\)\s*\*\s*farWeight' `
    'Close and medium range may add only a bounded boost that returns exactly to the configured far emission by 650 units.'
Require-Match 'Dot bounded HDR material' $dotScene `
    'kEffectMaterialBaseColorScaleOffset\s*=\s*0x74[\s\S]*writeLaserDotEmissionScale\([\s\S]*emissionScale\s*<\s*1\.0f[\s\S]*emissionScale\s*>\s*16\.0f[\s\S]*std::memcpy\([\s\S]*kEffectMaterialBaseColorScaleOffset[\s\S]*SetMaterial\(sharedMaterial,\s*true\)[\s\S]*uniqueMaterial\s*==\s*sharedMaterial[\s\S]*setMaterialNeedsUpdate\(shape\.get\(\),\s*true\)[\s\S]*updateMaterialEmissionScale\([\s\S]*0x1428CF0E1[\s\S]*_emissionScale\s*=\s*emissionScale' `
    'The marker must uniquely own one bounded RGB scale, dirty it once at creation, and update only the per-draw scalar afterward.'
Reject-Match 'Dot per-frame material rebuild' $dotScene `
    'updateMaterialEmissionScale\([\s\S]{0,2200}setMaterialNeedsUpdate\(' `
    'Distance emission updates must not force a renderer material rebuild in the frame callback.'
Reject-Match 'Dot superseded bloom compensation' ($dotPolicy + $dotScene + $runtime) `
    'pose\.emissionScale|setLaserDotEmissionScale|(?<!\d)50\.0f' `
    'The former unbounded long-range HDR amplification must not remain as a hidden or fallback rendering path.'
Require-Match 'Dot scene attachment' ($sceneSupport + $dotScene) `
    'PlayerCharacter::GetSingleton\(\)[\s\S]*data3D->IsNode\(\)[\s\S]*AttachChild\([\s\S]*pose\.centerGame\.x\s*\+\s*pose\.normal\.x\s*\*\s*pose\.configuredRadiusGame[\s\S]*desiredWorld\.rotate\.entry\[0\]\[0\]\s*=\s*1\.0f[\s\S]*desiredWorld\.scale\s*=\s*pose\.renderRadiusGame[\s\S]*worldToParentLocal\(\s*_parent->world,\s*desiredWorld\)[\s\S]*NiUpdateData\s+updateData\{\}[\s\S]*UpdateWorldData\(std::addressof\(updateData\)\)[\s\S]*updateWorldBound\(_shape\.get\(\)\)[\s\S]*setAppCulled\(_shape\.get\(\),\s*false\)' `
    'The spherical dot must sit one configured radius above the surface, remain rotation-independent, and update only its transform and visibility.'
Require-Match 'Scene FO4VR virtual dispatch' ($dotScene + $hitLightScene + $sceneSupport) `
    'RelocateVirtual<SetMaterialNeedsUpdate>\(\s*0x2B,\s*0x2E[\s\S]*RelocateVirtual<SetAppCulled>\(\s*0x2D,\s*0x30[\s\S]*RelocateVirtual<UpdateWorldBound>\(\s*0x33,\s*0x36' `
    'Both impact effects must share the verified FO4VR NiAVObject virtual dispatch.'
Reject-Match 'Scene unsafe direct virtual dispatch' ($dotScene + $hitLightScene + $sceneSupport) `
    '->(?:SetMaterialNeedsUpdate|SetAppCulled|UpdateWorldBound)\s*\(' `
    'Direct calls use CommonLibF4VR flat slots and can dispatch into ABI-incompatible FO4VR scene functions.'
Reject-Match 'Dot null update data' $dotScene `
    'UpdateWorldData\(nullptr\)' `
    'FO4VR dereferences NiUpdateData during geometry updates; the production dot must never pass null.'
Reject-Match 'Dot external asset dependency' ($dotScene + $dotSceneHeader) `
    'loadNif|\.nif|copyWeaponEmittersV1' `
    'The production dot must not depend on a fixed NIF emitter or weapon-part discovery.'
Reject-Match 'Dot compositor bypass' ($dotScene + $dotSceneHeader) `
    'IDXGI|ID3D11|OpenVR|Submit\(|publishDebugOverlayV1' `
    'The production dot must use the depth-tested game scene, not a compositor overlay.'

Require-Match 'Hit light audited layout' $hitLightScene `
    'Fo4VrPointLightLayout[\s\S]*ambient\)\s*==\s*0x160[\s\S]*diffuse\)\s*==\s*0x16C[\s\S]*specular\)\s*==\s*0x178[\s\S]*dimmer\)\s*==\s*0x184[\s\S]*modelBound\)\s*==\s*0x190[\s\S]*constantAttenuation\)\s*==\s*0x1B0[\s\S]*linearAttenuation\)\s*==\s*0x1B4[\s\S]*quadraticAttenuation\)\s*==\s*0x1B8[\s\S]*sizeof\(Fo4VrPointLightLayout\)\s*==\s*0x1D0' `
    'Production writes must remain bounded to the independently audited FO4VR NiPointLight layout.'
Require-Match 'Hit light verified bindings' $hitLightScene `
    'kCreatePointLightRva\s*=\s*0x1C27DB0[\s\S]*kRegisterRendererLightRva\s*=\s*0x27E9C30[\s\S]*kUnregisterRendererLightRva\s*=\s*0x27EA6F0[\s\S]*kSceneGraphSingletonRva\s*=\s*0x6879520[\s\S]*496353[\s\S]*1029787[\s\S]*1158402[\s\S]*1327069[\s\S]*pointLightVtable' `
    'The native factory, concrete vtable, renderer proxy, and scene graph must fail closed against FO4VR 1.2.72.'
Require-Match 'Hit light non-shadow registration' $hitLightScene `
    'NiPointer<RE::NiRefObject>\s+rendererProxy[\s\S]*registerRendererLight\([\s\S]*bindings\.sceneGraph,[\s\S]*light\.get\(\),[\s\S]*true' `
    'The persistent source light must retain the native basic BSLight renderer proxy.'
Require-Match 'Hit light persistent lifecycle' ($hitLightScene + $hitLightSceneHeader) `
    'if\s*\(_light\s*&&\s*_rendererProxy\s*&&\s*_sceneGraph\)[\s\S]*AttachChild\(_light\.get\(\),\s*true\)[\s\S]*setPointLightDimmer\(_light\.get\(\),\s*intensity\)[\s\S]*UpdateWorldData\(std::addressof\(updateData\)\)[\s\S]*unregisterRendererLight\([\s\S]*DetachChild\(_light\.get\(\)[\s\S]*_rendererProxy\.reset\(\)[\s\S]*_light\.reset\(\)' `
    'One light must be reused per frame and deterministically unregistered, detached, and released on reset.'
Require-Match 'Hit light bounded binding diagnostics' $hitLightScene `
    'failureAlreadyLogged\s*=\s*_factoryFailureLogged[\s\S]*reset\(\)[\s\S]*_factoryFailureLogged\s*=\s*failureAlreadyLogged[\s\S]*if\s*\(!_factoryFailureLogged\)[\s\S]*_factoryFailureLogged\s*=\s*true' `
    'A failed native binding must log once rather than format an error every frame.'
Require-Match 'Hit light surface placement' $hitLightScene `
    'pose\.centerGame\.x\s*\+\s*pose\.normal\.x\s*\*\s*surfaceOffsetGame[\s\S]*pose\.centerGame\.y\s*\+\s*pose\.normal\.y\s*\*\s*surfaceOffsetGame[\s\S]*pose\.centerGame\.z\s*\+\s*pose\.normal\.z\s*\*\s*surfaceOffsetGame' `
    'The light must remain outside the hit surface so terrain cannot swallow its illumination.'
Require-Match 'Hit light steady red output' $hitLightScene `
    'ambient\s*=\s*\{\s*0\.0f,\s*0\.0f,\s*0\.0f\s*\}[\s\S]*diffuse\s*=\s*\{\s*1\.0f,\s*0\.012f,\s*0\.0f\s*\}[\s\S]*constantAttenuation\s*=\s*0\.0f[\s\S]*linearAttenuation\s*=\s*1\.0f[\s\S]*quadraticAttenuation\s*=\s*2\.0f' `
    'The impact light must use a steady red color and the verified native attenuation defaults.'
Reject-Match 'Hit light external or shadow dependency' ($hitLightScene + $hitLightSceneHeader) `
    '\.nif|loadNif|BSShadowFrustumLight|BSShadowParabolicLight|Flicker|flicker' `
    'The dynamic hit light must not depend on an asset, flicker path, or shadow-light class.'

Require-Match 'Config active path' $config `
    'FOLDERID_Documents[\s\S]*My Games[\s\S]*Fallout4VR[\s\S]*Mods_Config[\s\S]*ROCK_Emitters[\s\S]*ROCK_Emitters\.ini' `
    'The plugin must resolve the documented active Fallout 4 VR config path.'
Require-Match 'Config service loop' $runtime `
    '_config\.initialize\(\)[\s\S]*_config\.poll\(\)[\s\S]*sleep_for\(250ms\)' `
    'The service thread must initialize and poll the INI outside the frame callback.'
Require-Match 'Config atomic publication' ($configHeader + $config + $runtime) `
    'std::atomic_uint64_t _settingsRevision[\s\S]*EmitterSettings EmitterConfig::snapshot\(\)[\s\S]*before\s*==\s*after[\s\S]*_config\.snapshot\(\)' `
    'The frame callback must consume one coherent atomically published settings snapshot.'
Require-Match 'Config key' $config `
    '\[Main\][\s\S]*bEnabled\s*=\s*true[\s\S]*bDotEnabled\s*=\s*true[\s\S]*bHitLightEnabled\s*=\s*true[\s\S]*bDebugVisualizer\s*=\s*false[\s\S]*fDotRadius\s*=\s*0\.55[\s\S]*fDotEmissionScale\s*=\s*8\.0[\s\S]*fDotNearEmissionScale\s*=\s*16\.0[\s\S]*fDotSurfaceOffset\s*=\s*0\.05[\s\S]*fHitLightIntensity\s*=\s*2\.0[\s\S]*fHitLightSurfaceOffset\s*=\s*0\.75[\s\S]*parseBool[\s\S]*parseFloat' `
    'The global, dot, hit-light, debug, emission, intensity, radius, and surface-offset settings must have safe defaults.'
Require-Match 'Config atomic dot-emission publication' ($configHeader + $config + $runtime) `
    'std::atomic<float> _dotEmissionScale[\s\S]*std::atomic<float> _dotNearEmissionScale[\s\S]*\.dotEmissionScale\s*=[\s\S]*_dotEmissionScale\.load[\s\S]*\.dotNearEmissionScale\s*=[\s\S]*_dotNearEmissionScale\.load[\s\S]*_dotEmissionScale\.store[\s\S]*_dotNearEmissionScale\.store[\s\S]*settings\.dotEmissionScale[\s\S]*settings\.dotNearEmissionScale' `
    'Both live bounded emission endpoints must participate in the coherent atomic snapshot and rendering path.'
Require-Match 'Config atomic hit-light publication' ($configHeader + $config) `
    'std::atomic_bool _hitLightEnabled[\s\S]*std::atomic<float> _hitLightIntensity[\s\S]*_hitLightSurfaceOffsetGame[\s\S]*\.hitLightEnabled\s*=[\s\S]*\.hitLightIntensity\s*=[\s\S]*\.hitLightSurfaceOffsetGame\s*=' `
    'All live hit-light settings must participate in the coherent atomic snapshot.'
Require-Match 'Config deploy' $cmake `
    'copy_directory[\s\S]*data/mod' `
    'The custom-fast deployment must include the packaged INI reference.'

Require-Match 'Provider muzzle fields' $providerHeader `
    'MuzzleWorldValid\s*=\s*1u\s*<<\s*7[\s\S]*muzzleOriginGame[\s\S]*muzzleDirectionGame[\s\S]*reserved\[2\]' `
    'ROCK V1 must expose muzzle values from reserved grip-state storage without a version bump.'
Require-Match 'Provider muzzle authority' $providerGlue `
    'getEquippedProjectileNode\(\)[\s\S]*projectileNode->world[\s\S]*rotate\.entry\[1\]\[0\][\s\S]*rotate\.entry\[1\]\[1\][\s\S]*rotate\.entry\[1\]\[2\][\s\S]*muzzleDirection\s*/=\s*directionLength[\s\S]*MuzzleWorldValid' `
    'ROCK must source the exact barrel tip and normalized +Y bullet axis from the equip-time projectile node.'
Reject-Match 'Provider first-shot dependency' $providerGlue `
    'getEquippedMuzzleFlashNodes|muzzleFlash' `
    'ROCK muzzle publication must not depend on first-shot muzzle-flash presentation state.'

if ($failures.Count -gt 0) {
    Write-Host 'ROCKEmittersSourceTests failed:' -ForegroundColor Red
    foreach ($failure in $failures) {
        Write-Host " - $failure"
    }
    exit 1
}

Write-Host 'ROCKEmittersSourceTests passed.' -ForegroundColor Green
