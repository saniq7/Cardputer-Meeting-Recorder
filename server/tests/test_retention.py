import hashlib
import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from server.store import SessionStore, StoreError
from server.worker import Worker
from server.tests.test_pipeline import FakeClient, wav_bytes


class RetentionTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.store = SessionStore(self.root / "data", minimum_free_bytes=0)
        self.client = FakeClient()
        self.worker = Worker(self.store, self.client, self.root / "calls", clock=lambda: 1000, poll_seconds=0)
        self.directory = self.store.session_dir("card1", "H1234")
        self.job_path = self.store.job_path("card1", "H1234")

    def tearDown(self):
        self.temp.cleanup()

    def prepare(self, count=1):
        self.segments = []
        for number in range(1, count + 1):
            data = wav_bytes(number)
            temporary = self.store.new_incoming()
            temporary.write_bytes(data)
            self.store.commit_segment("card1", "H1234", number, temporary)
            self.segments.append({"id": f"{number:05d}", "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()})
        self.payload = {"segments": self.segments, "recovered": False}
        self.store.complete("card1", "H1234", self.payload)

    def finish(self, count=1):
        for _ in range(count * 2):
            self.worker.run_once()

    def receipt(self):
        return json.loads((self.directory / "publication.json").read_text())

    def test_success_purges_only_its_raw_audio_after_durable_outputs(self):
        self.prepare()
        orphan = self.store.storage / "legacy" / "old.wav"
        orphan.parent.mkdir()
        orphan.write_bytes(wav_bytes())
        self.finish()
        self.assertEqual(json.loads(self.job_path.read_text())["state"], "complete")
        self.assertEqual(list(self.directory.glob("*.wav")), [])
        receipt = self.receipt()
        self.assertTrue(receipt["raw_purged_at"])
        for output in receipt["outputs"].values():
            data = Path(output["path"]).read_bytes()
            self.assertEqual(hashlib.sha256(data).hexdigest(), output["sha256"])
            self.assertEqual(len(data), output["bytes"])
        self.assertTrue(orphan.exists())

    def test_status_duplicate_put_and_repeat_complete_work_after_purge(self):
        self.prepare()
        self.finish()
        self.assertFalse((self.directory / "seg_001.wav").exists())
        self.assertEqual(self.store.status("card1", "H1234")["segments"], self.segments)
        temporary = self.store.new_incoming()
        temporary.write_bytes(wav_bytes())
        self.assertEqual(self.store.commit_segment("card1", "H1234", 1, temporary), {"committed": True, "dedup": True})
        self.assertFalse((self.directory / "seg_001.wav").exists())
        self.assertEqual(self.store.complete("card1", "H1234", self.payload), {"committed": True})
        temporary = self.store.new_incoming()
        temporary.write_bytes(wav_bytes(2))
        with self.assertRaises(StoreError) as error:
            self.store.commit_segment("card1", "H1234", 1, temporary)
        self.assertEqual(error.exception.status_code, 409)
        bad = {"segments": [dict(self.segments[0], sha256="0" * 64)], "recovered": False}
        with self.assertRaises(StoreError):
            self.store.complete("card1", "H1234", bad)
        with self.assertRaises(StoreError):
            self.store.complete("card1", "H1234", dict(self.payload, recovered=True))
        self.worker.run_once()
        self.assertEqual(len(self.client.submissions), 1)

    def test_lost_job_restores_complete_from_publication_without_stt(self):
        self.prepare()
        self.finish()
        self.job_path.unlink()
        self.assertEqual(self.store.complete("card1", "H1234", self.payload), {"committed": True})
        self.assertEqual(json.loads(self.job_path.read_text())["state"], "complete")
        self.job_path.unlink()
        self.worker.run_once()
        self.assertEqual(json.loads(self.job_path.read_text())["state"], "complete")
        self.assertEqual(len(self.client.submissions), 1)

    def test_purge_retries_after_partial_deletion_without_resubmission(self):
        self.prepare(2)
        original_unlink = Path.unlink

        def interrupted_unlink(path, *args, **kwargs):
            if path == self.directory / "seg_002.wav":
                raise OSError("simulated storage interruption")
            return original_unlink(path, *args, **kwargs)

        with patch.object(Path, "unlink", interrupted_unlink):
            self.finish(2)
        self.assertFalse((self.directory / "seg_001.wav").exists())
        self.assertTrue((self.directory / "seg_002.wav").exists())
        self.assertEqual(json.loads(self.job_path.read_text())["state"], "complete")
        self.assertIsNone(self.receipt()["raw_purged_at"])
        self.worker.run_once()
        self.assertEqual(list(self.directory.glob("*.wav")), [])
        self.assertTrue(self.receipt()["raw_purged_at"])
        self.assertEqual(len(self.client.submissions), 2)

    def test_publication_survives_crash_before_complete_job_save(self):
        self.prepare()
        original_save = self.worker._save

        def fail_complete(path, job, state, delay=0):
            if state == "complete":
                raise OSError("simulated job save interruption")
            return original_save(path, job, state, delay)

        with patch.object(self.worker, "_save", fail_complete):
            self.finish()
        self.assertTrue((self.directory / "publication.json").exists())
        self.assertTrue((self.directory / "seg_001.wav").exists())
        self.worker.run_once()
        self.assertEqual(json.loads(self.job_path.read_text())["state"], "complete")
        self.assertFalse((self.directory / "seg_001.wav").exists())
        self.assertEqual(len(self.client.submissions), 1)

    def make_legacy_complete(self):
        self.prepare()
        self.finish()
        (self.directory / "publication.json").unlink(missing_ok=True)
        (self.directory / "seg_001.wav").write_bytes(wav_bytes())

    def test_legacy_completed_job_migrates_only_verified_existing_outputs(self):
        self.make_legacy_complete()
        self.worker.run_once()
        self.assertTrue(self.receipt()["raw_purged_at"])
        self.assertFalse((self.directory / "seg_001.wav").exists())
        self.assertEqual(len(self.client.submissions), 1)

    def test_legacy_missing_or_changed_output_keeps_raw_audio(self):
        self.make_legacy_complete()
        markdown = self.root / "calls" / "cardputer_card1_H1234.md"
        markdown.write_text("unverified replacement")
        self.worker.run_once()
        self.assertFalse((self.directory / "publication.json").exists())
        self.assertTrue((self.directory / "seg_001.wav").exists())
        self.assertEqual(json.loads(self.job_path.read_text())["state"], "failed")
        self.assertEqual(len(self.client.submissions), 1)

    def test_legacy_missing_json_keeps_raw_audio_without_migration(self):
        self.make_legacy_complete()
        (self.root / "calls" / "cardputer_card1_H1234.json").unlink()
        self.worker.run_once()
        self.assertFalse((self.directory / "publication.json").exists())
        self.assertTrue((self.directory / "seg_001.wav").exists())
        self.assertEqual(json.loads(self.job_path.read_text())["state"], "failed")
        self.assertEqual(len(self.client.submissions), 1)

    def test_failed_json_publication_keeps_source_and_has_no_receipt(self):
        self.prepare()
        from server.worker import atomic_bytes as original_atomic_bytes

        def fail_json(path, data):
            if path.parent == self.root / "calls" and path.suffix == ".json":
                raise OSError("simulated transcript write failure")
            return original_atomic_bytes(path, data)

        with patch("server.worker.atomic_bytes", fail_json):
            self.finish()
        self.assertTrue((self.root / "calls" / "cardputer_card1_H1234.md").exists())
        self.assertFalse((self.directory / "publication.json").exists())
        self.assertTrue((self.directory / "seg_001.wav").exists())
        self.assertEqual(json.loads(self.job_path.read_text())["state"], "failed")
        self.worker.run_once()
        self.assertTrue((self.directory / "seg_001.wav").exists())
        self.assertEqual(len(self.client.submissions), 1)

    def test_failed_uncertain_and_uncommitted_inputs_are_retained(self):
        from server.nexara import AmbiguousSubmission
        self.prepare()
        self.client.submit_error = AmbiguousSubmission("unknown outcome")
        self.worker.run_once()
        self.assertTrue((self.directory / "seg_001.wav").exists())
        self.assertFalse((self.directory / "publication.json").exists())
        data = wav_bytes()
        temporary = self.store.new_incoming()
        temporary.write_bytes(data)
        self.store.commit_segment("card1", "OPEN", 1, temporary)
        self.worker.run_once()
        self.assertTrue((self.store.session_dir("card1", "OPEN") / "seg_001.wav").exists())

    def test_corrupted_publication_fails_closed_without_new_submission(self):
        self.prepare()
        self.finish()
        receipt_path = self.directory / "publication.json"
        receipt = self.receipt()
        receipt["manifest_sha256"] = "0" * 64
        receipt_path.write_text(json.dumps(receipt))
        with self.assertRaises(StoreError):
            self.store.complete("card1", "H1234", self.payload)
        self.worker.run_once()
        self.assertEqual(len(self.client.submissions), 1)
