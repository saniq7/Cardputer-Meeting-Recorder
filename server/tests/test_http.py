"""Run on existing server runtime with FastAPI + httpx; no real network calls."""
import hashlib
import importlib.util
import io
import os
import json
import pwd
import tempfile
import unittest
import wave
from pathlib import Path
from unittest.mock import patch

HAS_HTTP = all(importlib.util.find_spec(name) is not None for name in ["fastapi", "httpx"])


def make_wav():
    output = io.BytesIO()
    with wave.open(output, "wb") as stream:
        stream.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
        stream.writeframes(b"\x01\x00" * 160)
    return output.getvalue()


@unittest.skipUnless(HAS_HTTP, "requires existing FastAPI + httpx runtime")
class ReceiverHttpTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        with patch.dict(os.environ, {"RECORDER_TOKEN": "test-only-token", "RECORDER_DATA_DIR": self.temp.name}):
            from server.receiver import create_app
        from fastapi.testclient import TestClient
        self.client = TestClient(create_app(self.temp.name, "test-only-token", minimum_free_bytes=0))
        self.auth = {"Authorization": "Bearer test-only-token"}
        self.data = make_wav()
        self.segment = {"id": "00001", "bytes": len(self.data), "sha256": hashlib.sha256(self.data).hexdigest()}
        self.url = "/v1/segments/card1/H1234/00001"

    def tearDown(self):
        self.client.close()
        self.temp.cleanup()

    def test_auth_required_and_health_does_not_expose_details(self):
        self.assertEqual(self.client.get("/healthz").json(), {"ok": True})
        self.assertEqual(self.client.put(self.url, content=self.data).status_code, 401)
        self.assertEqual(self.client.put(self.url, headers={"Authorization": "Bearer wrong"}, content=self.data).status_code, 401)
        self.assertEqual(self.client.get("/v1/sessions/card1/H1234").status_code, 401)
        self.assertEqual(self.client.post("/v1/sessions/card1/H1234/complete", json={}).status_code, 401)
        self.assertEqual(self.client.delete("/v1/sessions/card1/H1234").status_code, 401)
        self.assertEqual(self.client.get("/v1/devices/card1/sessions-index").status_code, 401)

    def test_delete_contract_is_authenticated_idempotent_and_returns_gone_for_replay(self):
        response = self.client.delete("/v1/sessions/card1/H1234", headers=self.auth)
        self.assertEqual(response.status_code, 202)
        self.assertEqual(response.json(), {"deleted": False, "status": "deleting"})
        self.assertEqual(self.client.get("/v1/sessions/card1/H1234", headers=self.auth).json()["status"], "deleting")
        self.assertEqual(self.client.put(self.url, headers=self.auth, content=self.data).status_code, 410)
        self.assertEqual(self.client.post("/v1/sessions/card1/H1234/complete", headers=self.auth,
                                         json={"segments": [self.segment], "recovered": False}).status_code, 410)

    def test_session_index_wire_format_has_no_transcript_content(self):
        session = "ABCDEF0123456789"
        url = f"/v1/segments/card1/{session}/00001"
        self.assertEqual(self.client.put(url, headers=self.auth, content=self.data).status_code, 200)
        self.assertEqual(self.client.post(f"/v1/sessions/card1/{session}/complete", headers=self.auth,
                                         json={"segments": [self.segment], "recovered": False}).status_code, 200)
        response = self.client.get("/v1/devices/card1/sessions-index", headers=self.auth)
        self.assertEqual(response.status_code, 200)
        self.assertTrue(response.headers["content-type"].startswith("text/plain"))
        lines = response.text.splitlines()
        self.assertEqual(lines[0], "CARDPUTER1\t-")
        fields = lines[1].split("\t")
        self.assertEqual(fields[0], session)
        self.assertEqual(fields[2:], [str(len(self.data) - 44), "queued"])
        self.assertNotIn("transcript", response.text.lower())

    def test_complete_contract_and_legacy_list(self):
        headers = dict(self.auth, **{"X-SHA256": self.segment["sha256"], "Content-Type": "audio/wav"})
        response = self.client.put(self.url, headers=headers, content=self.data)
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {"committed": True})
        self.assertEqual(self.client.put(self.url, headers=headers, content=self.data).json(), {"committed": True, "dedup": True})
        status = self.client.get("/v1/sessions/card1/H1234", headers=self.auth).json()
        self.assertEqual(status["segments"], [self.segment])
        self.assertEqual(status["status"], "uploading")
        legacy = self.client.get("/v1/segments/card1/H1234", headers=self.auth).json()
        self.assertEqual(legacy, {"segments": [{"file": "seg_001.wav", "size": len(self.data)}]})
        response = self.client.post("/v1/sessions/card1/H1234/complete", headers=self.auth,
                                    json={"segments": [self.segment], "recovered": False})
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {"committed": True})
        status = self.client.get("/v1/sessions/card1/H1234", headers=self.auth).json()
        self.assertTrue(status["committed"])
        self.assertEqual(status["status"], "queued")

    def test_hash_conflict_and_truncated_wav_are_rejected(self):
        self.assertEqual(self.client.put(self.url, headers=dict(self.auth, **{"X-SHA256": "0" * 64}), content=self.data).status_code, 409)
        self.assertEqual(self.client.put(self.url, headers=self.auth, content=self.data[:-2]).status_code, 422)
        self.assertEqual(self.client.put(self.url, headers=self.auth, content=b"bad").status_code, 413)
        self.assertEqual(self.client.put(self.url, headers=self.auth, content=self.data).status_code, 200)
        changed = bytearray(self.data)
        changed[44] ^= 1
        response = self.client.put(self.url, headers=dict(self.auth, **{"X-SHA256": hashlib.sha256(changed).hexdigest()}), content=bytes(changed))
        self.assertEqual(response.status_code, 409)

    def test_invalid_manifest_and_oversize_body_are_rejected(self):
        self.assertEqual(self.client.post("/v1/sessions/card1/H1234/complete", headers=self.auth, content="not json").status_code, 400)
        response = self.client.put(self.url, headers=dict(self.auth, **{"Content-Length": str(26 * 1024 * 1024)}), content=self.data)
        self.assertEqual(response.status_code, 413)
        self.assertEqual(self.client.post("/v1/sessions/card1/H1234/complete", headers=self.auth,
                                         json={"segments": [self.segment], "recovered": False}).status_code, 409)

    @unittest.skipUnless(os.geteuid() == 0 and hasattr(os, "fork"), "requires staged Linux root for real recorder UID")
    def test_receiver_remains_writable_after_root_worker(self):
        try:
            account = pwd.getpwnam("recorder")
        except KeyError:
            self.skipTest("recorder service account unavailable")
        from server.receiver import create_app
        from server.store import SessionStore
        from server.worker import Worker
        from fastapi.testclient import TestClient
        root = Path(self.temp.name)
        os.chmod(root, 0o755)
        os.chown(root, account.pw_uid, account.pw_gid)
        for directory in root.iterdir():
            if directory.is_dir():
                os.chown(directory, account.pw_uid, account.pw_gid)

        def as_recorder(mode="complete"):
            reader, writer = os.pipe()
            pid = os.fork()
            if pid == 0:
                os.close(reader)
                try:
                    os.setgroups([])
                    os.setgid(account.pw_gid)
                    os.setuid(account.pw_uid)
                    with TestClient(create_app(root, "test-only-token", minimum_free_bytes=0)) as client:
                        statuses = [client.put(self.url, headers=self.auth, content=self.data).status_code]
                        if mode == "request-delete":
                            statuses.append(client.get("/v1/sessions/card1/H1234", headers=self.auth).status_code)
                            statuses.append(client.put("/v1/segments/card1/H5678/00001", headers=self.auth, content=self.data).status_code)
                            statuses.append(client.delete("/v1/sessions/card1/H1234", headers=self.auth).status_code)
                        elif mode == "deleted":
                            statuses.append(client.get("/v1/sessions/card1/H1234", headers=self.auth).status_code)
                            statuses.append(client.delete("/v1/sessions/card1/H1234", headers=self.auth).status_code)
                        else:
                            statuses.append(client.post("/v1/sessions/card1/H1234/complete", headers=self.auth,
                                                         json={"segments": [self.segment], "recovered": False}).status_code)
                    os.write(writer, json.dumps({"statuses": statuses}).encode())
                    os._exit(0)
                except Exception as exc:
                    os.write(writer, json.dumps({"error": type(exc).__name__ + ": " + str(exc)}).encode())
                    os._exit(1)
            os.close(writer)
            result = os.read(reader, 65536)
            os.close(reader)
            _, status = os.waitpid(pid, 0)
            self.assertEqual(status, 0, result)
            expected = {"complete": [200, 200], "request-delete": [200, 200, 200, 202],
                        "deleted": [410, 200, 200]}[mode]
            self.assertEqual(json.loads(result)["statuses"], expected, result)

        as_recorder()

        class Client:
            def submit(self, path):
                return "uid-test-job"

            def poll(self, job_id):
                return {"status": "complete", "result": {"text": "UID test"}}

        worker = Worker(SessionStore(root, 0), Client(), root / "calls", clock=lambda: 1000, poll_seconds=0)
        worker.run_once()
        worker.run_once()
        lock_path = root / "locks" / "card1@H1234.lock"
        lock_path.unlink()
        lock_path.touch(mode=0o644)  # A root-created repair lock must remain usable by recorder.
        self.assertEqual((root / "session_jobs" / "card1@H1234.json").stat().st_uid, 0)
        as_recorder("request-delete")
        worker.run_once()
        as_recorder("deleted")


@unittest.skipUnless(importlib.util.find_spec("httpx") is not None, "requires existing httpx runtime")
class NexaraHttpTest(unittest.TestCase):
    def test_async_submit_and_poll_payload(self):
        import httpx
        from server.nexara import NexaraClient
        requests = []

        def handle(request):
            requests.append(request)
            if request.method == "POST":
                return httpx.Response(200, json={"job_id": "job-123", "status": "in_progress"})
            return httpx.Response(200, json={"status": "complete", "result": {"text": "hello"}})

        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "one.wav"
            path.write_bytes(make_wav())
            with httpx.Client(transport=httpx.MockTransport(handle)) as transport:
                for model in ("whisper-1", "nexara-ru"):
                    with self.subTest(model=model):
                        requests.clear()
                        client = NexaraClient("test-only-key", model=model, http=transport)
                        self.assertEqual(client.submit(path), "job-123")
                        self.assertEqual(client.poll("job-123")["result"]["text"], "hello")
                        submit, poll = requests
                        self.assertEqual(str(submit.url), "https://api.nexara.ru/v1/audio/transcriptions/async")
                        self.assertEqual(str(poll.url), "https://api.nexara.ru/v1/audio/transcriptions/async/job-123")
                        self.assertIn(f'name="model"\r\n\r\n{model}\r\n'.encode(), submit.content)
                        self.assertIn(b'name="response_format"\r\n\r\njson\r\n', submit.content)
                        self.assertIn(b'name="file"', submit.content)

    def test_provider_error_classification_preserves_ambiguous_operations(self):
        import httpx
        from server.nexara import NexaraClient, AmbiguousSubmission, RetryableProviderError, PermanentProviderError
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "one.wav"
            path.write_bytes(make_wav())
            for status, error in [(429, RetryableProviderError), (500, AmbiguousSubmission), (401, PermanentProviderError)]:
                with httpx.Client(transport=httpx.MockTransport(lambda request: httpx.Response(status))) as transport:
                    with self.assertRaises(error):
                        NexaraClient("test-only-key", http=transport).submit(path)
            with httpx.Client(transport=httpx.MockTransport(lambda request: httpx.Response(404))) as transport:
                with self.assertRaises(AmbiguousSubmission):
                    NexaraClient("test-only-key", http=transport).poll("job-123")
