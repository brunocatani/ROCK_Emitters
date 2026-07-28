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
$policy = Read-Source $Root 'src/runtime/LaserPolicy.cpp'
$cmake = Read-Source $Root 'CMakeLists.txt'
$loaderGate = Read-Source $Root 'cmake/VerifyFo4VrLoader.cmake'
$providerHeader = Read-Source $RockRoot 'src/api/ROCKProviderApi.h'
$providerSource = Read-Source $RockRoot 'src/api/ROCKProviderApi.cpp'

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

Require-Match 'Runtime' $runtime `
    'ROCK_PROVIDER_API_V1_WORLD_RAYCASTS_TABLE_BYTES[\s\S]*supportsWorldRaycastsV1\(\)[\s\S]*WorldRaycasts' `
    'The consumer must negotiate the appended V1 raycast slot and capability.'
Require-Match 'Runtime' $runtime `
    'copyWeaponEmittersV1[\s\S]*getEquippedWeaponGripStateV1[\s\S]*queryWorldRaycastV1[\s\S]*publishDebugOverlayV1' `
    'Laser drawing must flow from ROCK emitter values through ROCK raycasts into ROCK debug lines.'
Require-Match 'Runtime' $runtime `
    'kRayStartBiasGame[\s\S]*request\.startGame[\s\S]*request\.directionGame' `
    'The ray must use a small forward self-hit bias without moving the visible beam origin.'
Require-Match 'Runtime' $runtime `
    'LaserSight[\s\S]*LaserFlashlightCombo[\s\S]*NonExclusive[\s\S]*AttachOnly' `
    'Both laser module classes must receive non-exclusive attach-only grip targets.'
Require-Match 'Runtime' $runtime `
    'SuppressHeldWeaponTriggerEquip[\s\S]*SuppressOpenVrGameInput[\s\S]*getRawWandButtonStateV1' `
    'A gripped laser must claim the same hand trigger before interpreting its raw level state.'
Require-Match 'Policy' $policy `
    'if\s*\(!eligible\s*\|\|\s*!available\)[\s\S]*if\s*\(!held\)[\s\S]*_armed\s*=\s*true[\s\S]*risingEdge' `
    'Trigger toggles must be release-to-arm and rising-edge based.'
Reject-Match 'Runtime' $runtime `
    'snapshot\.(bhkWorld|hknpWorld)|snapshot->(bhkWorld|hknpWorld)|reinterpret_cast<[^>]*(bhkWorld|hknpWorld)' `
    'The addon must never dereference ROCK legacy physics witnesses.'
Require-Match 'Runtime' $runtime `
    'std::array<[\s\S]{0,160}RockProviderWeaponEmitterV1[\s\S]{0,160}ROCK_PROVIDER_MAX_WEAPON_EMITTERS_V1' `
    'Emitter snapshots must use bounded fixed storage.'

Require-Match 'Provider header' $providerHeader `
    'RockProviderConsumerCapabilityV1[\s\S]*WorldRaycasts\s*=\s*1u\s*<<\s*25' `
    'ROCK V1 must expose the owner capability consumed by this addon.'
Require-Match 'Provider header' $providerHeader `
    'RockProviderFeatureBit2V1[\s\S]*WorldRaycasts\s*=\s*1u\s*<<\s*31' `
    'ROCK V1 must expose a feature bit for the appended raycast slot.'
Require-Match 'Provider source' $providerSource `
    'apiQueryWorldRaycastV1[\s\S]{0,2200}onAnimationOwnerThread\(\)[\s\S]{0,2500}worldRaycastCount[\s\S]{0,600}CapacityFull' `
    'ROCK must enforce owner thread and per-frame quota before the native query.'

if ($failures.Count -gt 0) {
    Write-Host 'ROCKEmittersSourceTests failed:' -ForegroundColor Red
    foreach ($failure in $failures) {
        Write-Host " - $failure"
    }
    exit 1
}

Write-Host 'ROCKEmittersSourceTests passed.' -ForegroundColor Green
