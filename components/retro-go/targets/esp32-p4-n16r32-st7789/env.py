# This file is injected late into rg_tool.py.

# Espressif chip in the device
IDF_TARGET = "esp32p4"
# .fw file format, if supported by the device
FW_FORMAT = "none"

# Include a factory flasher partition so the launcher can install downloaded .img updates.
DEFAULT_APPS = "factory launcher retro-core prboom-go gwenesis fmsx retro-legacy gbsp psx"

# Keep launcher beyond the factory slot used by earlier firmware.
FACTORY_PARTITION_SPAN = 0x100000

# ESP32-WROOM-32D companion running ESP-Hosted over SDIO; see ../esp32-p4-n16r32-st7796/docs/WIFI.md.
NETWORKING_SUPPORTED = True
