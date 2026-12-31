"""Verify the linked Bluetooth backend for each Retro-Go application."""
import argparse
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]
APPS = ("launcher", "retro-core", "prboom-go", "gwenesis", "fmsx", "retro-legacy", "gbsp", "psx")


def check(target, profile, nm, apps):
    folder = ROOT / "build/performance" / target / profile
    expected = set((ROOT / "components/retro-go/targets" / target / "sdkconfig").read_text().splitlines())
    radio = {line for line in expected if line.startswith("CONFIG_ESP_HOSTED_CP_TARGET_") and line.endswith("=y")}
    for app in apps:
        directory = folder / app
        config = set((directory / "sdkconfig").read_text().splitlines())
        if not radio.issubset(config) or ("CONFIG_RG_BLUETOOTH=y" in expected) != ("CONFIG_RG_BLUETOOTH=y" in config):
            raise ValueError(f"{target}/{app}: sdkconfig does not match the board's Bluetooth profile")
        elf = directory / (app + ".elf")
        symbols = subprocess.check_output([nm, "-g", str(elf)], text=True)
        names = {line.split()[-1] for line in symbols.splitlines() if line.strip()}
        enabled = "CONFIG_RG_BLUETOOTH=y" in config and app != "factory"
        if enabled:
            required = {"rg_bt_start", "rg_bt_menu", "rg_bt_input", "rg_bt_report"}
            if "CONFIG_ESP_HOSTED_CP_TARGET_ESP32C61=y" in config:
                required.update({"ble_gap_connect", "ble_gattc_read_long", "rg_hid_decode"})
                assert "CONFIG_ESP_HOSTED_NIMBLE_HCI_VHCI=y" in config
                assert not any(name.startswith("uni_bt_bredr") for name in names)
            else:
                assert "CONFIG_ESP_HOSTED_CP_TARGET_ESP32=y" in config
                required.add("esp_hosted_send_custom_data")
                assert "ble_gap_connect" not in names
            missing = required - names
            if missing:
                raise ValueError(f"{target}/{app}: missing {sorted(missing)}")
        elif "rg_bt_start" in names:
            raise ValueError(f"{target}/{app}: unexpected Bluetooth manager")
        print(f"{target}/{app}: {'Bluetooth' if enabled else 'disabled'} "
              f"({(directory / (app + '.bin')).stat().st_size} bytes)")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target")
    parser.add_argument("--profile", default="performance")
    parser.add_argument("--nm", default="riscv32-esp-elf-nm")
    parser.add_argument("--app", action="append")
    args = parser.parse_args()
    check(args.target, args.profile, args.nm, args.app or APPS)
