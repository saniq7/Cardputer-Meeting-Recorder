import json
import contextlib
import io
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock


TOOLS_DIR = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS_DIR))

import device  # noqa: E402


class EnvParsingTests(unittest.TestCase):
    def test_parses_export_quoted_and_inline_comment(self):
        fixture = """
# unrelated values must be ignored
OTHER_SECRET=do-not-read
export RECORDER_TOKEN='recorder token # 1' # comment
"""
        self.assertEqual(
            device.parse_env_value(fixture, "RECORDER_TOKEN"),
            "recorder token # 1",
        )

    def test_rejects_conflicting_or_missing_token(self):
        with self.assertRaises(ValueError):
            device.parse_env_value("RECORDER_TOKEN=one\nRECORDER_TOKEN=two\n", "RECORDER_TOKEN")
        with self.assertRaises(ValueError):
            device.parse_env_value("OTHER=value\n", "RECORDER_TOKEN")

    def test_remote_script_outputs_only_requested_fixture_value(self):
        with tempfile.NamedTemporaryFile("w", encoding="utf-8") as fixture:
            fixture.write("OTHER_SECRET=never-output\nRECORDER_TOKEN=test-token\n")
            fixture.flush()
            result = subprocess.run(
                [sys.executable, "-", fixture.name, "RECORDER_TOKEN"],
                input=device.REMOTE_TOKEN_SCRIPT,
                text=True,
                capture_output=True,
                check=False,
            )
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout, "test-token")
        self.assertNotIn("never-output", result.stdout + result.stderr)

    @mock.patch("device.subprocess.run")
    def test_remote_token_is_never_passed_in_process_arguments(self, run):
        run.return_value = subprocess.CompletedProcess(
            args=[], returncode=0, stdout=b"fixture-token", stderr=b""
        )
        self.assertEqual(
            device.fetch_remote_token(
                "user@recorder.example.com", "/etc/recorder-receiver/env"
            ),
            "fixture-token",
        )
        command = run.call_args.args[0]
        self.assertNotIn("fixture-token", command)
        self.assertEqual(run.call_args.kwargs["input"], device.REMOTE_TOKEN_SCRIPT.encode())


class ResponseFilteringTests(unittest.TestCase):
    def test_status_recursively_redacts_sensitive_fields(self):
        raw = "STATUS " + json.dumps(
            {
                "state": "queued",
                "token": "secret-one",
                "nested": {
                    "wifi_password": "secret-two",
                    "apiCredential": "secret-three",
                    "count": 2,
                },
            }
        )
        safe = device.sanitize_response(raw)
        self.assertEqual(
            safe,
            'STATUS {"nested":{"apiCredential":"[redacted]","count":2,'
            '"wifi_password":"[redacted]"},'
            '"state":"queued","token":"[redacted]"}',
        )
        self.assertNotIn("secret", safe)

    def test_allows_only_known_success_and_error_code(self):
        self.assertEqual(
            device.sanitize_response("OK CONFIG TOKEN\r\n"),
            "OK CONFIG TOKEN",
        )
        self.assertEqual(
            device.sanitize_response("ERR BAD_VALUE token=do-not-show"),
            "ERR BAD_VALUE",
        )
        self.assertEqual(
            device.sanitize_response("OK KEY LEFT"), "OK KEY LEFT"
        )
        self.assertEqual(
            device.sanitize_response("OK KEY RIGHT"), "OK KEY RIGHT"
        )
        self.assertIsNone(device.sanitize_response("debug abcdef123456"))

    def test_invalid_status_is_suppressed(self):
        self.assertIsNone(device.sanitize_response("STATUS not-json"))
        self.assertIsNone(device.sanitize_response("STATUS [1,2,3]"))

    def test_sd_info_is_structured_and_sanitized(self):
        safe = device.sanitize_response(
            '{"mounted":false,"capacity_bytes":0}'
        )
        self.assertIsNone(safe)
        safe = device.sanitize_response(
            'SD {"mounted":false,"capacity_bytes":0}'
        )
        self.assertEqual(safe, 'SD {"capacity_bytes":0,"mounted":false}')
        self.assertEqual(
            device.sanitize_response("OK SD FORMAT"), "OK SD FORMAT"
        )


class ConfigurationEncodingTests(unittest.TestCase):
    def test_empty_wifi_password_uses_dash_sentinel(self):
        self.assertEqual(
            device.encode_config("WIFI_PASSWORD", b""),
            b"CONFIG WIFI_PASSWORD -\n",
        )

    def test_endpoint_must_be_plain_https_url(self):
        self.assertEqual(
            device.validate_endpoint("https://recorder.example.com:8443"),
            b"https://recorder.example.com:8443",
        )
        for value in (
            "http://recorder.example.com:8443",
            "https://user:pass@example.test",
            "https://example.test?token=x",
            "https://example.test/api",
        ):
            with self.assertRaises(device.DeviceError):
                device.validate_endpoint(value)

    def test_sd_format_requires_exact_confirmation_flag(self):
        parser = device.build_parser()
        without = parser.parse_args(["format-sd"])
        self.assertFalse(without.confirm_erase_card)
        with_flag = parser.parse_args(
            ["format-sd", "--confirm-erase-card"]
        )
        self.assertTrue(with_flag.confirm_erase_card)
        with mock.patch("device._run_control") as run_control:
            with self.assertRaises(device.DeviceError):
                device.main(["format-sd"])
            run_control.assert_not_called()

    def test_sd_format_uses_long_deadline_without_changing_other_commands(self):
        with mock.patch("device._run_control") as run_control:
            device.main(["format-sd", "--confirm-erase-card"])
            self.assertEqual(
                run_control.call_args.args[0].timeout,
                device.FORMAT_TIMEOUT_SECONDS,
            )
            run_control.reset_mock()
            device.main(["status"])
            self.assertEqual(
                run_control.call_args.args[0].timeout,
                device.DEFAULT_TIMEOUT_SECONDS,
            )

    def test_explicit_timeout_overrides_format_default(self):
        with mock.patch("device._run_control") as run_control:
            device.main(
                [
                    "--timeout",
                    "9",
                    "format-sd",
                    "--confirm-erase-card",
                ]
            )
            self.assertEqual(run_control.call_args.args[0].timeout, 9)

    def test_screenshot_has_own_deadline_and_key_allowlist(self):
        with mock.patch("device._run_screenshot") as run_screenshot:
            device.main(["screenshot", "--output", "frame.ppm"])
            self.assertEqual(
                run_screenshot.call_args.args[0].timeout,
                device.SCREENSHOT_TIMEOUT_SECONDS,
            )
        with mock.patch("device._run_control") as run_control:
            device.main(["key", "w"])
            self.assertEqual(run_control.call_args.args[1], "KEY W")
            device.main(["key", "left"])
            self.assertEqual(run_control.call_args.args[1], "KEY LEFT")
            device.main(["key", "RIGHT"])
            self.assertEqual(run_control.call_args.args[1], "KEY RIGHT")
        for unsafe in ("P", "R", "DELETE", "FORMAT"):
            with contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit):
                    device.build_parser().parse_args(["key", unsafe])


class SerialTransportTests(unittest.TestCase):
    class PartialSerial:
        def __init__(self, response, maximum_write=7):
            self.response = [response]
            self.maximum_write = maximum_write
            self.writes = []
            self.flushed = False

        def write(self, data):
            count = min(len(data), self.maximum_write)
            self.writes.append(bytes(data[:count]))
            return count

        def flush(self):
            self.flushed = True

        def read_until(self, ending, maximum):
            return self.response.pop(0) if self.response else b""

    class ScreenshotSerial(PartialSerial):
        def __init__(self, header, payload, trailer=None, binary_chunk=5):
            super().__init__(header)
            self.response = [header, b"\n", trailer or b"OK SCREENSHOT\n"]
            self.payload = bytearray(payload)
            self.binary_chunk = binary_chunk

        def read(self, size):
            count = min(size, self.binary_chunk, len(self.payload))
            if count == 0:
                return b""
            result = bytes(self.payload[:count])
            del self.payload[:count]
            return result

    def test_long_config_is_paced_and_partial_writes_are_completed(self):
        client = device.DeviceClient("fixture")
        serial = self.PartialSerial(b"OK CONFIG CA_PEM\n")
        client.serial = serial
        value = b"x" * 700
        expected = device.encode_config("CA_PEM", value)
        self.assertGreater(len(expected), 800)
        with mock.patch("device.time.sleep") as sleep:
            self.assertEqual(
                client.configure("CA_PEM", value), ["OK CONFIG CA_PEM"]
            )
        self.assertEqual(b"".join(serial.writes), expected)
        self.assertTrue(serial.flushed)
        self.assertGreater(sleep.call_count, 1)
        self.assertTrue(
            all(
                len(part) <= device.SERIAL_WRITE_CHUNK_BYTES
                for part in serial.writes
            )
        )

    def test_zero_length_partial_write_fails_instead_of_truncating(self):
        client = device.DeviceClient("fixture")
        serial = self.PartialSerial(b"OK STATUS\n", maximum_write=0)
        client.serial = serial
        with self.assertRaisesRegex(device.DeviceError, "made no progress"):
            client.control("STATUS")

    def test_parser_resync_overflows_without_sending_a_command(self):
        client = device.DeviceClient("fixture", timeout=10)
        serial = self.PartialSerial(
            b"ERR LINE_TOO_LONG command exceeds 8192 bytes\n",
            maximum_write=11,
        )
        client.serial = serial
        with mock.patch("device.time.sleep"):
            self.assertEqual(
                client.resync_parser(), ["ERR LINE_TOO_LONG"]
            )
        written = b"".join(serial.writes)
        self.assertEqual(written, b"X" * 8193 + b"\n")
        self.assertNotIn(b"CONFIG", written)
        self.assertNotIn(b"SD FORMAT", written)

    def test_screenshot_reads_partial_binary_frame_exactly(self):
        ppm = b"P6\n2 1\n255\n" + bytes((1, 2, 3, 4, 5, 6))
        header = f"SCREENSHOT PPM 2 1 {len(ppm)}\n".encode()
        client = device.DeviceClient("fixture")
        serial = self.ScreenshotSerial(header, ppm, binary_chunk=2)
        client.serial = serial
        with mock.patch("device.time.sleep"):
            width, height, received = client.screenshot()
        self.assertEqual((width, height), (2, 1))
        self.assertEqual(received, ppm)
        self.assertEqual(b"".join(serial.writes), b"SCREENSHOT\n")

    def test_screenshot_rejects_truncated_frame(self):
        ppm = b"P6\n2 1\n255\n" + bytes((1, 2, 3, 4, 5, 6))
        header = f"SCREENSHOT PPM 2 1 {len(ppm)}\n".encode()
        client = device.DeviceClient("fixture", timeout=0.001)
        client.serial = self.ScreenshotSerial(header, ppm[:-1])
        with self.assertRaisesRegex(device.DeviceError, "frame is truncated"):
            client.screenshot()


class ScreenshotFileTests(unittest.TestCase):
    def test_header_length_and_dimension_limits(self):
        self.assertEqual(
            device.parse_screenshot_header(b"SCREENSHOT PPM 2 1 17\n"),
            (2, 1, 17),
        )
        for header in (
            b"SCREENSHOT PPM 2 1 18\n",
            b"SCREENSHOT PPM 1025 1 3086\n",
            b"SCREENSHOT PPM 1 1025 3086\n",
            b"SCREENSHOT RGB 2 1 6\n",
        ):
            with self.assertRaises(device.DeviceError):
                device.parse_screenshot_header(header)

    def test_ppm_payload_is_saved_byte_for_byte(self):
        payload = b"P6\n2 1\n255\n" + bytes((1, 2, 3, 4, 5, 6))
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "lcd.ppm"
            device._write_screenshot(output, payload)
            self.assertEqual(output.read_bytes(), payload)
            self.assertEqual(list(output.parent.glob("*.tmp")), [])
            with self.assertRaises(device.DeviceError):
                device._write_screenshot(output.with_suffix(".png"), payload)


if __name__ == "__main__":
    unittest.main()
