"""Offline link audit of the private driver object and scoped application gate."""
import argparse
import hashlib
from pathlib import Path
import re
import subprocess
import tempfile

from prepare_radio_backend import DRIVER_SHA256, ALIAS, SYMBOL


def verify(elf, archive, nm, objdump, objcopy):
    if hashlib.sha256(Path(archive).read_bytes()).hexdigest() != DRIVER_SHA256:
        raise RuntimeError("Installed driver archive changed")
    listing = subprocess.check_output([str(nm), str(elf)], text=True)
    symbols = {}
    for line in listing.splitlines():
        parts = line.split()
        if len(parts) == 3:
            symbols[parts[2]] = (parts[0], parts[1])
    for name in (SYMBOL, ALIAS, "esp_wifi_80211_tx", "radio_tx_gate_open"):
        if name not in symbols or symbols[name][1] != "T":
            raise RuntimeError(f"Missing strong executable symbol: {name}")
    if symbols[SYMBOL][0] == symbols[ALIAS][0]:
        raise RuntimeError("Driver gate and original check must have distinct addresses")
    # This SDK's linked .xt.prop can mark driver instructions as data. Strip only
    # debugger metadata in a temporary inspection copy, never the shipped ELF.
    with tempfile.TemporaryDirectory(dir=Path(elf).resolve().parent) as temporary:
        inspected = Path(temporary) / "inspect.elf"
        subprocess.run([str(objcopy), "--remove-section=.xt.prop", "--remove-section=.xt.lit",
                        str(elf), str(inspected)], check=True)
        def assembly(name):
            return subprocess.check_output([str(objdump), "-d", f"--disassemble={name}", str(inspected)], text=True)
        if not re.search(r"call\d*\s+[^\n]*<" + SYMBOL + r">", assembly("esp_wifi_80211_tx")):
            raise RuntimeError("Raw TX does not call the application gate")
        if not re.search(r"(?:call\d*|j)\s+[^\n]*<" + ALIAS + r">", assembly(SYMBOL)):
            raise RuntimeError("Application gate does not delegate to the preserved original check")
    print("Radio link verified: raw TX -> scoped gate -> preserved driver check; SDK archive unchanged")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("elf", "archive", "nm", "objdump", "objcopy"):
        parser.add_argument(f"--{name}", required=True)
    verify(**vars(parser.parse_args()))
