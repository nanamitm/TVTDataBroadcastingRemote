param(
    [string]$Qt = 'C:\Qt\6.11.1\mingw_64',
    [string]$Compiler = 'C:\Qt\Tools\mingw1310_64\bin',
    [string]$QtSources = 'C:\Qt\6.11.1\Src',
    [string]$OutputDirectory,
    [switch]$ServerOnly
)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
if (-not $OutputDirectory) { $OutputDirectory = Join-Path $root 'build/package/windows-x64' }
$destination = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
if (Test-Path -LiteralPath $destination) {
    # Clear only an earlier package of this script, never an unrelated folder.
    $isPackage = (Test-Path -LiteralPath (Join-Path $destination 'tvt-remote-server.exe')) -and
        (Test-Path -LiteralPath (Join-Path $destination 'qt.conf'))
    if (@(Get-ChildItem -LiteralPath $destination -Force).Count -gt 0 -and -not $isPackage) {
        throw "Output directory is not empty and holds no earlier package: $destination"
    }
    Remove-Item -LiteralPath $destination -Recurse -Force
}
New-Item -ItemType Directory -Path $destination -Force | Out-Null
$savedPath = $env:PATH
try {
    $env:PATH = "$Qt\bin;$Compiler;" + $env:PATH
    $programs = if ($ServerOnly) { @('tvt-remote-server') } else { @('tvt-remote', 'tvt-remote-server', 'tvt-remote-demo', 'tvt-remote-native-demo') }
    foreach ($name in $programs) {
        Copy-Item -LiteralPath "$root/build/windows/$name.exe" -Destination $destination
    }
    if ($ServerOnly) {
        & "$Qt/bin/windeployqt.exe" --release --compiler-runtime --no-translations "$destination/tvt-remote-server.exe"
        if ($LASTEXITCODE -ne 0) { throw 'Qt deployment failed' }
        "[Paths]`nPrefix=.`nPlugins=.`n" | Set-Content -LiteralPath "$destination/qt.conf" -Encoding ascii
    } else {
        & "$Qt/bin/windeployqt.exe" --release --compiler-runtime --no-translations --qmldir "$root/src/app" `
            "$destination/tvt-remote.exe" "$destination/tvt-remote-server.exe" "$destination/tvt-remote-demo.exe"
        if ($LASTEXITCODE -ne 0) { throw 'Qt deployment failed' }
        "[Paths]`nPrefix=.`nPlugins=.`nQmlImports=.`n" | Set-Content -LiteralPath "$destination/qt.conf" -Encoding ascii
    }
    # Enables the app's --screenshot path for headless UI checks as well.
    New-Item -ItemType Directory -Path "$destination/platforms" -Force | Out-Null
    Copy-Item -LiteralPath "$Qt/plugins/platforms/qoffscreen.dll" -Destination "$destination/platforms" -Force
    New-Item -ItemType Directory -Path "$destination/licenses/Qt", "$destination/docs" -Force | Out-Null
    Copy-Item -LiteralPath "$root/README.md", "$root/LICENSE", "$root/CONTRIBUTING.md" -Destination $destination
    foreach ($directory in 'docs', 'sdk', 'examples') {
        New-Item -ItemType Directory -Path "$destination/$directory" -Force | Out-Null
        Get-ChildItem -LiteralPath "$root/$directory" | Copy-Item -Destination "$destination/$directory" -Recurse -Force
    }
    if (-not $ServerOnly) {
        New-Item -ItemType Directory -Path "$destination/third_party/nlohmann" -Force | Out-Null
        Copy-Item -LiteralPath "$root/third_party/nlohmann/json.hpp" -Destination "$destination/third_party/nlohmann/json.hpp" -Force
    }
    Get-ChildItem -LiteralPath "$QtSources/qtbase/LICENSES" -File | Copy-Item -Destination "$destination/licenses/Qt"
    Copy-Item -LiteralPath "$root/THIRD_PARTY_NOTICES.md" -Destination $destination
    Write-Output "Windows package: $destination"
} finally {
    $env:PATH = $savedPath
}
