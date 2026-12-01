param(
    [string]$Zig = 'zig',
    [ValidateSet('VideoModes', 'MenuShortcut')]
    [string]$Module = 'VideoModes',
    [string]$OutputDirectory = (Join-Path $PSScriptRoot 'build')
)

$ErrorActionPreference = 'Stop'
$target = 'aarch64-linux-gnu.2.17'
if ($Module -eq 'MenuShortcut') {
    $name = 'pilot_menu_ui'
    $source = Join-Path $PSScriptRoot 'modules/menu_shortcut/pilot_menu_ui.c'
} else {
    $name = 'pilot_video_modes'
    $source = Join-Path $PSScriptRoot 'modules/video_modes/pilot_video_modes.c'
}
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$object = Join-Path $OutputDirectory "$name.o"
$binary = Join-Path $OutputDirectory "$name.so"

$compile = @(
    '-target', $target, '-std=c11', '-O2', '-mcpu=generic', '-mno-outline-atomics',
    '-fno-stack-protector', '-fPIC', '-fvisibility=hidden', '-Wall', '-Wextra', '-Werror',
    '-I', (Join-Path $PSScriptRoot 'patch'),
    '-I', (Join-Path $PSScriptRoot 'sdk'),
    '-I', (Join-Path $PSScriptRoot 'modules/menu_ui'),
    '-c', $source, '-o', $object
)
& $Zig cc @compile
if ($LASTEXITCODE -ne 0) { throw 'Compilation failed.' }

$link = @(
    '-target', $target, '-shared', '-nostdlib', '-Wl,--no-undefined',
    '-Wl,--no-as-needed', '-Wl,--build-id=none', '-Wl,--strip-debug',
    "-Wl,-soname,$name.so", '-o', $binary, $object,
    '-lpthread', '-ldl', '-lc'
)
& $Zig cc @link
if ($LASTEXITCODE -ne 0) { throw 'Linking failed.' }
