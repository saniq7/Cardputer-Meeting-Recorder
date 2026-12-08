import hashlib
import tempfile
import unittest
from datetime import datetime, timezone
from pathlib import Path

from server.store import SessionStore, StoreError
from server.tests.test_pipeline import wav_bytes


class MeetingIndexTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.store = SessionStore(Path(self.temp.name) / "data", minimum_free_bytes=0)

    def tearDown(self):
        self.temp.cleanup()

    def prepare(self, device, session):
        data = wav_bytes()
        temporary = self.store.new_incoming()
        temporary.write_bytes(data)
        self.store.commit_segment(device, session, 1, temporary)
        segment = {"id": "00001", "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
        self.store.complete(device, session, {"segments": [segment], "recovered": False})
        return len(data) - 44

    def test_index_is_paginated_isolated_and_contains_metadata_only(self):
        pcm_bytes = 0
        for number in range(18):
            pcm_bytes = self.prepare("card1", f"{number:016X}")
        self.prepare("card2", "0000000000000000")
        self.prepare("card1", "NOT_HEX")

        first = self.store.sessions_index("card1", "")
        self.assertEqual(len(first["sessions"]), 16)
        self.assertEqual(first["next"], "000000000000000F")
        self.assertEqual([item["session_id"] for item in first["sessions"]],
                         [f"{number:016X}" for number in range(16)])
        self.assertTrue(all(item["pcm_bytes"] == pcm_bytes for item in first["sessions"]))
        self.assertTrue(all(item["status"] == "queued" for item in first["sessions"]))
        self.assertTrue(all(type(item["committed_epoch"]) is int for item in first["sessions"]))
        self.assertLessEqual(max(item["committed_epoch"] for item in first["sessions"]),
                             int(datetime.now(timezone.utc).timestamp()))

        second = self.store.sessions_index("card1", first["next"])
        self.assertEqual([item["session_id"] for item in second["sessions"]],
                         ["0000000000000010", "0000000000000011"])
        self.assertEqual(second["next"], "-")

    def test_deleting_is_visible_then_deleted_is_excluded(self):
        session = "ABCDEF0123456789"
        self.prepare("card1", session)
        self.store.request_delete("card1", session)
        item = self.store.sessions_index("card1", "")["sessions"][0]
        self.assertEqual(item["status"], "deleting")
        self.store.finalize_delete("card1", session, Path(self.temp.name) / "calls")
        self.assertEqual(self.store.sessions_index("card1", "")["sessions"], [])

    def test_after_and_device_are_strictly_validated(self):
        for after in ["0", "abcdef0123456789", "../0000000000000"]:
            with self.assertRaises(StoreError) as caught:
                self.store.sessions_index("card1", after)
            self.assertEqual(caught.exception.status_code, 400)
        with self.assertRaises(StoreError):
            self.store.sessions_index("../card1", "")

    def test_non_object_manifest_or_job_does_not_break_other_index_rows(self):
        good = "BBBBBBBBBBBBBBBB"
        bad_manifest = "AAAAAAAAAAAAAAAA"
        bad_job = "CCCCCCCCCCCCCCCC"
        self.prepare("card1", good)
        (self.store.session_dir("card1", bad_manifest)).mkdir(parents=True)
        (self.store.session_dir("card1", bad_manifest) / "manifest.json").write_text("[]")
        self.prepare("card1", bad_job)
        self.store.job_path("card1", bad_job).write_text("[]")

        page = self.store.sessions_index("card1", "")

        self.assertEqual([item["session_id"] for item in page["sessions"]], [good])


if __name__ == "__main__":
    unittest.main()
