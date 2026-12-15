param(
    [string]$Port = 'COM9',
    [int]$Baud = 115200,
    [switch]$Flash,
    [ValidateSet('esp32', 'esp32c6', 'esp32c61')]
    [string]$Chip = 'esp32'
)
$ErrorActionPreference = 'Stop'
if (-not $env:IDF_PATH) { throw 'Export ESP-IDF 6.0.2 for ESP32-C61 or ESP-IDF 5.5.5 for ESP32/ESP32-C6.' }
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$sourceDir = Join-Path $repoRoot '.cache/esp-hosted-mcu'
$commit = '0e8d0e3f0c2723deaf15441200cb4d8c53fea230'
if (-not (Test-Path $sourceDir)) {
    git clone --depth 1 --branch v2.13.1 --recurse-submodules --shallow-submodules https://github.com/espressif/esp-hosted-mcu.git $sourceDir
    if ($LASTEXITCODE) { throw 'ESP-Hosted clone failed.' }
}
$actualCommit = git -C $sourceDir rev-parse HEAD
if ($actualCommit -ne $commit) { throw "Expected ESP-Hosted v2.13.1 ($commit), found $actualCommit" }
if ($Chip -eq 'esp32') {
    $patchFile = Join-Path $PSScriptRoot 'esp-hosted-1bit.patch'
    if (-not (Select-String -LiteralPath (Join-Path $sourceDir 'slave/main/sdio_slave_api.c') -Pattern 'Retro-Go uses 1-bit SDIO' -Quiet)) {
        git -C $sourceDir apply --check $patchFile
        if ($LASTEXITCODE) { throw 'Companion source differs from the expected upstream version.' }
        git -C $sourceDir apply $patchFile
        if ($LASTEXITCODE) { throw 'Could not apply 1-bit SDIO companion patch.' }
    }
    else {
        git -C $sourceDir apply --reverse --check $patchFile
        if ($LASTEXITCODE) { throw 'Companion source differs from the expected 1-bit SDIO patch.' }
    }
}
$slaveDir = Join-Path $sourceDir 'slave'
$profile = 'sdkconfig.retro-go'
$buildDir = 'build'
if ($Chip -ne 'esp32') {
    $profile = "sdkconfig.retro-go.$Chip"
    $buildDir = "build-retro-go-$Chip"
}
Copy-Item -LiteralPath (Join-Path $PSScriptRoot "sdkconfig.defaults.$Chip") -Destination (Join-Path $slaveDir $profile) -Force
$idfArgs = @('-B', $buildDir, "-DIDF_TARGET=$Chip", "-DSDKCONFIG=$profile.generated",
    "-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.$Chip;$profile")
Push-Location $slaveDir
try {
    # The last defaults file overrides upstream Bluetooth/transport defaults.
    & python "$env:IDF_PATH/tools/idf.py" @idfArgs build
    if ($LASTEXITCODE) { throw 'Wi-Fi companion build failed.' }
    if ($Flash) {
        & python "$env:IDF_PATH/tools/idf.py" @idfArgs -p $Port -b $Baud flash
        if ($LASTEXITCODE) { throw 'Wi-Fi companion flash failed.' }
    }
}
finally { Pop-Location }
