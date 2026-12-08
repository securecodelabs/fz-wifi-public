"""Refresh metadata on every PlatformIO invocation, even without CMake reconfigure."""
from pathlib import Path
import runpy

Import("env")  # noqa: F821 - supplied by PlatformIO
env = globals()["env"]  # SCons injects this runtime object through Import.
project = Path(env.subst('$PROJECT_DIR'))
build = Path(env.subst('$BUILD_DIR'))
module = runpy.run_path(str(project / 'scripts/build_info.py'))
module['write_info'](build / 'generated/fw_build_info.h', module['identity'](project.resolve()))
