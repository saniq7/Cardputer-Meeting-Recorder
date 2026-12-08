import hashlib
import json
import tempfile
import unittest
from pathlib import Path

from server.store import SessionStore, StoreError, atomic_json
from server.tests.test_pipeline import FakeClient, wav_bytes
from server.worker import Worker


class DeleteMeetingTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.store = SessionStore(self.root / "data", minimum_free_bytes=0)
        self.client = FakeClient()
        self.calls = self.root / "calls"
        self.worker = Worker(self.store, self.client, self.calls, clock=lambda: 1000, poll_seconds=0)

    def tearDown(self):
        self.temp.cleanup()

    def prepare(self, device="card1", session="H1234"):
        data = wav_bytes()
        temporary = self.store.new_incoming()
        temporary.write_bytes(data)
        self.store.commit_segment(device, session, 1, temporary)
        segment = {"id": "00001", "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
        self.store.complete(device, session, {"segments": [segment], "recovered": False})
        return segment

    def test_delete_is_durable_before_worker_and_blocks_every_replay(self):
        result = self.store.request_delete("card1", "NEVER_UPLOADED")
        self.assertEqual(result, {"deleted": False, "status": "deleting"})
        self.assertEqual(self.store.status("card1", "NEVER_UPLOADED"), {
            "committed": False, "status": "deleting", "recovered": False, "segments": []})

        temporary = self.store.new_incoming()
        temporary.write_bytes(wav_bytes())
        with self.assertRaises(StoreError) as upload_error:
            self.store.commit_segment("card1", "NEVER_UPLOADED", 1, temporary)
        self.assertEqual(upload_error.exception.status_code, 410)
        with self.assertRaises(StoreError) as complete_error:
            self.store.complete("card1", "NEVER_UPLOADED", {
                "segments": [{"id": "00001", "bytes": 45, "sha256": "0" * 64}], "recovered": False})
        self.assertEqual(complete_error.exception.status_code, 410)

        self.worker.run_once()
        self.assertEqual(self.store.request_delete("card1", "NEVER_UPLOADED"), {
            "deleted": True, "status": "deleted"})
        self.assertEqual(self.store.status("card1", "NEVER_UPLOADED")["status"], "deleted")

    def test_pending_job_and_exact_outputs_are_removed_but_other_meeting_survives(self):
        self.prepare()
        other = self.prepare("card1", "H9999")
        outside = self.root / "must-survive.md"
        outside.write_text("unrelated")
        directory = self.store.session_dir("card1", "H1234")
        receipt = {
            "version": 1, "device_id": "card1", "session_id": "H1234",
            "manifest_sha256": "0" * 64, "segments": [], "recovered": False,
            "published_at": "bad", "raw_purged_at": None,
            "outputs": {"markdown": {"path": str(outside), "sha256": "0" * 64, "bytes": 1},
                        "json": {"path": str(outside), "sha256": "0" * 64, "bytes": 1}},
        }
        atomic_json(directory / "publication.json", receipt)
        (self.calls / "cardputer_card1_H1234.md").parent.mkdir(parents=True)
        (self.calls / "cardputer_card1_H1234.md").write_text("transcript")
        (self.calls / "cardputer_card1_H1234.json").write_text('{"transcript":"private"}')
        output_temp = self.calls / (".cardputer_card1_H1234.md." + "a" * 32 + ".tmp")
        output_temp.write_text("crash transcript")
        unrelated_temp = self.calls / ".cardputer_card1_H1234.md.not-ours.tmp"
        unrelated_temp.write_text("unrelated")
        job_temp = self.store.jobs / (".card1@H1234.json." + "b" * 32 + ".tmp")
        job_temp.write_text('{"transcript":"crash transcript"}')

        self.store.request_delete("card1", "H1234")
        self.worker.run_once()

        self.assertFalse(directory.exists())
        self.assertFalse(self.store.job_path("card1", "H1234").exists())
        self.assertFalse((self.calls / "cardputer_card1_H1234.md").exists())
        self.assertFalse((self.calls / "cardputer_card1_H1234.json").exists())
        self.assertFalse(output_temp.exists())
        self.assertFalse(job_temp.exists())
        self.assertTrue(unrelated_temp.exists())
        self.assertTrue(outside.exists())
        self.assertEqual(self.store.status("card1", "H1234")["status"], "deleted")
        self.assertEqual(self.store.status("card1", "H9999")["segments"], [other])

    def test_delete_during_provider_poll_never_publishes_result_or_resubmits(self):
        self.prepare()
        self.worker.run_once()  # Submit once and persist the provider id.

        store = self.store

        class DeleteOnPoll:
            def submit(self, path):
                raise AssertionError("must not resubmit")

            def poll(self, job_id):
                store.request_delete("card1", "H1234")
                return {"status": "complete", "result": {"text": "must not be published"}}

        Worker(self.store, DeleteOnPoll(), self.calls, clock=lambda: 1000, poll_seconds=0).run_once()
        self.assertFalse((self.calls / "cardputer_card1_H1234.md").exists())
        self.worker.run_once()  # Restart-safe cleanup.
        self.assertEqual(self.store.status("card1", "H1234")["status"], "deleted")
        self.assertFalse(self.store.job_path("card1", "H1234").exists())

    def test_delete_after_submit_intent_prevents_provider_call(self):
        self.prepare()
        worker = Worker(self.store, self.client, self.calls, clock=lambda: 1000, poll_seconds=0)
        original_save_active = worker._save_active

        def delete_after_intent(path, job, state, delay=0):
            original_save_active(path, job, state, delay)
            if job["segments"][0]["state"] == "submitting":
                self.store.request_delete("card1", "H1234")

        worker._save_active = delete_after_intent
        worker.run_once()

        self.assertEqual(self.client.submissions, [])
        self.assertEqual(self.store.status("card1", "H1234")["status"], "deleting")

    def test_cleanup_resumes_after_interruption_without_recreating_job(self):
        self.prepare()
        self.store.request_delete("card1", "H1234")
        original_unlink = __import__("os").unlink
        transcript = self.calls / "cardputer_card1_H1234.md"
        transcript.parent.mkdir(parents=True)
        transcript.write_text("private")

        def interrupted(path, *args, **kwargs):
            if path == "card1@H1234.json" and kwargs.get("dir_fd") is not None:
                raise OSError("simulated interruption")
            return original_unlink(path, *args, **kwargs)

        from unittest.mock import patch
        with patch("server.store.os.unlink", interrupted):
            self.worker.run_once()
        self.assertEqual(self.store.status("card1", "H1234")["status"], "deleting")
        self.assertFalse(transcript.exists())

        restarted = Worker(self.store, self.client, self.calls, clock=lambda: 1000, poll_seconds=0)
        restarted.run_once()
        self.assertEqual(self.store.status("card1", "H1234")["status"], "deleted")
        self.assertFalse(self.store.job_path("card1", "H1234").exists())

    def test_session_directory_swap_to_symlink_never_touches_external_target(self):
        import os
        from unittest.mock import patch

        self.prepare()
        self.store.request_delete("card1", "H1234")
        session = self.store.session_dir("card1", "H1234")
        parked = session.with_name("PARKED")
        external = self.root / "outside"
        external.mkdir()
        outside_file = external / "must-survive.txt"
        outside_file.write_text("unrelated")
        original_open = os.open
        swapped = False

        def swap_before_open(path, flags, *args, **kwargs):
            nonlocal swapped
            if path == "H1234" and kwargs.get("dir_fd") is not None and not swapped:
                swapped = True
                session.rename(parked)
                session.symlink_to(external, target_is_directory=True)
            return original_open(path, flags, *args, **kwargs)

        with patch("server.store.os.open", swap_before_open):
            with self.assertRaises(StoreError):
                self.store.finalize_delete("card1", "H1234", self.calls)

        self.assertTrue(outside_file.exists())
        self.assertEqual(self.store.status("card1", "H1234")["status"], "deleting")

    def test_delete_after_publication_removes_transcript_and_receipts(self):
        self.prepare()
        self.worker.run_once()
        self.worker.run_once()
        self.assertTrue((self.calls / "cardputer_card1_H1234.md").exists())

        self.store.request_delete("card1", "H1234")
        self.worker.run_once()

        self.assertFalse((self.calls / "cardputer_card1_H1234.md").exists())
        self.assertFalse((self.calls / "cardputer_card1_H1234.json").exists())
        self.assertEqual(self.store.request_delete("card1", "H1234"), {
            "deleted": True, "status": "deleted"})


if __name__ == "__main__":
    unittest.main()
