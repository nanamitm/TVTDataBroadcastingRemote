param(
    [Parameter(Mandatory)][string]$SigningPropertiesPath,
    [string]$Repository = 'nanamitm/TVTDataBroadcastingRemote',
    [string]$Keytool = 'C:\Program Files\Android\Android Studio\jbr\bin\keytool.exe'
)
$ErrorActionPreference = 'Stop'
function Unescape-JavaPropertyValue([string]$Value) {
    $trimmed = $Value.TrimStart()
    $sb = [Text.StringBuilder]::new($trimmed.Length)
    for ($i = 0; $i -lt $trimmed.Length; $i++) {
        if ($trimmed[$i] -eq '\' -and $i + 1 -lt $trimmed.Length) {
            $next = $trimmed[++$i]
            switch ($next) {
                'n' { [void]$sb.Append("`n") }
                'r' { [void]$sb.Append("`r") }
                't' { [void]$sb.Append("`t") }
                default { [void]$sb.Append($next) }
            }
        } else {
            [void]$sb.Append($trimmed[$i])
        }
    }
    return $sb.ToString()
}
$propertiesFile = (Resolve-Path -LiteralPath $SigningPropertiesPath).Path
$signing = @{}
foreach ($line in [IO.File]::ReadAllLines($propertiesFile)) {
    if ($line -match '^\s*[#!]') { continue }
    if ($line -match '^\s*([^=]+)=(.*)$') { $signing[$matches[1].Trim()] = Unescape-JavaPropertyValue $matches[2] }
}
foreach ($name in 'storeFile', 'storePassword', 'keyAlias', 'keyPassword') {
    if ([string]::IsNullOrWhiteSpace($signing[$name])) { throw "Signing property missing: $name" }
}
$store = $signing.storeFile
if (-not [IO.Path]::IsPathRooted($store)) { $store = Join-Path (Split-Path $propertiesFile) $store }
$store = (Resolve-Path -LiteralPath $store).Path
$gh = (Get-Command gh -ErrorAction Stop).Source
$keytoolPath = (Get-Command $Keytool -ErrorAction Stop).Source
$certificate = [IO.Path]::GetTempFileName()
$previousPassword = $env:TVTREMOTE_KEYSTORE_STORE_PASSWORD
try {
    $env:TVTREMOTE_KEYSTORE_STORE_PASSWORD = $signing.storePassword
    $ktProc = [Diagnostics.Process]::new()
    try {
        $ktProc.StartInfo.FileName = $keytoolPath
        $ktProc.StartInfo.UseShellExecute = $false
        $ktProc.StartInfo.CreateNoWindow = $true
        $ktProc.StartInfo.RedirectStandardOutput = $true
        $ktProc.StartInfo.RedirectStandardError = $true
        foreach ($arg in @('-exportcert', '-keystore', $store, '-alias', $signing.keyAlias, '-storepass:env', 'TVTREMOTE_KEYSTORE_STORE_PASSWORD', '-file', $certificate)) {
            $ktProc.StartInfo.ArgumentList.Add($arg)
        }
        [void]$ktProc.Start()
        $null = $ktProc.StandardOutput.ReadToEnd()
        $null = $ktProc.StandardError.ReadToEnd()
        $ktProc.WaitForExit()
        if ($ktProc.ExitCode -ne 0) { throw 'Signing certificate export failed; check the keystore and store password.' }
    } finally { $ktProc.Dispose() }
    $fingerprint = (Get-FileHash -LiteralPath $certificate -Algorithm SHA256).Hash.ToLowerInvariant()
    $values = @{
        ANDROID_KEYSTORE_BASE64 = [Convert]::ToBase64String([IO.File]::ReadAllBytes($store))
        ANDROID_STORE_PASSWORD = $signing.storePassword
        ANDROID_KEY_ALIAS = $signing.keyAlias
        ANDROID_KEY_PASSWORD = $signing.keyPassword
    }
    foreach ($name in $values.Keys | Sort-Object) {
        $process = [Diagnostics.Process]::new()
        try {
            $process.StartInfo.FileName = $gh
            $process.StartInfo.UseShellExecute = $false
            $process.StartInfo.CreateNoWindow = $true
            $process.StartInfo.RedirectStandardInput = $true
            $process.StartInfo.StandardInputEncoding = [Text.UTF8Encoding]::new($false)
            $process.StartInfo.RedirectStandardError = $true
            foreach ($argument in @('secret', 'set', $name, '--repo', $Repository, '--app', 'actions')) {
                $process.StartInfo.ArgumentList.Add($argument)
            }
            [void]$process.Start()
            $process.StandardInput.Write($values[$name]); $process.StandardInput.Close()
            $null = $process.StandardError.ReadToEnd(); $process.WaitForExit()
            if ($process.ExitCode -ne 0) { throw "GitHub Secret registration failed: $name" }
        } finally { $process.Dispose() }
    }
    & $gh variable set ANDROID_SIGNER_SHA256 --repo $Repository --body $fingerprint
    if ($LASTEXITCODE -ne 0) { throw 'Signing certificate fingerprint registration failed.' }
    Write-Output "Registered Android signing Secrets and public signer fingerprint for $Repository"
} finally {
    $env:TVTREMOTE_KEYSTORE_STORE_PASSWORD = $previousPassword
    Remove-Item -LiteralPath $certificate -Force -ErrorAction SilentlyContinue
}
