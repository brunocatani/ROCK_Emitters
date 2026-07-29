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
$dotScene = Read-Source $Root 'src/runtime/LaserDotScene.cpp'
$dotSceneHeader = Read-Source $Root 'src/runtime/LaserDotScene.h'
$config = Read-Source $Root 'src/runtime/EmitterConfig.cpp'
$configHeader = Read-Source $Root 'src/runtime/EmitterConfig.h'
$cmake = Read-Source $Root 'CMakeLists.txt'
$loaderGate = Read-Source $Root 'cmake/VerifyFo4VrLoader.cmake'
$providerHeader = Read-Source $RockRoot 'src/api/ROCKProviderApi.h'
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
    'ROCK_PROVIDER_API_V1_WORLD_RAYCASTS_TABLE_BYTES[\s\S]*supportsEquippedWeaponGripStateV1\([\s\S]*supportsDebugOverlayPublicationV1\([\s\S]*supportsWorldRaycastsV1\(\)' `
    'The consumer must negotiate only the ROCK services needed for the universal muzzle ray.'
Require-Match 'Runtime muzzle query' $runtime `
    'getEquippedWeaponGripStateV1[\s\S]*MuzzleWorldValid[\s\S]*buildMuzzleRay\(\s*toVector\(weaponState\.muzzleOriginGame\),\s*toVector\(weaponState\.muzzleDirectionGame\)' `
    'Each frame must consume ROCK muzzle origin and direction only when the validity flag is set.'
Require-Match 'Runtime exact raycast publication' $runtime `
    'request\.startGame\s*=\s*\{\s*ray\.visualOrigin\.x,\s*ray\.visualOrigin\.y,\s*ray\.visualOrigin\.z[\s\S]*queryWorldRaycastV1[\s\S]*_laserDot\.show\(dotPose\)[\s\S]*publishDebugOverlayV1' `
    'The shared production-dot and debug raycast must start from the exact visible muzzle origin.'
if ([regex]::Matches($runtime, 'queryWorldRaycastV1\s*\(').Count -ne 1) {
    $failures.Add('Runtime: the universal test must contain exactly one world-raycast call site.')
}
Require-Match 'Runtime fixed storage' $runtime `
    'kMaxDebugLines\s*=\s*5[\s\S]*std::array<[\s\S]{0,160}RockProviderDebugOverlayLineV1[\s\S]{0,160}kMaxDebugLines' `
    'The single ray and impact marker must use bounded fixed storage.'
Require-Match 'Runtime production dot' $runtime `
    'settings\.dotEnabled\s*&&\s*raycast\.hit\s*!=\s*0[\s\S]*buildLaserDotPose\([\s\S]*raycast\.hitDistanceGame[\s\S]*settings\.dotRadiusGame[\s\S]*settings\.dotSurfaceOffsetGame[\s\S]*_laserDot\.show\(dotPose\)' `
    'A valid raycast hit and its distance must drive the independently enabled production dot.'
Require-Match 'Runtime footprint diagnostic' $runtime `
    'stage=dot-visible[\s\S]*configuredRadius=\{:\.3f\}[\s\S]*renderRadius=\{:\.3f\}[\s\S]*dotPose\.configuredRadiusGame[\s\S]*dotPose\.renderRadiusGame' `
    'The bounded visible-stage diagnostic must report both configured and stabilized radii.'
Require-Match 'Runtime debug isolation' $runtime `
    'if\s*\(!settings\.debugVisualizer\)\s*\{\s*clearOverlay\(\);\s*return;\s*\}[\s\S]*publishDebugOverlayV1' `
    'The ROCK visualizer must remain available but independent from production rendering.'
Require-Match 'Runtime scene reset' ($runtime + $runtimeHeader) `
    '_worldGeneration\s*!=\s*snapshot\.worldGeneration[\s\S]*_laserDot\.reset\(\)[\s\S]*LaserDotScene _laserDot' `
    'World-generation changes must release the persistent scene object safely.'
Require-Match 'Runtime bounded stage diagnostics' ($runtime + $runtimeHeader) `
    '_weaponDiagnosticMask\s*=\s*0[\s\S]*logDiagnosticOnce[\s\S]*_weaponDiagnosticMask\s*&\s*stage[\s\S]*_weaponDiagnosticMask\s*\|=\s*stage' `
    'Each weapon generation must log the deepest failed or visible laser stage once without per-frame spam.'
foreach ($diagnosticStage in @(
        'stage=grip-query-failed',
        'stage=muzzle-unavailable',
        'stage=ray-invalid',
        'stage=raycast-miss',
        'stage=dot-pose-invalid',
        'stage=dot-scene-rejected',
        'stage=dot-visible'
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
    'kDiscSegments\s*=\s*16[\s\S]*kDiscLayerCount\s*=\s*3[\s\S]*BSTriShape[\s\S]*CreateTriShape[\s\S]*createTriShape\([\s\S]*NiAlphaProperty' `
    'The production marker must be a bounded three-layer procedural scene mesh.'
Require-Match 'Dot verified factories' $dotScene `
    'kCreateTriShapeSlot\s*=\s*2[\s\S]*kCreateDefaultEffectPropertySlot\s*=\s*42[\s\S]*kCreateTriShapeRva\s*=\s*0x29389E0[\s\S]*kCreateDefaultEffectPropertyRva\s*=\s*0x2939800[\s\S]*REL::ID\(583240\)[\s\S]*REL::ID\(187043\)' `
    'FO4VR scene factories must fail closed against the verified 1.2.72 vtable and function addresses.'
Require-Match 'Dot scene shader ownership' $dotScene `
    'NiPointer<RE::NiShadeProperty>\s+effectProperty[\s\S]*kVertexAlpha[\s\S]*kVertexColors[\s\S]*kOwnEmit[\s\S]*kNoFade[\s\S]*kTwoSided[\s\S]*kZBufferTest[\s\S]*flags\.reset\([\s\S]*kZBufferWrite[\s\S]*properties\[0\]\s*=\s*std::move\(alphaProperty\)[\s\S]*properties\[1\]\s*=\s*std::move\(effectProperty\)' `
    'The shape must retain smart-pointer-owned shader state, depth-test against the world, and avoid translucent depth writes.'
Require-Match 'Dot additive intensity' $dotScene `
    'kDiscLayers[\s\S]*1\.0f[\s\S]*0\.15f[\s\S]*0\.42f[\s\S]*0\.55f[\s\S]*0\.14f[\s\S]*SetSrcBlendMode\(\s*RE::NiAlphaProperty::AlphaFunction::kSrcAlpha\)[\s\S]*SetDestBlendMode\(\s*RE::NiAlphaProperty::AlphaFunction::kOne\)' `
    'The visible marker must keep its broad additive halo below HDR white while concentrating energy into the core.'
Require-Match 'Dot stable angular footprint' $dotPolicy `
    'kStableFootprintDistanceGame\s*=\s*300\.0f[\s\S]*renderRadiusFor\([\s\S]*std::max\(\s*1\.0f,\s*hitDistanceGame\s*/\s*kStableFootprintDistanceGame[\s\S]*\.configuredRadiusGame\s*=\s*radiusGame[\s\S]*\.renderRadiusGame\s*=\s*renderRadiusGame' `
    'The far dot must replace subpixel collapse with a small distance-stabilized geometry footprint.'
Require-Match 'Dot bounded HDR material' $dotScene `
    'kEffectMaterialBaseColorScaleOffset\s*=\s*0x74[\s\S]*kLaserDotEmissionScale\s*=\s*4\.0f[\s\S]*SetMaterial\(sharedMaterial,\s*true\)[\s\S]*uniqueMaterial\s*==\s*sharedMaterial[\s\S]*std::memcpy\([\s\S]*kEffectMaterialBaseColorScaleOffset[\s\S]*kLaserDotEmissionScale' `
    'The marker must clone the shared effect material before applying one bounded fixed FO4VR RGB scale.'
Reject-Match 'Dot superseded bloom compensation' ($dotPolicy + $dotScene + $runtime) `
    'kMaximumEmissionScale|emissionScaleFor|pose\.emissionScale|setLaserDotEmissionScale|50\.0f' `
    'Distance-driven HDR amplification must not remain as a hidden or fallback rendering path.'
Require-Match 'Dot scene attachment' $dotScene `
    'PlayerCharacter::GetSingleton\(\)[\s\S]*data3D->IsNode\(\)[\s\S]*AttachChild\([\s\S]*desiredWorld\.scale\s*=\s*pose\.renderRadiusGame[\s\S]*worldToParentLocal\(_parent->world,\s*desiredWorld\)[\s\S]*NiUpdateData\s+updateData\{\}[\s\S]*UpdateWorldData\(std::addressof\(updateData\)\)[\s\S]*updateWorldBound\(_shape\.get\(\)\)[\s\S]*setAppCulled\(_shape\.get\(\),\s*false\)' `
    'The dot must render in the live world scene and update only its transform and visibility.'
Require-Match 'Dot FO4VR virtual dispatch' $dotScene `
    'RelocateVirtual<SetMaterialNeedsUpdate>\(\s*0x2B,\s*0x2E[\s\S]*RelocateVirtual<SetAppCulled>\(\s*0x2D,\s*0x30[\s\S]*RelocateVirtual<UpdateWorldBound>\(\s*0x33,\s*0x36' `
    'FO4VR scene calls must account for the three NiAVObject vtable entries added before controller updates.'
Reject-Match 'Dot unsafe direct virtual dispatch' $dotScene `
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

Require-Match 'Config active path' $config `
    'FOLDERID_Documents[\s\S]*My Games[\s\S]*Fallout4VR[\s\S]*ROCK_Emitters_Config[\s\S]*ROCK_Emitters\.ini' `
    'The plugin must resolve the documented active Fallout 4 VR config path.'
Require-Match 'Config service loop' $runtime `
    '_config\.initialize\(\)[\s\S]*_config\.poll\(\)[\s\S]*sleep_for\(250ms\)' `
    'The service thread must initialize and poll the INI outside the frame callback.'
Require-Match 'Config atomic publication' ($configHeader + $config + $runtime) `
    'std::atomic_uint64_t _settingsRevision[\s\S]*EmitterSettings EmitterConfig::snapshot\(\)[\s\S]*before\s*==\s*after[\s\S]*_config\.snapshot\(\)' `
    'The frame callback must consume one coherent atomically published settings snapshot.'
Require-Match 'Config key' $config `
    '\[Main\][\s\S]*bEnabled\s*=\s*true[\s\S]*bDotEnabled\s*=\s*true[\s\S]*bDebugVisualizer\s*=\s*false[\s\S]*fDotRadius\s*=\s*0\.55[\s\S]*fDotSurfaceOffset\s*=\s*0\.05[\s\S]*parseBool[\s\S]*parseFloat' `
    'The global, production-dot, debug, radius, and surface-offset settings must have safe defaults.'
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
