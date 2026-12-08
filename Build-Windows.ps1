param([string]$Output = "$PSScriptRoot\dist")
$ErrorActionPreference = 'Stop'
$root = Join-Path ([System.IO.Path]::GetTempPath()) "concertami-obs-sdk-33.0.2"
New-Item -ItemType Directory -Force $root | Out-Null
$version = '33.0.2'
$qtVersion = '2026-10-23'
$browserCommit = '08a0ada1d77b7003735823ff07cf1be1fb427ac1'
$ProgressPreference = 'SilentlyContinue'

function Fetch($Url, $Name) {
    $file = Join-Path $root $Name
    if (!(Test-Path $file)) {
        Invoke-WebRequest $Url -OutFile "$file.download"
        Move-Item "$file.download" $file
    }
    return $file
}
function RequireSuccess($Operation) {
    if ($LASTEXITCODE -ne 0) { throw "$Operation failed ($LASTEXITCODE)" }
}

$sources = Fetch "https://github.com/obsproject/obs-studio/archive/refs/tags/$version.tar.gz" 'obs.tar.gz'
tar -xzf $sources -C $root
RequireSuccess 'Extract OBS source'
$qtZip = Fetch "https://github.com/obsproject/obs-deps/releases/download/$qtVersion/windows-deps-qt6-$qtVersion-x64.zip" 'qt.zip'
if ((Get-FileHash $qtZip -Algorithm SHA256).Hash -ne '78cd7a138464bb6edcdd3b85fcd63a5a7c69e369629963f3bc395bab74fb3f47') {
    throw 'OBS Qt archive checksum mismatch'
}
$qt = Join-Path $root 'qt'
Expand-Archive -LiteralPath $qtZip -DestinationPath $qt -Force
$null = Fetch "https://raw.githubusercontent.com/obsproject/obs-browser/$browserCommit/panel/browser-panel.hpp" 'browser-panel.hpp'
$simde = Fetch 'https://github.com/simd-everywhere/simde/archive/refs/tags/v0.8.2.tar.gz' 'simde.tar.gz'
tar -xzf $simde -C $root
RequireSuccess 'Extract SIMDe'

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'Visual Studio C++ Build Tools were not found' }
$vc = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Directory | Sort-Object Name -Descending | Select-Object -First 1
$lib = Join-Path $vc.FullName 'bin\Hostx64\x64\lib.exe'
$imports = Join-Path $root 'imports'
New-Item -ItemType Directory -Force $imports | Out-Null
$exports = @{
    'obs' = @('blog', 'bfree', 'obs_get_module', 'obs_get_module_lib', 'os_dlsym', 'obs_data_create',
        'obs_data_get_string', 'obs_data_release', 'obs_data_set_string', 'obs_data_set_int',
        'obs_data_create_from_json', 'obs_data_get_json', 'obs_get_encoder_codec', 'obs_video_active',
        'config_get_string', 'config_get_uint', 'config_has_user_value', 'config_remove_value',
        'config_save_safe', 'config_set_string', 'obs_service_create', 'obs_service_get_settings',
        'obs_service_get_type', 'obs_service_release')
    'obs-frontend-api' = @('obs_frontend_add_dock_by_id', 'obs_frontend_remove_dock',
        'obs_frontend_add_event_callback', 'obs_frontend_remove_event_callback', 'obs_frontend_get_main_window',
        'obs_frontend_get_current_profile', 'obs_frontend_get_streaming_service', 'obs_frontend_set_streaming_service',
        'obs_frontend_save_streaming_service', 'obs_frontend_streaming_active', 'obs_frontend_recording_active',
        'obs_frontend_replay_buffer_active', 'obs_frontend_virtualcam_active',
        'obs_frontend_get_current_profile_path', 'obs_frontend_get_profile_config')
}
foreach ($dll in $exports.Keys) {
    $def = Join-Path $imports "$dll.def"
    @("LIBRARY $dll.dll", 'EXPORTS') + $exports[$dll] | Set-Content -Encoding ascii $def
    & $lib /nologo /machine:x64 "/def:$def" "/out:$imports\$dll.lib"
    RequireSuccess "Create $dll import library"
}

$build = Join-Path $root 'build'
cmake -S $PSScriptRoot -B $build -A x64 "-DCMAKE_PREFIX_PATH=$qt" "-DOBS_SOURCE=$root\obs-studio-$version" "-DOBS_BROWSER_HEADERS=$root" "-DSIMDE_HEADERS=$root\simde-0.8.2" "-DOBS_LIBRARIES=$imports"
RequireSuccess 'Configure plugin'
cmake --build $build --config Release
RequireSuccess 'Compile plugin'
cmake --install $build --config Release --prefix $Output
RequireSuccess 'Install plugin into staging folder'
