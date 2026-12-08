"""Durable file storage shared by the HTTP receiver and single STT worker."""
import contextlib
import fcntl
import hashlib
import json
import os
import re
import shutil
import stat
import uuid
import wave
from datetime import datetime, timezone
from pathlib import Path

MAX_BODY_BYTES = 25 * 1024 * 1024
ID_RE = re.compile(r"^[A-Za-z0-9_-]{1,64}$")
SHA_RE = re.compile(r"^[0-9a-f]{64}$")
DIRECTORY_FLAGS = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW


class StoreError(Exception):
    def __init__(self, status_code, detail):
        self.status_code = status_code
        self.detail = detail
        super().__init__(detail)


def now_iso():
    return datetime.now(timezone.utc).isoformat()


def fsync_dir(path):
    fd = os.open(path, os.O_RDONLY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def durable_mkdir(path):
    path = Path(path)
    if not path.exists():
        durable_mkdir(path.parent)
        path.mkdir(exist_ok=True)
        fsync_dir(path.parent)


def atomic_bytes(path, data):
    path = Path(path)
    durable_mkdir(path.parent)
    temporary = path.with_name(f".{path.name}.{uuid.uuid4().hex}.tmp")
    try:
        with temporary.open("xb") as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
        fsync_dir(path.parent)
    finally:
        temporary.unlink(missing_ok=True)


def atomic_json(path, data):
    atomic_bytes(path, (json.dumps(data, ensure_ascii=False, indent=2) + "\n").encode())


def read_json(path):
    return json.loads(Path(path).read_text(encoding="utf-8"))


@contextlib.contextmanager
def open_directory(path, dir_fd=None):
    fd = os.open(path, DIRECTORY_FLAGS, dir_fd=dir_fd)
    try:
        yield fd
    finally:
        os.close(fd)


def read_json_at(directory_fd, name):
    fd = os.open(name, os.O_RDONLY | os.O_NOFOLLOW, dir_fd=directory_fd)
    try:
        with os.fdopen(fd, "r", encoding="utf-8") as stream:
            fd = -1
            return json.load(stream)
    finally:
        if fd >= 0:
            os.close(fd)


def atomic_json_at(directory_fd, name, data):
    temporary = f".{name}.{uuid.uuid4().hex}.tmp"
    fd = -1
    try:
        fd = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW,
                     0o644, dir_fd=directory_fd)
        payload = (json.dumps(data, ensure_ascii=False, indent=2) + "\n").encode()
        with os.fdopen(fd, "wb") as stream:
            fd = -1
            stream.write(payload)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, name, src_dir_fd=directory_fd, dst_dir_fd=directory_fd)
        os.fsync(directory_fd)
    finally:
        if fd >= 0:
            os.close(fd)
        try:
            os.unlink(temporary, dir_fd=directory_fd)
        except FileNotFoundError:
            pass


def unlink_matching(directory_fd, predicate):
    """Unlink selected non-directory entries without following a mutable parent path."""
    for name in os.listdir(directory_fd):
        if not predicate(name):
            continue
        try:
            info = os.stat(name, dir_fd=directory_fd, follow_symlinks=False)
        except FileNotFoundError:
            continue
        if stat.S_ISDIR(info.st_mode):
            raise StoreError(409, "unexpected cleanup directory; manual reconciliation required")
        try:
            os.unlink(name, dir_fd=directory_fd)
        except FileNotFoundError:
            continue
    os.fsync(directory_fd)


def fingerprint(path):
    digest = hashlib.sha256()
    size = 0
    with Path(path).open("rb") as stream:
        for chunk in iter(lambda: stream.read(65536), b""):
            digest.update(chunk)
            size += len(chunk)
    return {"sha256": digest.hexdigest(), "bytes": size}


def validate_wav(path):
    if not 44 < path.stat().st_size <= MAX_BODY_BYTES:
        raise StoreError(422, "invalid WAV size")
    total_size = path.stat().st_size
    # Validate the RIFF container independently: wave ignores bytes beyond its data chunk.
    with path.open("rb") as container:
        header = container.read(12)
        if header[:4] != b"RIFF" or header[8:] != b"WAVE" or int.from_bytes(header[4:8], "little") + 8 != total_size:
            raise StoreError(422, "WAV container size mismatch")
        counts = {b"fmt ": 0, b"data": 0}
        while container.tell() < total_size:
            chunk_header = container.read(8)
            if len(chunk_header) != 8:
                raise StoreError(422, "truncated WAV chunk header")
            chunk_size = int.from_bytes(chunk_header[4:], "little")
            if chunk_header[:4] in counts:
                counts[chunk_header[:4]] += 1
            next_offset = container.tell() + chunk_size + (chunk_size % 2)
            if next_offset > total_size:
                raise StoreError(422, "truncated WAV chunk")
            if chunk_header[:4] == b"fmt ":
                if chunk_size < 16:
                    raise StoreError(422, "invalid WAV format chunk")
                fmt = container.read(16)
                values = [int.from_bytes(fmt[start:end], "little") for start, end in
                          [(0, 2), (2, 4), (4, 8), (8, 12), (12, 14), (14, 16)]]
                if values != [1, 1, 16000, 32000, 2, 16]:
                    raise StoreError(422, "expected 16 kHz mono signed 16-bit PCM")
            container.seek(next_offset)
        if counts != {b"fmt ": 1, b"data": 1}:
            raise StoreError(422, "expected one format and one audio chunk")
    try:
        with wave.open(str(path), "rb") as stream:
            if stream.getnchannels() != 1 or stream.getsampwidth() != 2:
                raise StoreError(422, "expected 16-bit mono PCM WAV")
            if stream.getframerate() != 16000 or not stream.getnframes():
                raise StoreError(422, "invalid WAV sample rate or duration")
            expected = stream.getnframes() * 2
            actual = 0
            while chunk := stream.readframes(32768):
                actual += len(chunk)
            if actual != expected:
                raise StoreError(422, "truncated WAV")
    except (wave.Error, EOFError) as exc:
        raise StoreError(422, "invalid PCM WAV") from exc


class SessionStore:
    def __init__(self, root, minimum_free_bytes=1024 * 1024 * 1024):
        self.root = Path(root)
        self.storage = self.root / "storage"
        self.incoming = self.root / "incoming"
        self.jobs = self.root / "session_jobs"
        self.deletions = self.root / "session_deletions"
        self.minimum_free_bytes = minimum_free_bytes
        deletion_missing = not self.deletions.exists()
        for directory in [self.storage, self.incoming, self.jobs, self.root / "locks", self.deletions]:
            durable_mkdir(directory)
        # On upgrades the root worker may initialize this new directory first.
        # Match the established queue ownership so the recorder receiver can enqueue requests.
        if deletion_missing and os.geteuid() == 0:
            with open_directory(self.root) as root_fd:
                with open_directory("session_jobs", root_fd) as jobs_fd, open_directory("session_deletions", root_fd) as deletions_fd:
                    reference = os.fstat(jobs_fd)
                    os.fchown(deletions_fd, reference.st_uid, reference.st_gid)
                    os.fchmod(deletions_fd, reference.st_mode & 0o777)

    def validate_ids(self, device_id, session_id):
        if not all(isinstance(value, str) and ID_RE.fullmatch(value) for value in [device_id, session_id]):
            raise StoreError(400, "invalid device_id or session_id")

    def session_dir(self, device_id, session_id):
        self.validate_ids(device_id, session_id)
        return self.storage / device_id / session_id

    def job_path(self, device_id, session_id):
        self.validate_ids(device_id, session_id)
        return self.jobs / f"{device_id}@{session_id}.json"

    def deletion_path(self, device_id, session_id):
        self.validate_ids(device_id, session_id)
        return self.deletions / f"{device_id}@{session_id}.json"

    def deletion_status(self, device_id, session_id):
        """Return the durable deletion state; marker existence always blocks replay."""
        path = self.deletion_path(device_id, session_id)
        if not path.exists():
            return None
        try:
            marker = read_json(path)
            if (not isinstance(marker, dict) or marker.get("version") != 1 or
                    marker.get("device_id") != device_id or marker.get("session_id") != session_id or
                    marker.get("status") not in ["deleting", "deleted"]):
                raise ValueError("invalid deletion marker")
            return marker["status"]
        except (OSError, ValueError, TypeError):
            # Fail closed: a damaged marker must never permit audio replay/recreation.
            return "deleting"

    def _raise_if_deleting(self, device_id, session_id):
        if self.deletion_path(device_id, session_id).exists():
            raise StoreError(410, "session deleted")

    def ensure_active(self, device_id, session_id):
        with self.session_lock(device_id, session_id):
            self._raise_if_deleting(device_id, session_id)

    @contextlib.contextmanager
    def active_session(self, device_id, session_id):
        """Serialize an irreversible worker action against a deletion request."""
        with self.session_lock(device_id, session_id):
            self._raise_if_deleting(device_id, session_id)
            yield

    def request_delete(self, device_id, session_id):
        path = self.deletion_path(device_id, session_id)
        with self.session_lock(device_id, session_id):
            status = self.deletion_status(device_id, session_id)
            if status:
                return {"deleted": status == "deleted", "status": status}
            marker = {"version": 1, "device_id": device_id, "session_id": session_id,
                      "status": "deleting", "requested_at": now_iso(), "deleted_at": None}
            atomic_json(path, marker)
            return {"deleted": False, "status": "deleting"}

    def pending_deletions(self):
        """Yield only valid requests; malformed markers remain blocking for manual repair."""
        for path in sorted(self.deletions.glob("*.json")):
            try:
                marker = read_json(path)
                device_id, session_id = marker["device_id"], marker["session_id"]
                if path != self.deletion_path(device_id, session_id):
                    continue
                if marker.get("version") == 1 and marker.get("status") == "deleting":
                    yield device_id, session_id
            except (OSError, ValueError, TypeError, KeyError, StoreError):
                continue

    def finalize_delete(self, device_id, session_id, output_dir):
        """Root-worker cleanup using canonical names only, never receipt-provided paths."""
        marker_name = self.deletion_path(device_id, session_id).name
        output_dir = Path(output_dir).absolute()
        with self.session_lock(device_id, session_id):
            try:
                with open_directory(self.root) as root_fd, open_directory("session_deletions", root_fd) as deletions_fd:
                    try:
                        marker = read_json_at(deletions_fd, marker_name)
                        if (not isinstance(marker, dict) or marker.get("version") != 1 or
                                marker.get("device_id") != device_id or marker.get("session_id") != session_id or
                                marker.get("status") not in ["deleting", "deleted"]):
                            raise ValueError("invalid deletion marker")
                    except FileNotFoundError as exc:
                        raise StoreError(409, "deletion was not requested") from exc
                    except (OSError, ValueError, TypeError, AttributeError) as exc:
                        raise StoreError(409, "invalid deletion marker; manual reconciliation required") from exc
                    if marker["status"] == "deleted":
                        return {"deleted": True, "status": "deleted"}

                    name = f"cardputer_{device_id}_{session_id}"
                    exact_outputs = {name + ".md", name + ".json"}
                    output_temporary = re.compile(
                        rf"\.cardputer_{re.escape(device_id)}_{re.escape(session_id)}\.(?:md|json)\.[0-9a-f]{{32}}\.tmp")
                    try:
                        with open_directory(output_dir) as output_fd:
                            unlink_matching(output_fd, lambda item: item in exact_outputs or bool(output_temporary.fullmatch(item)))
                    except FileNotFoundError:
                        pass

                    job_name = self.job_path(device_id, session_id).name
                    exact_jobs = {job_name, Path(job_name).with_suffix(".bad").name}
                    job_temporary = re.compile(rf"\.{re.escape(job_name)}\.[0-9a-f]{{32}}\.tmp")
                    with open_directory("session_jobs", root_fd) as jobs_fd:
                        unlink_matching(jobs_fd, lambda item: item in exact_jobs or bool(job_temporary.fullmatch(item)))

                    self._purge_session_at(root_fd, device_id, session_id)

                    marker["status"] = "deleted"
                    marker["deleted_at"] = now_iso()
                    atomic_json_at(deletions_fd, marker_name, marker)
                    return {"deleted": True, "status": "deleted"}
            except StoreError:
                raise
            except OSError as exc:
                raise StoreError(409, "cleanup path changed; deletion deferred") from exc

    def _purge_session_at(self, root_fd, device_id, session_id):
        """Delete a session through stable directory descriptors owned by this cleanup pass."""
        with open_directory("storage", root_fd) as storage_fd:
            try:
                with open_directory(device_id, storage_fd) as device_fd:
                    device_identity = os.fstat(device_fd)
                    try:
                        with open_directory(session_id, device_fd) as session_fd:
                            session_identity = os.fstat(session_fd)
                            unlink_matching(session_fd, lambda item: True)
                            current = os.stat(session_id, dir_fd=device_fd, follow_symlinks=False)
                            if (current.st_dev, current.st_ino) != (session_identity.st_dev, session_identity.st_ino):
                                raise StoreError(409, "session directory changed; deletion deferred")
                        os.rmdir(session_id, dir_fd=device_fd)
                        os.fsync(device_fd)
                        try:
                            os.stat(session_id, dir_fd=device_fd, follow_symlinks=False)
                            raise StoreError(409, "session directory reappeared; deletion deferred")
                        except FileNotFoundError:
                            pass
                    except FileNotFoundError:
                        pass
                    current_device = os.stat(device_id, dir_fd=storage_fd, follow_symlinks=False)
                    if (current_device.st_dev, current_device.st_ino) != (device_identity.st_dev, device_identity.st_ino):
                        raise StoreError(409, "device directory changed; deletion deferred")
            except FileNotFoundError:
                pass

    def sessions_index(self, device_id, after=""):
        """Return one metadata-only page of committed managed sessions."""
        self.validate_ids(device_id, "index")
        if not isinstance(after, str) or (after and not re.fullmatch(r"[0-9A-F]{16}", after)):
            raise StoreError(400, "invalid index cursor")
        device_dir = self.storage / device_id
        if not device_dir.is_dir() or device_dir.is_symlink():
            return {"next": "-", "sessions": []}
        identifiers = sorted(
            entry.name for entry in device_dir.iterdir()
            if entry.is_dir() and not entry.is_symlink() and re.fullmatch(r"[0-9A-F]{16}", entry.name)
            and entry.name > after
        )
        sessions = []
        for session_id in identifiers:
            with self.session_lock(device_id, session_id):
                deletion = self.deletion_status(device_id, session_id)
                if deletion == "deleted":
                    continue
                directory = self.session_dir(device_id, session_id)
                manifest_path = directory / "manifest.json"
                if not manifest_path.exists():
                    continue
                try:
                    manifest = read_json(manifest_path)
                    if not isinstance(manifest, dict):
                        continue
                    if manifest.get("device_id") != device_id or manifest.get("session_id") != session_id:
                        continue
                    normalized = self.normalize_manifest({key: manifest[key] for key in ["segments", "recovered"]})
                    committed = datetime.fromisoformat(manifest["committed_at"])
                    if committed.utcoffset() is None or committed.utcoffset().total_seconds() != 0:
                        continue
                    if deletion:
                        status = deletion
                    else:
                        receipt = self.publication(device_id, session_id)
                        job_path = self.job_path(device_id, session_id)
                        job = read_json(job_path) if job_path.exists() else {}
                        if not isinstance(job, dict):
                            continue
                        status = job.get("state") or ("complete" if receipt else "queued")
                    if status not in ["complete", "queued", "processing", "retry", "failed", "uncertain", "deleting"]:
                        continue
                    sessions.append({"session_id": session_id,
                                     "committed_epoch": int(committed.timestamp()),
                                     "pcm_bytes": sum(max(0, segment["bytes"] - 44)
                                                      for segment in normalized["segments"]),
                                     "status": status})
                except (OSError, ValueError, TypeError, KeyError, StoreError):
                    continue
            if len(sessions) == 17:
                break
        more = len(sessions) > 16
        page = sessions[:16]
        return {"next": page[-1]["session_id"] if more else "-", "sessions": page}

    @contextlib.contextmanager
    def session_lock(self, device_id, session_id):
        self.validate_ids(device_id, session_id)
        # flock does not write file contents. Read-only open lets the recorder
        # use a root-created repair lock (0644) without requiring root ownership.
        with open_directory(self.root) as root_fd, open_directory("locks", root_fd) as locks_fd:
            fd = os.open(f"{device_id}@{session_id}.lock", os.O_RDONLY | os.O_CREAT | os.O_NOFOLLOW,
                         0o644, dir_fd=locks_fd)
        with os.fdopen(fd, "r") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            yield

    def new_incoming(self):
        if shutil.disk_usage(self.root).free < self.minimum_free_bytes:
            raise StoreError(507, "insufficient storage")
        return self.incoming / f"{uuid.uuid4().hex}.part"

    def publication(self, device_id, session_id):
        """Read a durable publication receipt, bound to the immutable manifest."""
        directory = self.session_dir(device_id, session_id)
        path = directory / "publication.json"
        if not path.exists():
            return None
        try:
            receipt = read_json(path)
            manifest = read_json(directory / "manifest.json")
            if not isinstance(receipt, dict) or type(receipt.get("version")) is not int or receipt["version"] != 1:
                raise ValueError("invalid receipt version")
            if receipt["device_id"] != device_id or receipt["session_id"] != session_id:
                raise ValueError("receipt identity mismatch")
            if receipt["manifest_sha256"] != fingerprint(directory / "manifest.json")["sha256"]:
                raise ValueError("manifest changed")
            self.normalize_manifest({key: receipt[key] for key in ["segments", "recovered"]})
            if any(receipt[key] != manifest[key] for key in ["segments", "recovered"]):
                raise ValueError("receipt manifest mismatch")
            if not isinstance(receipt["published_at"], str) or not receipt["published_at"]:
                raise ValueError("missing publication time")
            if receipt["raw_purged_at"] is not None and not isinstance(receipt["raw_purged_at"], str):
                raise ValueError("invalid purge time")
            if set(receipt["outputs"]) != {"markdown", "json"}:
                raise ValueError("missing output receipts")
            for kind, suffix in [("markdown", ".md"), ("json", ".json")]:
                output = receipt["outputs"][kind]
                expected_name = f"cardputer_{device_id}_{session_id}{suffix}"
                if not isinstance(output["path"], str) or not Path(output["path"]).is_absolute() or Path(output["path"]).name != expected_name:
                    raise ValueError("invalid output path")
                if not isinstance(output["sha256"], str) or not SHA_RE.fullmatch(output["sha256"]):
                    raise ValueError("invalid output hash")
                if type(output["bytes"]) is not int or output["bytes"] <= 0:
                    raise ValueError("invalid output length")
            return receipt
        except (OSError, ValueError, TypeError, KeyError) as exc:
            raise StoreError(409, "invalid publication receipt; manual reconciliation required") from exc

    def record_publication(self, device_id, session_id, outputs):
        """Persist proof only after both transcript artifacts have been verified."""
        directory = self.session_dir(device_id, session_id)
        with self.session_lock(device_id, session_id):
            self._raise_if_deleting(device_id, session_id)
            return self._record_publication_locked(device_id, session_id, outputs)

    def _record_publication_locked(self, device_id, session_id, outputs):
        directory = self.session_dir(device_id, session_id)
        manifest = read_json(directory / "manifest.json")
        for output in outputs.values():
            if fingerprint(output["path"]) != {key: output[key] for key in ["sha256", "bytes"]}:
                raise StoreError(409, "published transcript does not match receipt")
        existing = self.publication(device_id, session_id)
        if existing:
            if existing["outputs"] != outputs:
                raise StoreError(409, "publication conflicts with existing receipt")
            return existing
        receipt = {"version": 1, "device_id": device_id, "session_id": session_id,
                   "manifest_sha256": fingerprint(directory / "manifest.json")["sha256"],
                   "segments": manifest["segments"], "recovered": manifest["recovered"],
                   "published_at": now_iso(), "outputs": outputs, "raw_purged_at": None}
        atomic_json(directory / "publication.json", receipt)
        return receipt

    def purge_published_audio(self, device_id, session_id):
        """Delete only receipted WAVs; missing files are safe during crash recovery."""
        directory = self.session_dir(device_id, session_id)
        with self.session_lock(device_id, session_id):
            receipt = self.publication(device_id, session_id)
            if not receipt or read_json(self.job_path(device_id, session_id)).get("state") != "complete":
                raise StoreError(409, "durable publication and completion required before purge")
            if receipt["raw_purged_at"]:
                return
            for output in receipt["outputs"].values():
                try:
                    actual = fingerprint(output["path"])
                except OSError as exc:
                    raise StoreError(409, "published transcript unavailable; keeping audio") from exc
                if actual != {key: output[key] for key in ["sha256", "bytes"]}:
                    raise StoreError(409, "published transcript changed; keeping audio")
            paths = []
            for segment in receipt["segments"]:
                path = directory / f"seg_{int(segment['id']):03d}.wav"
                if path.exists() and fingerprint(path) != {key: segment[key] for key in ["sha256", "bytes"]}:
                    raise StoreError(409, "committed audio changed; keeping audio")
                paths.append(path)
            # Verify every remaining input before deleting any; never delete orphan files.
            for path in paths:
                path.unlink(missing_ok=True)
            fsync_dir(directory)
            receipt["raw_purged_at"] = now_iso()
            atomic_json(directory / "publication.json", receipt)

    def commit_segment(self, device_id, session_id, number, temporary, metadata=None, expected_sha256=None):
        temporary = Path(temporary)
        try:
            if type(number) is not int or not 1 <= number <= 999:
                raise StoreError(400, "invalid seg_id")
            directory = self.session_dir(device_id, session_id)
            with self.session_lock(device_id, session_id):
                self._raise_if_deleting(device_id, session_id)
            validate_wav(temporary)
            info = fingerprint(temporary)
            if expected_sha256 is not None and (not SHA_RE.fullmatch(expected_sha256) or expected_sha256 != info["sha256"]):
                raise StoreError(409, "sha256 mismatch")
            with self.session_lock(device_id, session_id):
                self._raise_if_deleting(device_id, session_id)
                destination = directory / f"seg_{number:03d}.wav"
                receipt = self.publication(device_id, session_id)
                if receipt:
                    expected = next((item for item in receipt["segments"] if item["id"] == f"{number:05d}"), None)
                    if expected is None or info != {key: expected[key] for key in ["sha256", "bytes"]}:
                        raise StoreError(409, "segment conflicts with published session")
                    return {"committed": True, "dedup": True}
                if destination.exists():
                    if fingerprint(destination) != info:
                        raise StoreError(409, "segment content conflicts with committed file")
                    return {"committed": True, "dedup": True}
                if (directory / "manifest.json").exists():
                    raise StoreError(409, "session already committed")
                durable_mkdir(directory)
                # The caller fsyncs the incoming stream before committing.
                with temporary.open("rb") as stream:
                    os.fsync(stream.fileno())
                os.replace(temporary, destination)
                fsync_dir(directory)
                fsync_dir(self.incoming)
                sidecar = dict(metadata or {})
                sidecar.update(device_id=device_id, session_id=session_id, seg_id=number,
                               received_at=now_iso(), size=info["bytes"], sha256=info["sha256"])
                atomic_json(destination.with_suffix(".json"), sidecar)
                # Only complete() can enqueue STT. Legacy pending_stt is untouched.
                return {"committed": True}
        finally:
            temporary.unlink(missing_ok=True)

    def segment_list(self, device_id, session_id):
        directory = self.session_dir(device_id, session_id)
        receipt = self.publication(device_id, session_id)
        if receipt:
            return receipt["segments"]
        result = []
        for path in sorted(directory.glob("seg_*.wav")):
            match = re.fullmatch(r"seg_([0-9]{3})\.wav", path.name)
            if match:
                result.append({"id": f"{int(match[1]):05d}", **fingerprint(path)})
        return result

    def normalize_manifest(self, payload):
        if not isinstance(payload, dict) or set(payload) != {"segments", "recovered"}:
            raise StoreError(400, "expected segments and recovered")
        if type(payload["recovered"]) is not bool:
            raise StoreError(400, "recovered must be boolean")
        segments = payload["segments"]
        if not isinstance(segments, list) or not 1 <= len(segments) <= 999:
            raise StoreError(400, "expected 1 to 999 segments")
        for index, segment in enumerate(segments, 1):
            if not isinstance(segment, dict) or set(segment) != {"id", "sha256", "bytes"}:
                raise StoreError(400, "invalid segment descriptor")
            if segment["id"] != f"{index:05d}":
                raise StoreError(400, "segment ids must be consecutive from 00001")
            if not isinstance(segment["sha256"], str) or not SHA_RE.fullmatch(segment["sha256"]):
                raise StoreError(400, "invalid segment sha256")
            if type(segment["bytes"]) is not int or not 44 < segment["bytes"] <= MAX_BODY_BYTES:
                raise StoreError(400, "invalid segment bytes")
        return {"segments": segments, "recovered": payload["recovered"]}

    def complete(self, device_id, session_id, payload):
        self.validate_ids(device_id, session_id)
        with self.session_lock(device_id, session_id):
            self._raise_if_deleting(device_id, session_id)
        normalized = self.normalize_manifest(payload)
        directory = self.session_dir(device_id, session_id)
        with self.session_lock(device_id, session_id):
            self._raise_if_deleting(device_id, session_id)
            target = directory / "manifest.json"
            receipt = self.publication(device_id, session_id)
            if target.exists():
                manifest = read_json(target)
                if any(manifest[key] != normalized[key] for key in normalized):
                    raise StoreError(409, "session manifest conflicts")
            else:
                manifest = dict(normalized, device_id=device_id, session_id=session_id, committed_at=now_iso())
            if not receipt and self.segment_list(device_id, session_id) != normalized["segments"]:
                raise StoreError(409, "session segments do not match manifest")
            if not target.exists():
                atomic_json(target, manifest)
            job_path = self.job_path(device_id, session_id)
            if not job_path.exists():
                state = "complete" if receipt else "queued"
                if job_path.with_suffix(".bad").exists():
                    state = "failed"
                job = dict(manifest, version=1, state=state, next_attempt_at=0)
                job["segments"] = [dict(segment, state=state, attempts=0) for segment in manifest["segments"]]
                atomic_json(job_path, job)
            return {"committed": True}

    def status(self, device_id, session_id):
        directory = self.session_dir(device_id, session_id)
        with self.session_lock(device_id, session_id):
            deletion = self.deletion_status(device_id, session_id)
            if deletion:
                return {"committed": False, "status": deletion, "recovered": False, "segments": []}
            manifest = read_json(directory / "manifest.json") if (directory / "manifest.json").exists() else None
            receipt = self.publication(device_id, session_id)
            job_path = self.job_path(device_id, session_id)
            job = read_json(job_path) if job_path.exists() else {}
            return {"committed": bool(manifest), "status": job.get("state", "complete" if receipt else "queued" if manifest else "uploading"),
                    "recovered": bool(manifest and manifest["recovered"]),
                    "segments": self.segment_list(device_id, session_id)}
