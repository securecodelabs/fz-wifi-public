"""Prepare one private object; never change the installed SDK or its archives."""
import argparse
import hashlib
from pathlib import Path
import subprocess
import tempfile

DRIVER_SHA256 = "e667eead8bef00d755ffa0e47abd60f5dd2962acf138cc7b27c6fd9072ecd290"
MEMBER = "ieee80211_output.o"
SYMBOL = "ieee80211_raw_frame_sanity_check"
ALIAS = "fzwifi_original_raw_frame_sanity_check"


def prepare(archive, output, ar, objcopy, nm):
    archive, output = Path(archive).resolve(), Path(output).resolve()
    if hashlib.sha256(archive.read_bytes()).hexdigest() != DRIVER_SHA256:
        raise RuntimeError("Unrecognized ESP32-S2 Wi-Fi driver; backend requires the audited ESP-IDF 5.4.0 archive")
    if output == archive:
        raise ValueError("Output must not replace the SDK archive")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as temporary:
        obj = Path(temporary) / MEMBER
        subprocess.run([ar, "x", str(archive), MEMBER], cwd=temporary, check=True)
        symbols = subprocess.check_output([nm, str(obj)], text=True)
        if f"0000005c T {SYMBOL}" not in symbols:
            raise RuntimeError("Unexpected sanity-check ABI/layout")
        patched = Path(temporary) / "radio_tx_backend.o"
        subprocess.run([objcopy, f"--weaken-symbol={SYMBOL}",
                        f"--add-symbol={ALIAS}=.text.{SYMBOL}:0x5c,global,function",
                        str(obj), str(patched)], check=True)
        symbols = subprocess.check_output([nm, str(patched)], text=True)
        if f"0000005c W {SYMBOL}" not in symbols or f"0000005c T {ALIAS}" not in symbols:
            raise RuntimeError("Private driver object did not retain the original implementation")
        data = patched.read_bytes()
        if not output.exists() or output.read_bytes() != data:
            output.write_bytes(data)
    print("Prepared scoped ESP32-S2 transmit backend; installed SDK unchanged")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("archive", "output", "ar", "objcopy", "nm"):
        parser.add_argument(f"--{name}", required=True)
    prepare(**vars(parser.parse_args()))
