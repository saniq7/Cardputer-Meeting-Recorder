"""Nexara async API using the existing Hermes root credentials and httpx."""
import os
import re
import sys
from pathlib import Path


class RetryableProviderError(Exception):
    """A request was definitely rejected, or a read-only poll failed."""


class AmbiguousSubmission(Exception):
    """A paid operation may exist; never automatically submit it again."""


class PermanentProviderError(Exception):
    """Configuration, input, or provider error needs attention."""


class NexaraClient:
    def __init__(self, key, base_url="https://api.nexara.ru/v1", model="whisper-1", http=None):
        if base_url.rstrip("/") != "https://api.nexara.ru/v1":
            raise PermanentProviderError("expected Nexara API base URL")
        if model not in ("whisper-1", "nexara-ru"):
            raise PermanentProviderError("expected Nexara model whisper-1 or nexara-ru")
        if not key:
            raise PermanentProviderError("Nexara credentials are unavailable")
        import httpx
        self.httpx = httpx
        self.http = http or httpx.Client(timeout=90, follow_redirects=False)
        self.base = base_url.rstrip("/") + "/audio/transcriptions/async"
        self.headers = {"Authorization": "Bearer " + key}
        self.model = model

    @classmethod
    def from_hermes(cls):
        # Root configuration is deliberate: profiles/default currently uses local STT.
        os.environ["HERMES_HOME"] = "/root/.hermes"
        os.environ.pop("HERMES_PROFILE", None)
        sys.path.insert(0, "/usr/local/lib/hermes-agent")
        from tools.transcription_tools import _load_stt_config, _resolve_openai_audio_client_config
        config = _load_stt_config()
        openai = config.get("openai") or {}
        if config.get("provider") != "openai" or not config.get("enabled", True):
            raise PermanentProviderError("Hermes root STT must be enabled and use openai/Nexara")
        key, base_url = _resolve_openai_audio_client_config()
        return cls(key, base_url, openai.get("model", "whisper-1"))

    def submit(self, path):
        path = Path(path)
        if not 44 < path.stat().st_size <= 25 * 1024 * 1024:
            raise PermanentProviderError("segment exceeds recorder upload limit")
        try:
            with path.open("rb") as audio:
                response = self.http.post(self.base, headers=self.headers,
                                          files={"file": (path.name, audio, "audio/wav")},
                                          data={"model": self.model, "response_format": "json"})
        except (self.httpx.ConnectError, self.httpx.ConnectTimeout) as exc:
            raise RetryableProviderError("Nexara connection not established") from exc
        except self.httpx.HTTPError as exc:
            raise AmbiguousSubmission("Nexara submit response unknown") from exc
        if response.status_code == 429:
            raise RetryableProviderError("Nexara rate limit rejected request")
        if response.status_code >= 500 or response.status_code == 408:
            raise AmbiguousSubmission("Nexara submit may have been accepted")
        if not 200 <= response.status_code < 300:
            raise PermanentProviderError(f"Nexara rejected submit: HTTP {response.status_code}")
        try:
            job_id = response.json()["job_id"]
            if not isinstance(job_id, str) or not re.fullmatch(r"[A-Za-z0-9_-]{1,128}", job_id):
                raise ValueError("invalid job id")
            return job_id
        except (KeyError, ValueError, TypeError) as exc:
            raise AmbiguousSubmission("Nexara accepted submit without usable job_id") from exc

    def poll(self, job_id):
        try:
            response = self.http.get(self.base + "/" + job_id, headers=self.headers)
        except self.httpx.HTTPError as exc:
            raise RetryableProviderError("Nexara poll unavailable") from exc
        if response.status_code == 404:
            # Provider retains completed results for 12 hours; a missing id is not permission to rebill.
            raise AmbiguousSubmission("Nexara job missing or result expired")
        if response.status_code >= 500 or response.status_code in [408, 429]:
            raise RetryableProviderError("Nexara poll temporarily unavailable")
        if not 200 <= response.status_code < 300:
            raise PermanentProviderError(f"Nexara rejected poll: HTTP {response.status_code}")
        try:
            data = response.json()
            if not isinstance(data, dict) or data.get("status") not in ["in_progress", "complete", "error"]:
                raise ValueError("invalid status")
            if data["status"] == "complete" and not isinstance((data.get("result") or {}).get("text"), str):
                raise ValueError("missing transcript")
            return data
        except (ValueError, TypeError, AttributeError) as exc:
            raise RetryableProviderError("Nexara poll returned invalid data") from exc
