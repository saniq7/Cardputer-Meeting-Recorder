#!/usr/bin/env python3
"""Safe USB control and provisioning helper for the Hermes recorder.

Secrets are accepted only from an interactive prompt or from the dedicated
RECORDER_TOKEN entry fetched over SSH. They are never accepted as command-line
arguments, written to disk, or included in output.
"""

from __future__ import annotations

import argparse
import base64
import getpass
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
from typing import Any, Iterable
from urllib.parse import urlsplit


DEFAULT_PORT = "/dev/cu.usbmodem101"
# DEFAULT_ENDPOINT and DEFAULT_SSH_HOST are intentionally NOT set.
# Users must provide --endpoint and --ssh-host explicitly, or create a config file.
# Example config: tools/config.example.json
DEFAULT_REMOTE_ENV = "/etc/recorder-receiver/env"
DEFAULT_TOKEN_NAME = "RECORDER_TOKEN"
DEFAULT_TIMEOUT_SECONDS = 2.0
FORMAT_TIMEOUT_SECONDS = 60.0
SCREENSHOT_TIMEOUT_SECONDS = 15.0
MAX_LINE_BYTES = 8192
MAX_SCREENSHOT_WIDTH = 1024
MAX_SCREENSHOT_HEIGHT = 1024
MAX_SCREENSHOT_BYTES = 3 * MAX_SCREENSHOT_WIDTH * MAX_SCREENSHOT_HEIGHT + 64
SERIAL_WRITE_CHUNK_BYTES = 16
SERIAL_WRITE_PAUSE_SECONDS = 0.010
_REEXEC_MARKER = "CARDPUTER_DEVICE_PYTHON_REEXEC"

_CONFIG_OK = re.compile(
    r"^OK CONFIG (?:WIFI_SSID|WIFI_PASSWORD|ENDPOINT|TOKEN|CA_PEM)$"
)
_CONTROL_OK = re.compile(
    r"^OK (?:STATUS|SYNC|SCREENSHOT|REC (?:START|STOP)|"
    r"SD (?:INFO|FORMAT)|KEY (?:LEFT|RIGHT|UP|DOWN|ENTER|ESC|W|M|N))$"
)
_ERROR = re.compile(r"^ERR ([A-Z][A-Z0-9_]*)\b")
_SCREENSHOT_HEADER = re.compile(
    rb"^SCREENSHOT PPM ([0-9]+) ([0-9]+) ([0-9]+)\r?\n$"
)
_REMOTE_PATH = re.compile(r"^/[A-Za-z0-9._/-]+$")
_REMOTE_NAME = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
_SSH_HOST = re.compile(r"^(?:[A-Za-z0-9._-]+@)?[A-Za-z0-9.:[\]-]+$")
_SENSITIVE_KEYS = {
    "authorization",
    "ca_pem",
    "password",
    "token",
    "wifi_password",
}


class DeviceError(RuntimeError):
    """Expected, user-safe failure."""


def _parse_assignment_value(raw: str) -> str:
    lexer = shlex.shlex(raw, posix=True)
    lexer.whitespace_split = True
    lexer.commenters = "#"
    parts = list(lexer)
    if len(parts) != 1:
        raise ValueError("environment value must contain exactly one shell word")
    return parts[0]


def parse_env_value(text: str, name: str) -> str:
    """Parse one dotenv-style value without evaluating shell syntax."""
    if not _REMOTE_NAME.fullmatch(name):
        raise ValueError("invalid environment variable name")
    found: list[str] = []
    assignment = re.compile(
        rf"^\s*(?:export\s+)?{re.escape(name)}\s*=\s*(.*?)\s*$"
    )
    for line in text.splitlines():
        match = assignment.match(line)
        if not match:
            continue
        found.append(_parse_assignment_value(match.group(1)))
    if not found:
        raise ValueError(f"{name} is missing")
    if len(set(found)) != 1:
        raise ValueError(f"{name} has conflicting assignments")
    value = found[-1]
    if not value:
        raise ValueError(f"{name} is empty")
    return value


# This program is sent to `python3 -` on Loki via SSH stdin. Only the requested
# value is returned on stdout; the env file and its other entries never leave Loki.
REMOTE_TOKEN_SCRIPT = r'''import re
import shlex
import sys

path, name = sys.argv[1:3]
pattern = re.compile(r"^\s*(?:export\s+)?" + re.escape(name) + r"\s*=\s*(.*?)\s*$")
found = []
with open(path, "r", encoding="utf-8") as stream:
    for line in stream:
        match = pattern.match(line.rstrip("\n"))
        if not match:
            continue
        lexer = shlex.shlex(match.group(1), posix=True)
        lexer.whitespace_split = True
        lexer.commenters = "#"
        parts = list(lexer)
        if len(parts) != 1:
            raise SystemExit(3)
        found.append(parts[0])
if not found or not found[-1] or len(set(found)) != 1:
    raise SystemExit(4)
sys.stdout.write(found[-1])
'''


def fetch_remote_token(
    host: str,
    env_path: str,
    token_name: str = DEFAULT_TOKEN_NAME,
    *,
    ssh_binary: str = "ssh",
    timeout: float = 20.0,
) -> str:
    """Fetch only the dedicated recorder token into process memory."""
    if not _SSH_HOST.fullmatch(host):
        raise DeviceError("invalid SSH host")
    if not _REMOTE_PATH.fullmatch(env_path):
        raise DeviceError("invalid remote env path")
    if not _REMOTE_NAME.fullmatch(token_name):
        raise DeviceError("invalid token variable name")

    command = [
        ssh_binary,
        "-o",
        "BatchMode=yes",
        "-o",
        "ConnectTimeout=10",
        host,
        "python3",
        "-",
        env_path,
        token_name,
    ]
    try:
        result = subprocess.run(
            command,
            input=REMOTE_TOKEN_SCRIPT.encode("utf-8"),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=timeout,
            check=False,
        )
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise DeviceError("SSH token lookup failed") from exc
    if result.returncode != 0:
        raise DeviceError(
            f"SSH token lookup failed (exit {result.returncode})"
        )
    try:
        token = result.stdout.decode("utf-8", errors="strict")
    except UnicodeDecodeError as exc:
        raise DeviceError("SSH token lookup returned invalid UTF-8") from exc
    _validate_text("token", token, minimum=1, maximum=512)
    return token


def _redact_mapping(value: Any) -> Any:
    if isinstance(value, dict):
        redacted = {}
        for key, item in value.items():
            display_key = str(key)
            normalized = re.sub(r"[^a-z0-9]+", "_", display_key.lower())
            sensitive = normalized in _SENSITIVE_KEYS or any(
                marker in normalized
                for marker in ("token", "password", "secret", "credential")
            )
            redacted[display_key] = (
                "[redacted]" if sensitive else _redact_mapping(item)
            )
        return redacted
    if isinstance(value, list):
        return [_redact_mapping(item) for item in value]
    return value


def sanitize_response(line: str) -> str | None:
    """Return only protocol output that is safe to display."""
    line = line.strip("\r\n")
    if _CONFIG_OK.fullmatch(line) or _CONTROL_OK.fullmatch(line):
        return line
    error = _ERROR.match(line)
    if error:
        return f"ERR {error.group(1)}"
    if line.startswith("STATUS "):
        try:
            payload = json.loads(line[7:])
        except (json.JSONDecodeError, UnicodeError):
            return None
        if not isinstance(payload, dict):
            return None
        return "STATUS " + json.dumps(
            _redact_mapping(payload),
            ensure_ascii=True,
            sort_keys=True,
            separators=(",", ":"),
        )
    if line.startswith("SD "):
        try:
            payload = json.loads(line[3:])
        except (json.JSONDecodeError, UnicodeError):
            return None
        if not isinstance(payload, dict):
            return None
        return "SD " + json.dumps(
            _redact_mapping(payload),
            ensure_ascii=True,
            sort_keys=True,
            separators=(",", ":"),
        )
    return None


def _validate_text(
    label: str,
    value: str,
    *,
    minimum: int,
    maximum: int,
    allow_lines: bool = False,
) -> bytes:
    try:
        encoded = value.encode("utf-8", errors="strict")
    except UnicodeEncodeError as exc:
        raise DeviceError(f"{label} is not valid UTF-8") from exc
    if not minimum <= len(encoded) <= maximum:
        raise DeviceError(
            f"{label} must be {minimum}..{maximum} UTF-8 bytes"
        )
    if b"\x00" in encoded or (
        not allow_lines and (b"\r" in encoded or b"\n" in encoded)
    ):
        raise DeviceError(f"{label} contains a forbidden control character")
    return encoded


def validate_endpoint(endpoint: str) -> bytes:
    encoded = _validate_text("endpoint", endpoint, minimum=12, maximum=192)
    parsed = urlsplit(endpoint)
    if (
        parsed.scheme != "https"
        or not parsed.hostname
        or parsed.username is not None
        or parsed.password is not None
        or parsed.path not in ("", "/")
        or parsed.query
        or parsed.fragment
    ):
        raise DeviceError("endpoint must be a plain https:// host URL")
    return encoded


def validate_ca_pem(pem: str) -> bytes:
    encoded = _validate_text(
        "CA PEM", pem, minimum=1, maximum=4096, allow_lines=True
    )
    stripped = pem.strip()
    if not (
        stripped.startswith("-----BEGIN CERTIFICATE-----")
        and stripped.endswith("-----END CERTIFICATE-----")
    ):
        raise DeviceError("CA PEM must contain one complete certificate")
    return encoded


def encode_config(field: str, value: bytes) -> bytes:
    if not re.fullmatch(r"[A-Z_]+", field):
        raise DeviceError("invalid configuration field")
    encoded = b"-" if not value else base64.b64encode(value)
    command = b"CONFIG " + field.encode("ascii") + b" " + encoded + b"\n"
    if len(command) > MAX_LINE_BYTES + 1:
        raise DeviceError("configuration command is too long")
    return command


def parse_screenshot_header(line: bytes) -> tuple[int, int, int]:
    match = _SCREENSHOT_HEADER.fullmatch(line)
    if match is None:
        raise DeviceError("invalid screenshot header")
    width, height, byte_count = (int(value) for value in match.groups())
    if not 1 <= width <= MAX_SCREENSHOT_WIDTH:
        raise DeviceError("screenshot width exceeds safety limit")
    if not 1 <= height <= MAX_SCREENSHOT_HEIGHT:
        raise DeviceError("screenshot height exceeds safety limit")
    ppm_header = f"P6\n{width} {height}\n255\n".encode("ascii")
    expected = len(ppm_header) + width * height * 3
    if byte_count != expected or byte_count > MAX_SCREENSHOT_BYTES:
        raise DeviceError("screenshot byte count is inconsistent")
    return width, height, byte_count


class DeviceClient:
    def __init__(self, port: str, timeout: float = DEFAULT_TIMEOUT_SECONDS):
        self.port = port
        self.timeout = timeout
        self.serial = None

    def __enter__(self) -> "DeviceClient":
        try:
            import serial  # type: ignore

            self.serial = serial.Serial(
                port=self.port,
                baudrate=115200,
                bytesize=serial.EIGHTBITS,
                parity=serial.PARITY_NONE,
                stopbits=serial.STOPBITS_ONE,
                timeout=0.1,
                write_timeout=self.timeout,
            )
            time.sleep(0.25)
            self.serial.reset_input_buffer()
        except Exception as exc:
            raise DeviceError(f"cannot open serial port {self.port}") from exc
        return self

    def __exit__(self, exc_type: Any, exc: Any, traceback: Any) -> None:
        if self.serial is not None:
            self.serial.close()
            self.serial = None

    def _transact(self, command: bytes, expected_ok: str) -> list[str]:
        if self.serial is None:
            raise DeviceError("serial port is not open")
        self._write_serial(command)
        return self._read_response(expected_ok=expected_ok)

    def _read_response(
        self,
        *,
        expected_ok: str | None = None,
        accepted_error: str | None = None,
    ) -> list[str]:
        if self.serial is None:
            raise DeviceError("serial port is not open")
        deadline = time.monotonic() + self.timeout
        safe_lines: list[str] = []
        while time.monotonic() < deadline:
            raw = self.serial.read_until(b"\n", MAX_LINE_BYTES + 2)
            if not raw:
                continue
            if len(raw) > MAX_LINE_BYTES + 1 or not raw.endswith(b"\n"):
                raise DeviceError("device returned an oversized response")
            line = raw.decode("utf-8", errors="replace")
            safe = sanitize_response(line)
            if safe is None:
                continue
            safe_lines.append(safe)
            if safe.startswith("ERR "):
                if safe == accepted_error:
                    return safe_lines
                raise DeviceError(f"device rejected command: {safe}")
            if expected_ok is not None and safe == expected_ok:
                return safe_lines
        raise DeviceError("device response timed out")

    def _read_exact(self, size: int, deadline: float) -> bytes:
        if self.serial is None:
            raise DeviceError("serial port is not open")
        data = bytearray()
        while len(data) < size and time.monotonic() < deadline:
            chunk = self.serial.read(min(4096, size - len(data)))
            if chunk:
                data.extend(chunk)
        if len(data) != size:
            raise DeviceError("screenshot frame is truncated")
        return bytes(data)

    def _write_serial(
        self, command: bytes, *, maximum_bytes: int = MAX_LINE_BYTES + 1
    ) -> None:
        """Write a complete line without overflowing the device CDC RX queue."""
        if self.serial is None:
            raise DeviceError("serial port is not open")
        if not command or len(command) > maximum_bytes:
            raise DeviceError("invalid serial command length")
        pacing_time = (
            (len(command) + SERIAL_WRITE_CHUNK_BYTES - 1)
            // SERIAL_WRITE_CHUNK_BYTES
        ) * SERIAL_WRITE_PAUSE_SECONDS
        # USB CDC drivers may add their own small wait to every write. Keep an
        # absolute bound, but leave enough headroom above intentional pacing.
        deadline = time.monotonic() + max(
            self.timeout, pacing_time * 4.0 + 2.0
        )
        try:
            for start in range(0, len(command), SERIAL_WRITE_CHUNK_BYTES):
                chunk = memoryview(
                    command[start : start + SERIAL_WRITE_CHUNK_BYTES]
                )
                written = 0
                while written < len(chunk):
                    if time.monotonic() >= deadline:
                        raise DeviceError("serial write timed out")
                    count = self.serial.write(chunk[written:])
                    if not isinstance(count, int) or count <= 0:
                        raise DeviceError("serial write made no progress")
                    if count > len(chunk) - written:
                        raise DeviceError("serial write returned an invalid count")
                    written += count
                if start + len(chunk) < len(command):
                    time.sleep(SERIAL_WRITE_PAUSE_SECONDS)
            self.serial.flush()
        except DeviceError:
            raise
        except Exception as exc:
            raise DeviceError("serial write failed") from exc

    def resync_parser(self) -> list[str]:
        """Discard any incomplete prior line without executing its contents."""
        overflow = b"X" * (MAX_LINE_BYTES + 1) + b"\n"
        self._write_serial(overflow, maximum_bytes=len(overflow))
        return self._read_response(accepted_error="ERR LINE_TOO_LONG")

    def screenshot(self) -> tuple[int, int, bytes]:
        if self.serial is None:
            raise DeviceError("serial port is not open")
        self._write_serial(b"SCREENSHOT\n")
        deadline = time.monotonic() + self.timeout
        header = None
        while time.monotonic() < deadline:
            raw = self.serial.read_until(b"\n", 128)
            if not raw:
                continue
            safe = sanitize_response(raw.decode("utf-8", errors="replace"))
            if safe is not None and safe.startswith("ERR "):
                raise DeviceError(f"device rejected command: {safe}")
            if _SCREENSHOT_HEADER.fullmatch(raw):
                header = raw
                break
        if header is None:
            raise DeviceError("screenshot header timed out")
        width, height, byte_count = parse_screenshot_header(header)
        payload = self._read_exact(byte_count, deadline)
        expected_header = f"P6\n{width} {height}\n255\n".encode("ascii")
        if not payload.startswith(expected_header):
            raise DeviceError("screenshot PPM header is inconsistent")
        self._read_response(expected_ok="OK SCREENSHOT")
        return width, height, payload

    def control(self, command: str, expected: str | None = None) -> list[str]:
        expected = expected or f"OK {command}"
        return self._transact(command.encode("ascii") + b"\n", expected)

    def configure(self, field: str, value: bytes) -> list[str]:
        return self._transact(
            encode_config(field, value), f"OK CONFIG {field}"
        )


def _print_responses(lines: Iterable[str]) -> None:
    for line in lines:
        safe = sanitize_response(line)
        if safe is not None:
            print(safe)


def _read_ca(path: Path) -> bytes:
    try:
        pem = path.read_text(encoding="utf-8")
    except (OSError, UnicodeError) as exc:
        raise DeviceError(f"cannot read public CA PEM: {path}") from exc
    return validate_ca_pem(pem)


def _write_screenshot(path: Path, payload: bytes) -> None:
    if path.suffix.lower() != ".ppm":
        raise DeviceError("screenshot output must use a .ppm extension")
    parent = path.parent
    if not parent.is_dir():
        raise DeviceError(f"screenshot output directory does not exist: {parent}")
    descriptor, temporary_name = tempfile.mkstemp(
        prefix=f".{path.name}.", suffix=".tmp", dir=parent
    )
    temporary = Path(temporary_name)
    try:
        with os.fdopen(descriptor, "wb") as stream:
            if stream.write(payload) != len(payload):
                raise OSError("short screenshot file write")
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
    except Exception as exc:
        temporary.unlink(missing_ok=True)
        raise DeviceError(f"cannot save screenshot: {path}") from exc


def _run_screenshot(args: argparse.Namespace) -> None:
    with DeviceClient(args.port, args.timeout) as device:
        _, _, payload = device.screenshot()
    _write_screenshot(args.output, payload)
    print("OK SCREENSHOT")


def _run_control(
    args: argparse.Namespace, command: str, expected: str | None = None
) -> None:
    with DeviceClient(args.port, args.timeout) as device:
        _print_responses(device.control(command, expected))


def _run_wifi(args: argparse.Namespace) -> None:
    if not sys.stdin.isatty():
        raise DeviceError("Wi-Fi setup requires an interactive terminal")
    ssid = input("Wi-Fi SSID: ")
    password = getpass.getpass("Wi-Fi password (empty for open network): ")
    ssid_bytes = _validate_text("SSID", ssid, minimum=1, maximum=32)
    password_bytes = _validate_text(
        "Wi-Fi password", password, minimum=0, maximum=63
    )
    if password_bytes and len(password_bytes) < 8:
        raise DeviceError("Wi-Fi password must be empty or 8..63 UTF-8 bytes")
    try:
        with DeviceClient(args.port, args.timeout) as device:
            _print_responses(device.configure("WIFI_SSID", ssid_bytes))
            _print_responses(device.configure("WIFI_PASSWORD", password_bytes))
    finally:
        password = ""
        password_bytes = b""


def _run_provision(args: argparse.Namespace) -> None:
    endpoint = validate_endpoint(args.endpoint)
    ca_pem = _read_ca(args.ca_pem)
    token = fetch_remote_token(
        args.ssh_host,
        args.remote_env,
        args.token_name,
        ssh_binary=args.ssh_binary,
        timeout=args.ssh_timeout,
    )
    token_bytes = _validate_text("token", token, minimum=1, maximum=512)
    try:
        with DeviceClient(args.port, args.timeout) as device:
            _print_responses(device.configure("ENDPOINT", endpoint))
            _print_responses(device.configure("CA_PEM", ca_pem))
            _print_responses(device.configure("TOKEN", token_bytes))
    finally:
        token = ""
        token_bytes = b""


def _default_ca_path() -> Path:
    # No default - user must provide --ca-pem explicitly
    # Example: tools/ca-cert.pem (create from your CA)
    return Path(__file__).resolve().parents[1] / "tools" / "ca-cert.pem"


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Control and securely provision the Cardputer Hermes recorder."
    )
    parser.add_argument("--port", default=DEFAULT_PORT)
    parser.add_argument(
        "--timeout",
        type=float,
        default=None,
        help=(
            "serial deadline in seconds (default: 2; screenshot: 15; "
            "format-sd: 60)"
        ),
    )
    subparsers = parser.add_subparsers(dest="action", required=True)

    subparsers.add_parser("status", help="read recorder and sync status")
    record = subparsers.add_parser("record", help="start or stop recording")
    record.add_argument("state", choices=("start", "stop"))
    subparsers.add_parser("sync", help="schedule background delivery")
    subparsers.add_parser(
        "serial-resync",
        help="safely discard an incomplete prior USB command line",
    )
    screenshot = subparsers.add_parser(
        "screenshot", help="save an idle LCD frame as an exact binary PPM"
    )
    screenshot.add_argument("--output", type=Path, required=True)
    key = subparsers.add_parser(
        "key", help="send one safe UI navigation key"
    )
    key.add_argument(
        "name",
        type=str.upper,
        choices=(
            "W",
            "LEFT",
            "RIGHT",
            "UP",
            "DOWN",
            "ENTER",
            "ESC",
            "M",
            "N",
        ),
    )
    subparsers.add_parser("sd-info", help="read non-destructive SD metadata")
    format_sd = subparsers.add_parser(
        "format-sd", help="erase and format an unreadable SD card"
    )
    format_sd.add_argument(
        "--confirm-erase-card",
        action="store_true",
        help="required explicit acknowledgement that all card data is erased",
    )
    subparsers.add_parser(
        "wifi", help="configure Wi-Fi with an interactive hidden password"
    )

    provision = subparsers.add_parser(
        "provision-loki",
        aliases=["provision"],
        help="fetch the existing recorder token from your server and configure TLS",
    )
    provision.add_argument("--endpoint", required=True, help="HTTPS endpoint of your recorder receiver (e.g., https://your-host:8443)")
    provision.add_argument("--ca-pem", type=Path, required=True, help="Path to your CA certificate PEM file")
    provision.add_argument("--ssh-host", required=True, help="SSH host to fetch token from (e.g., user@your-server)")
    provision.add_argument("--remote-env", default=DEFAULT_REMOTE_ENV)
    provision.add_argument("--token-name", default=DEFAULT_TOKEN_NAME)
    provision.add_argument("--ssh-binary", default="ssh")
    provision.add_argument("--ssh-timeout", type=float, default=20.0)
    return parser


def _candidate_serial_pythons() -> list[str]:
    candidates: list[str] = []
    for command in ("esptool", "pio", "platformio"):
        executable = shutil.which(command)
        if not executable:
            continue
        try:
            first_line = Path(executable).read_text(
                encoding="utf-8", errors="strict"
            ).splitlines()[0]
        except (OSError, UnicodeError, IndexError):
            continue
        if first_line.startswith("#!"):
            interpreter = first_line[2:].strip().split()[0]
            if os.path.isabs(interpreter) and os.access(interpreter, os.X_OK):
                candidates.append(interpreter)
    return list(dict.fromkeys(candidates))


def ensure_serial_runtime() -> None:
    try:
        import serial  # type: ignore  # noqa: F401

        return
    except ImportError:
        pass
    if os.environ.get(_REEXEC_MARKER) == "1":
        raise DeviceError(
            "pyserial is unavailable; install/repair the existing esptool or "
            "PlatformIO environment"
        )
    for interpreter in _candidate_serial_pythons():
        # Homebrew venv interpreters resolve to the same base Python binary;
        # compare their entry paths so the venv (and its pyserial) is retained.
        if os.path.abspath(interpreter) == os.path.abspath(sys.executable):
            continue
        environment = os.environ.copy()
        environment[_REEXEC_MARKER] = "1"
        os.execve(
            interpreter,
            [interpreter, str(Path(__file__).resolve()), *sys.argv[1:]],
            environment,
        )
    raise DeviceError(
        "pyserial is unavailable; install/repair the existing esptool or "
        "PlatformIO environment"
    )


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    if args.timeout is None:
        args.timeout = (
            FORMAT_TIMEOUT_SECONDS
            if args.action == "format-sd"
            else SCREENSHOT_TIMEOUT_SECONDS
            if args.action == "screenshot"
            else DEFAULT_TIMEOUT_SECONDS
        )
    if args.timeout <= 0:
        raise DeviceError("serial timeout must be positive")
    if args.action == "status":
        _run_control(args, "STATUS")
    elif args.action == "record":
        _run_control(args, f"REC {args.state.upper()}")
    elif args.action == "sync":
        _run_control(args, "SYNC")
    elif args.action == "serial-resync":
        with DeviceClient(args.port, args.timeout) as device:
            _print_responses(device.resync_parser())
    elif args.action == "screenshot":
        _run_screenshot(args)
    elif args.action == "key":
        _run_control(args, f"KEY {args.name}")
    elif args.action == "sd-info":
        _run_control(args, "SD INFO")
    elif args.action == "format-sd":
        if not args.confirm_erase_card:
            raise DeviceError(
                "refusing to format SD without --confirm-erase-card"
            )
        _run_control(
            args,
            "SD FORMAT CONFIRM_ERASE_CARD",
            expected="OK SD FORMAT",
        )
    elif args.action == "wifi":
        _run_wifi(args)
    elif args.action in ("provision-loki", "provision"):
        if args.ssh_timeout <= 0:
            raise DeviceError("SSH timeout must be positive")
        _run_provision(args)
    return 0


if __name__ == "__main__":
    try:
        ensure_serial_runtime()
        raise SystemExit(main())
    except DeviceError as exc:
        print(f"error: {exc}", file=sys.stderr)
        raise SystemExit(1)
