#!/usr/bin/env bash
set -euo pipefail

version="${1:?usage: package-release.sh VERSION [BUILD_DIR] [OUTPUT_DIR]}"
environment="cardputer-adv-recorder"
build_dir="${2:-.pio/build/${environment}}"
output_dir="${3:-dist}"
platformio_home="${PLATFORMIO_CORE_DIR:-${HOME}/.platformio}"
platformio_command="$(command -v platformio || command -v pio || true)"
platformio_python=""
pio_interpreter=""
if [[ -n "${platformio_command}" ]]; then
  IFS= read -r pio_shebang < "${platformio_command}" || true
  if [[ "${pio_shebang}" == '#!'* ]]; then
    pio_interpreter="${pio_shebang#\#!}"
    # Reading follows symlinks, including Homebrew's bin -> Cellar launcher.
    # Support simple env shebangs without ever evaluating shell text.
    case "${pio_interpreter}" in
      '/usr/bin/env python'|'/usr/bin/env python3')
        pio_interpreter="$(command -v "${pio_interpreter##* }" || true)"
        ;;
    esac
  fi
fi
for candidate in \
  "${pio_interpreter}" \
  "$(dirname "${platformio_command:-.}")/python" \
  ".venv/bin/python" \
  "${platformio_home}/penv/bin/python"; do
  if [[ -x "${candidate}" ]] &&
      "${candidate}" -c 'import platformio' >/dev/null 2>&1; then
    platformio_python="${candidate}"
    break
  fi
done
if [[ -z "${platformio_python}" ]]; then
  echo "Could not find the PlatformIO Python interpreter." >&2
  exit 1
fi

"${platformio_python}" - "${version}" "${environment}" "${build_dir}" "${output_dir}" <<'PY'
import hashlib
from pathlib import Path
import re
import subprocess
import sys

from platformio.platform.factory import PlatformFactory

version, environment, build_dir, output_dir = sys.argv[1:]
if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]*", version):
    raise SystemExit("VERSION must be a filename-safe release label.")

# Resolve exactly the packages selected for this environment, including @suffix
# directories and custom PLATFORMIO_CORE_DIR/platform_packages overrides.
platform = PlatformFactory.from_env(environment)
framework_dir = platform.get_package_dir("framework-arduinoespressif32")
esptool_dir = platform.get_package_dir("tool-esptoolpy")
if not framework_dir or not esptool_dir:
    raise SystemExit("Missing PlatformIO packages; build the firmware first.")

build_dir, output_dir = Path(build_dir), Path(output_dir)
esptool = Path(esptool_dir) / "esptool.py"
images = [
    ("0x0000", build_dir / "bootloader.bin"),
    ("0x8000", build_dir / "partitions.bin"),
    ("0xe000", Path(framework_dir) / "tools/partitions/boot_app0.bin"),
    ("0x10000", build_dir / "firmware.bin"),
]
for path in [esptool, *(path for _, path in images)]:
    if not path.is_file():
        raise SystemExit(f"Missing build input: {path}")

output_dir.mkdir(parents=True, exist_ok=True)
image_path = output_dir / f"cardputer-adv-recorder-{version}.bin"
command = [
    sys.executable, str(esptool), "--chip", "esp32s3", "merge_bin",
    "-o", str(image_path), "--flash_mode", "dio", "--flash_freq", "80m",
    "--flash_size", "8MB",
]
for address, path in images:
    command.extend((address, str(path)))
subprocess.run(command, check=True)
digest = hashlib.sha256(image_path.read_bytes()).hexdigest()
(output_dir / "SHA256SUMS.txt").write_text(
    f"{digest}  {image_path.name}\n", encoding="utf-8"
)
print(f"Packaged {image_path}\nSHA256 {digest}")
PY
