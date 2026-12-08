"""PlatformIO dependency and post-link checks for the optional backend."""
from pathlib import Path
import subprocess

Import("env")  # noqa: F821 - supplied by SCons
env = globals()["env"]  # SCons injects this runtime object through Import.

project = Path(env.subst("$PROJECT_DIR"))
build = Path(env.subst("$BUILD_DIR"))
packages = Path(env.PioPlatform().get_package_dir("framework-espidf"))
archive = packages / "components/esp_wifi/lib/esp32s2/libnet80211.a"
toolchain = Path(env.PioPlatform().get_package_dir("toolchain-xtensa-esp-elf")) / "bin"
suffix = ".exe" if (toolchain / "xtensa-esp32s2-elf-nm.exe").exists() else ""
elf = env.subst("$BUILD_DIR/${PROGNAME}.elf")
env.Depends(elf, [str(build / "radio_backend/ieee80211_output.o"), str(archive),
                  str(project / "scripts/verify_radio_backend.py")])


def verify_backend(source, target, env):
    subprocess.run([env.subst("$PYTHONEXE"), str(project / "scripts/verify_radio_backend.py"),
                    "--elf", str(target[0]), "--archive", str(archive),
                    "--nm", str(toolchain / ("xtensa-esp32s2-elf-nm" + suffix)),
                    "--objdump", str(toolchain / ("xtensa-esp32s2-elf-objdump" + suffix)),
                    "--objcopy", str(toolchain / ("xtensa-esp32s2-elf-objcopy" + suffix))], check=True)


env.AddPostAction(elf, verify_backend)
