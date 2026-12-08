import hashlib
import io
import json
import tempfile
import unittest
import wave
from pathlib import Path

from server.store import SessionStore, StoreError, atomic_json
from server.worker import Worker
from server.nexara import AmbiguousSubmission, RetryableProviderError


def wav_bytes(value=1):
    output = io.BytesIO()
    with wave.open(output, "wb") as stream:
        stream.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
        stream.writeframes(value.to_bytes(2, "little", signed=True) * 160)
    return output.getvalue()


class PipelineTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.store = SessionStore(self.root / "data", minimum_free_bytes=0)

    def tearDown(self):
        self.tmp.cleanup()

    def upload(self, number=1, value=1):
        data = wav_bytes(value)
        temp = self.store.new_incoming()
        temp.write_bytes(data)
        result = self.store.commit_segment("card1", "H1234", number, temp)
        return {"id": f"{number:05}", "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}, result

    def complete(self, segments, recovered=False):
        return self.store.complete("card1", "H1234", {"segments": segments, "recovered": recovered})

    def job(self):
        return self.store.job_path("card1", "H1234")

    def test_upload_alone_never_enqueues_transcription(self):
        segment, result = self.upload()
        self.assertEqual(result, {"committed": True})
        self.assertEqual(list(self.store.jobs.glob("*.json")), [])
        self.assertFalse(self.store.status("card1", "H1234")["committed"])

    def test_identical_retry_is_deduplicated_but_changed_audio_conflicts(self):
        self.upload()
        _, result = self.upload()
        self.assertEqual(result, {"committed": True, "dedup": True})
        with self.assertRaises(StoreError) as caught:
            self.upload(value=2)
        self.assertEqual(caught.exception.status_code, 409)

    def test_complete_requires_exact_hash_size_set_and_no_gaps(self):
        one, _ = self.upload()
        two, _ = self.upload(2)
        for bad in [[one], [one, dict(two, bytes=1)], [one, dict(two, sha256="0" * 64)]]:
            with self.assertRaises(StoreError):
                self.complete(bad)
        self.assertFalse(self.job().exists())
        with self.assertRaises(StoreError):
            self.complete([one, one])
        self.assertEqual(self.complete([one, two]), {"committed": True})

    def test_completion_retry_recreates_job_after_manifest_crash(self):
        one, _ = self.upload()
        self.complete([one], recovered=True)
        original = self.job().read_bytes()
        self.assertEqual(self.complete([one], recovered=True), {"committed": True})
        self.assertEqual(self.job().read_bytes(), original)
        self.job().unlink()
        self.complete([one], recovered=True)
        self.assertTrue(self.job().exists())
        self.assertTrue(self.store.status("card1", "H1234")["recovered"])

    def test_completed_session_rejects_new_segment_and_manifest_change(self):
        one, _ = self.upload()
        self.complete([one])
        with self.assertRaises(StoreError):
            self.upload(2)
        with self.assertRaises(StoreError):
            self.complete([one], recovered=True)

    def test_corrupt_or_mismatched_hash_does_not_commit(self):
        temp = self.store.new_incoming()
        temp.write_bytes(b"not wav")
        with self.assertRaises(StoreError):
            self.store.commit_segment("card1", "H1234", 1, temp)
        temp = self.store.new_incoming()
        temp.write_bytes(wav_bytes())
        with self.assertRaises(StoreError):
            self.store.commit_segment("card1", "H1234", 1, temp, expected_sha256="0" * 64)
        self.assertEqual(self.store.status("card1", "H1234")["segments"], [])

    def test_wrong_sample_rate_and_trailing_bytes_are_rejected(self):
        data = wav_bytes()
        for rate in [8000, 48000]:
            changed = bytearray(data)
            changed[24:28] = rate.to_bytes(4, "little")
            changed[28:32] = (rate * 2).to_bytes(4, "little")
            temporary = self.store.new_incoming()
            temporary.write_bytes(changed)
            with self.assertRaises(StoreError):
                self.store.commit_segment("card1", "H1234", 1, temporary)
        for corrupted in [data + b"garbage", data[:-2], data + b"extra" * 1500]:
            temporary = self.store.new_incoming()
            temporary.write_bytes(corrupted)
            with self.assertRaises(StoreError):
                self.store.commit_segment("card1", "H1234", 1, temporary)
        extended = bytearray(data + b"garbage")
        extended[4:8] = (len(extended) - 8).to_bytes(4, "little")
        temporary = self.store.new_incoming()
        temporary.write_bytes(extended)
        with self.assertRaises(StoreError):
            self.store.commit_segment("card1", "H1234", 1, temporary)

    def test_inconsistent_pcm_byte_rate_and_block_alignment_are_rejected(self):
        for start, end, value in [(28, 32, 16000), (32, 34, 4)]:
            data = bytearray(wav_bytes())
            data[start:end] = value.to_bytes(end - start, "little")
            temporary = self.store.new_incoming()
            temporary.write_bytes(data)
            with self.assertRaises(StoreError):
                self.store.commit_segment("card1", "H1234", 1, temporary)

    def test_identifier_traversal_and_bool_numeric_values_rejected(self):
        for device in ["..", "a/b", "a@b", ""]:
            with self.assertRaises(StoreError):
                self.store.status(device, "H1234")
        one, _ = self.upload()
        for changes in [{"bytes": True}, {"id": "00000"}, {"id": "1"}]:
            with self.assertRaises(StoreError):
                self.complete([dict(one, **changes)])

    def test_worker_polls_saved_job_after_restart_and_combines_one_meeting(self):
        one, _ = self.upload()
        two, _ = self.upload(2)
        self.complete([one, two])
        client = FakeClient()
        worker = Worker(self.store, client, self.root / "calls", clock=lambda: 1000, poll_seconds=0)
        worker.run_once()  # submit segment 1, persist provider id
        self.assertEqual(len(client.submissions), 1)
        worker = Worker(self.store, client, self.root / "calls", clock=lambda: 1000, poll_seconds=0)
        for _ in range(5):
            worker.run_once()
        self.assertEqual(len(client.submissions), 2)
        self.assertEqual(json.loads(self.job().read_text())["state"], "complete")
        docs = list((self.root / "calls").glob("*.md"))
        self.assertEqual(len(docs), 1)
        self.assertIn("text-job-1", docs[0].read_text())
        self.assertIn("text-job-2", docs[0].read_text())
        worker.run_once()
        self.assertEqual(len(client.submissions), 2)

    def test_uncertain_submit_never_automatically_resubmits(self):
        one, _ = self.upload()
        self.complete([one])
        client = FakeClient(submit_error=AmbiguousSubmission("uncertain"))
        worker = Worker(self.store, client, self.root / "calls")
        worker.run_once()
        worker.run_once()
        self.assertEqual(len(client.submissions), 1)
        self.assertEqual(json.loads(self.job().read_text())["state"], "uncertain")

    def test_crash_after_submit_marker_is_uncertain(self):
        one, _ = self.upload()
        self.complete([one])
        job = json.loads(self.job().read_text())
        job["segments"][0]["state"] = "submitting"
        atomic_json(self.job(), job)
        client = FakeClient()
        Worker(self.store, client, self.root / "calls").run_once()
        self.assertEqual(client.submissions, [])
        self.assertEqual(json.loads(self.job().read_text())["state"], "uncertain")

    def test_poll_error_retries_poll_not_submit(self):
        one, _ = self.upload()
        self.complete([one])
        client = FakeClient()
        worker = Worker(self.store, client, self.root / "calls", clock=lambda: 1000, poll_seconds=0)
        worker.run_once()
        client.poll_error = RetryableProviderError("poll unavailable")
        worker.run_once()
        job = json.loads(self.job().read_text())
        self.assertEqual(job["segments"][0]["job_id"], "job-1")
        self.assertEqual(len(client.submissions), 1)
        client.poll_error = None
        job["next_attempt_at"] = 0
        atomic_json(self.job(), job)
        worker.run_once()
        self.assertEqual(len(client.submissions), 1)

    def test_old_per_segment_queue_is_ignored(self):
        old = self.store.root / "pending_stt"
        old.mkdir()
        (old / "legacy.json").write_text("{}")
        client = FakeClient()
        self.assertEqual(Worker(self.store, client, self.root / "calls").run_once(), 0)
        self.assertTrue((old / "legacy.json").exists())

    def test_worker_repairs_manifest_without_queue_after_crash(self):
        one, _ = self.upload()
        self.complete([one])
        self.job().unlink()
        client = FakeClient()
        Worker(self.store, client, self.root / "calls").run_once()
        self.assertTrue(self.job().exists())
        self.assertEqual(len(client.submissions), 1)

    def test_one_sample_tail_is_padded_only_for_provider_and_meeting_completes(self):
        buffer = io.BytesIO()
        with wave.open(buffer, "wb") as stream:
            stream.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
            stream.writeframes(b"\x01\x00")
        original = buffer.getvalue()
        temp = self.store.new_incoming()
        temp.write_bytes(original)
        self.store.commit_segment("card1", "H1234", 1, temp)
        manifest_segment = {"id": "00001", "sha256": hashlib.sha256(original).hexdigest(), "bytes": len(original)}
        self.complete([manifest_segment])
        client = FakeClient()
        worker = Worker(self.store, client, self.root / "calls", clock=lambda: 1000, poll_seconds=0)
        worker.run_once()
        self.assertEqual(client.observed_frames, [8000])
        self.assertFalse(client.submissions[0].exists())
        stored = self.store.session_dir("card1", "H1234") / "seg_001.wav"
        self.assertEqual(stored.read_bytes(), original)
        worker.run_once()
        self.assertEqual(json.loads(self.job().read_text())["state"], "complete")

    def test_completed_segment_is_rehashed_before_more_work_or_publish(self):
        one, _ = self.upload()
        two, _ = self.upload(2)
        self.complete([one, two])
        client = FakeClient()
        worker = Worker(self.store, client, self.root / "calls", clock=lambda: 1000, poll_seconds=0)
        worker.run_once()
        worker.run_once()
        source = self.store.session_dir("card1", "H1234") / "seg_001.wav"
        source.write_bytes(wav_bytes(3))
        worker.run_once()
        self.assertEqual(json.loads(self.job().read_text())["state"], "failed")
        self.assertEqual(len(client.submissions), 1)
        self.assertFalse((self.root / "calls").exists())

    def ready_other_session(self):
        data = wav_bytes()
        temporary = self.store.new_incoming()
        temporary.write_bytes(data)
        self.store.commit_segment("card1", "H9999", 1, temporary)
        descriptor = {"id": "00001", "sha256": hashlib.sha256(data).hexdigest(), "bytes": len(data)}
        self.store.complete("card1", "H9999", {"segments": [descriptor], "recovered": False})
        return self.store.job_path("card1", "H9999")

    def test_missing_audio_fails_only_its_job_and_next_meeting_progresses(self):
        one, _ = self.upload()
        self.complete([one])
        next_job = self.ready_other_session()
        (self.store.session_dir("card1", "H1234") / "seg_001.wav").unlink()
        client = FakeClient()
        worker = Worker(self.store, client, self.root / "calls", clock=lambda: 1000, poll_seconds=0)
        worker.run_once()
        self.assertEqual(json.loads(self.job().read_text())["state"], "failed")
        self.assertEqual(json.loads(next_job.read_text())["state"], "processing")
        self.assertEqual(len(client.submissions), 1)
        worker.run_once()
        self.assertEqual(json.loads(next_job.read_text())["state"], "complete")
        self.assertEqual(len(client.submissions), 1)

    def test_corrupt_job_is_preserved_and_never_recreated_from_manifest(self):
        one, _ = self.upload()
        self.complete([one])
        next_job = self.ready_other_session()
        original = b'{"state":"polling","segments":[{"job_id":"may-already-be-billed"}'
        self.job().write_bytes(original)
        client = FakeClient()
        worker = Worker(self.store, client, self.root / "calls", clock=lambda: 1000, poll_seconds=0)
        worker.run_once()
        self.assertEqual(json.loads(self.job().read_text())["state"], "failed")
        self.assertEqual(self.job().with_suffix(".bad").read_bytes(), original)
        self.assertEqual(len(client.submissions), 1)
        worker.run_once()
        self.assertEqual(json.loads(self.job().read_text())["state"], "failed")
        self.assertEqual(json.loads(next_job.read_text())["state"], "complete")
        self.assertEqual(len(client.submissions), 1)
        self.job().unlink()  # Quarantine must also prevent requeue after a lost failed stub.
        worker.run_once()
        self.assertEqual(json.loads(self.job().read_text())["state"], "failed")
        self.assertEqual(len(client.submissions), 1)

    def test_valid_json_missing_or_invalid_ids_is_quarantined_without_starving_queue(self):
        one, _ = self.upload()
        self.complete([one])
        next_job = self.ready_other_session()
        missing_ids = b'{"version":1,"state":"processing","segments":[]}'
        self.job().write_bytes(missing_ids)
        invalid_path = self.store.jobs / "bad!@H0000.json"
        invalid_ids = b'{"version":1,"state":"processing","device_id":"bad!","session_id":"H0000"}'
        invalid_path.write_bytes(invalid_ids)

        client = FakeClient()
        worker = Worker(self.store, client, self.root / "calls", clock=lambda: 1000, poll_seconds=0)
        worker.run_once()

        self.assertEqual(self.job().with_suffix(".bad").read_bytes(), missing_ids)
        self.assertEqual(invalid_path.with_suffix(".bad").read_bytes(), invalid_ids)
        self.assertEqual(json.loads(self.job().read_text())["state"], "failed")
        self.assertEqual(json.loads(invalid_path.read_text())["state"], "failed")
        self.assertEqual(json.loads(next_job.read_text())["state"], "processing")
        self.assertEqual(len(client.submissions), 1)
        worker.run_once()
        self.assertEqual(json.loads(next_job.read_text())["state"], "complete")
        self.assertEqual(len(client.submissions), 1)

    def test_invalid_manifest_path_is_ignored_without_starving_valid_job(self):
        next_job = self.ready_other_session()
        stray = self.store.storage / "bad!" / "H0000" / "manifest.json"
        stray.parent.mkdir(parents=True)
        stray.write_text('{"not":"a recorder manifest"}')

        client = FakeClient()
        worker = Worker(self.store, client, self.root / "calls", clock=lambda: 1000, poll_seconds=0)
        worker.run_once()

        self.assertEqual(json.loads(next_job.read_text())["state"], "processing")
        self.assertEqual(len(client.submissions), 1)
        self.assertEqual(list(self.store.jobs.glob("bad!*")), [])

    def test_job_alias_is_quarantined_without_duplicate_provider_submission(self):
        valid_job = self.ready_other_session()
        alias = self.store.jobs / "card1@H0000.json"
        original = valid_job.read_bytes()
        alias.write_bytes(original)

        client = FakeClient()
        worker = Worker(self.store, client, self.root / "calls", clock=lambda: 1000, poll_seconds=0)
        worker.run_once()
        worker.run_once()

        self.assertEqual(alias.with_suffix(".bad").read_bytes(), original)
        self.assertEqual(json.loads(alias.read_text())["state"], "failed")
        self.assertEqual(json.loads(valid_job.read_text())["state"], "complete")
        self.assertEqual(len(client.submissions), 1)


class FakeClient:
    def __init__(self, submit_error=None):
        self.submissions = []
        self.observed_frames = []
        self.submit_error = submit_error
        self.poll_error = None

    def submit(self, path):
        self.submissions.append(path)
        with wave.open(str(path), "rb") as audio:
            self.observed_frames.append(audio.getnframes())
        if self.submit_error:
            raise self.submit_error
        return f"job-{len(self.submissions)}"

    def poll(self, job_id):
        if self.poll_error:
            raise self.poll_error
        return {"status": "complete", "result": {"text": f"text-{job_id}"}}


if __name__ == "__main__":
    unittest.main()
