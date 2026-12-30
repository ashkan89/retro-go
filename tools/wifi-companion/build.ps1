param(
    [string]$Port = 'COM9',
    [int]$Baud = 115200,
    [switch]$Flash,
    [switch]$Bluetooth,
    [ValidateSet('esp32', 'esp32c6', 'esp32c61')]
    [string]$Chip = 'esp32'
)
$ErrorActionPreference = 'Stop'
if ($Bluetooth -and $Chip -eq 'esp32c6') { throw 'Bluetooth profiles are available for esp32 and esp32c61.' }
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
$defaults = "sdkconfig.defaults;sdkconfig.defaults.$Chip;$profile"
Copy-Item -LiteralPath (Join-Path $PSScriptRoot "sdkconfig.defaults.$Chip") -Destination (Join-Path $slaveDir $profile) -Force
if ($Bluetooth) {
    $profile = "sdkconfig.gamepad.$Chip"
    $buildDir = "build-gamepad-$Chip"
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot "sdkconfig.gamepad.$Chip") -Destination (Join-Path $slaveDir $profile) -Force
    $defaults += ";$profile"
}
$idfArgs = @('-B', $buildDir, "-DIDF_TARGET=$Chip", "-DSDKCONFIG=$profile.generated",
    "-DSDKCONFIG_DEFAULTS=$defaults")
if ($Bluetooth -and $Chip -eq 'esp32') {
    $bluepad = Join-Path $repoRoot '.cache/bluepad32'
    if (!(Test-Path $bluepad)) {
        git clone --depth 1 --branch 4.2.0 --recurse-submodules --shallow-submodules https://github.com/ricardoquesada/bluepad32.git $bluepad
        if ($LASTEXITCODE) { throw 'Bluepad32 clone failed.' }
    }
    if ((git -C $bluepad rev-parse HEAD) -ne '6efa7123fe8badf5a40ad1205743a80b31c00ea4' -or
        (git -C "$bluepad/external/btstack" rev-parse HEAD) -ne '5d4d8cc7b1d35a90bbd6d5ffd2d3050b2bfc861c') {
        throw 'Expected Bluepad32 4.2.0 and its pinned BTstack submodule.'
    }
    if (!(Test-Path "$bluepad/src/components/btstack/CMakeLists.txt")) {
        $idf = $env:IDF_PATH
        try {
            $env:IDF_PATH = "$bluepad/src"
            python "$bluepad/external/btstack/port/esp32/integrate_btstack.py"
            if ($LASTEXITCODE) { throw 'BTstack component setup failed.' }
        }
        finally { $env:IDF_PATH = $idf }
    }
    # Only the custom platform is used. The bundled board drivers require
    # legacy console and peripheral APIs that are absent in IDF 5.5.
    $cmake = "$bluepad/src/components/bluepad32/CMakeLists.txt"
    $source = Get-Content -Raw -LiteralPath $cmake
    $source = $source.Replace("if(CONFIG_IDF_TARGET_ESP32)`n    # Files that are only meant", "if(CONFIG_IDF_TARGET_ESP32 AND NOT CONFIG_BLUEPAD32_PLATFORM_CUSTOM)`n    # Files that are only meant")
    $source = $source.Replace("if(CONFIG_IDF_TARGET_ESP32)`r`n    # Files that are only meant", "if(CONFIG_IDF_TARGET_ESP32 AND NOT CONFIG_BLUEPAD32_PLATFORM_CUSTOM)`r`n    # Files that are only meant")
    $source = $source.Replace('"uni_gpio.c"', '').Replace('"uni_mouse_quadrature.c"', '')
    if (!$source.Contains("AND NOT CONFIG_BLUEPAD32_PLATFORM_CUSTOM")) { throw 'Unexpected Bluepad32 source.' }
    [IO.File]::WriteAllText($cmake, $source)
    # Bound the static allocations on the 320 KiB DRAM WROOM. The HCI
    # receive ring uses the same credit count advertised to the controller.
    $config = "$bluepad/src/components/btstack/include/btstack_config.h"
    $header = Get-Content -Raw -LiteralPath $config
    $header = $header.Replace('HCI_HOST_ACL_PACKET_NUM 20', 'HCI_HOST_ACL_PACKET_NUM 6')
    [IO.File]::WriteAllText($config, $header)
    $buffer = "$bluepad/src/components/bluepad32/include/uni_circular_buffer.h"
    $header = Get-Content -Raw -LiteralPath $buffer
    [IO.File]::WriteAllText($buffer, $header.Replace('UNI_CIRCULAR_BUFFER_SIZE 32', 'UNI_CIRCULAR_BUFFER_SIZE 8'))
    # Bluepad32 4.2.0 bounds the stored descriptor length but copies the original length.
    $device = "$bluepad/src/components/bluepad32/uni_hid_device.c"
    $source = (Get-Content -Raw -LiteralPath $device).Replace(
        'memcpy(d->hid_descriptor, descriptor, len);', 'memcpy(d->hid_descriptor, descriptor, min);')
    if (!$source.Contains('memcpy(d->hid_descriptor, descriptor, min);')) { throw 'Unexpected HID descriptor implementation.' }
    [IO.File]::WriteAllText($device, $source)
    # Eight addresses require 144 characters plus the terminator in both directions.
    $allowlist = "$bluepad/src/components/bluepad32/bt/uni_bt_allowlist.c"
    $properties = "$bluepad/src/components/bluepad32/arch/uni_property_esp32.c"
    $source = (Get-Content -Raw -LiteralPath $allowlist).Replace('char str[128];', 'char str[18 * CONFIG_BLUEPAD32_MAX_ALLOWLIST + 1];')
    [IO.File]::WriteAllText($allowlist, $source)
    $source = (Get-Content -Raw -LiteralPath $properties).Replace('PROPERTY_STRING_MAX_LEN 128', 'PROPERTY_STRING_MAX_LEN 160')
    [IO.File]::WriteAllText($properties, $source)
    $integration = Join-Path $PSScriptRoot 'gamepad.patch'
    if (!(Select-String -LiteralPath "$slaveDir/CMakeLists.txt" -Pattern 'if\(RG_GAMEPAD\)' -Quiet)) {
        git -C $sourceDir apply --ignore-space-change $integration
        if ($LASTEXITCODE) { throw 'Could not enable the gamepad component.' }
    }
    $idfArgs += '-DRG_GAMEPAD=ON'
    $extra = "$bluepad/src/components;$PSScriptRoot/gamepad"
    $idfArgs += "-DEXTRA_COMPONENT_DIRS=$($extra.Replace('\','/'))"
}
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
