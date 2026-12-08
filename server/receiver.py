"""Existing Cardputer PUT contract extended with explicit meeting completion."""
import os
import secrets

from fastapi import FastAPI, HTTPException, Request, Response

try:
    from .store import MAX_BODY_BYTES, SessionStore, StoreError
except ImportError:  # uvicorn receiver:app in the deployment directory
    from store import MAX_BODY_BYTES, SessionStore, StoreError


def create_app(data_dir=None, token=None, minimum_free_bytes=1024 * 1024 * 1024):
    token = token if token is not None else os.environ.get("RECORDER_TOKEN")
    if not token:
        raise RuntimeError("RECORDER_TOKEN is required")
    store = SessionStore(data_dir or os.environ.get("RECORDER_DATA_DIR", "/var/lib/recorder"), minimum_free_bytes)
    app = FastAPI()

    def authenticate(request):
        auth = request.headers.get("authorization", "")
        if not auth.startswith("Bearer ") or not secrets.compare_digest(auth[7:].encode(), token.encode()):
            raise HTTPException(401, "unauthorized")

    @app.exception_handler(StoreError)
    async def storage_error(request, exception):
        from fastapi.responses import JSONResponse
        return JSONResponse({"detail": exception.detail}, status_code=exception.status_code)

    @app.get("/healthz")
    async def healthz():
        return {"ok": True}

    @app.put("/v1/segments/{device_id}/{session_id}/{seg_id}")
    async def put_segment(device_id: str, session_id: str, seg_id: int, request: Request):
        authenticate(request)
        store.validate_ids(device_id, session_id)
        if not 1 <= seg_id <= 999:
            raise HTTPException(400, "invalid seg_id")
        store.ensure_active(device_id, session_id)
        length = request.headers.get("content-length")
        if length is not None:
            try:
                if not 44 < int(length) <= MAX_BODY_BYTES:
                    raise HTTPException(413, "invalid body size")
            except ValueError as exc:
                raise HTTPException(400, "invalid content length") from exc
        temporary = store.new_incoming()
        total = 0
        try:
            with temporary.open("xb") as stream:
                async for chunk in request.stream():
                    total += len(chunk)
                    if total > MAX_BODY_BYTES:
                        raise HTTPException(413, "payload too large")
                    stream.write(chunk)
                stream.flush()
                os.fsync(stream.fileno())
            if length is not None and total != int(length):
                raise HTTPException(400, "truncated body")
            metadata = {name.replace("-", "_"): request.headers.get("x-" + name) for name in
                        ["start-epoch", "end-epoch", "ntp-synced", "sample-rate", "seconds", "boot-id", "fw-version"]}
            return store.commit_segment(device_id, session_id, seg_id, temporary, metadata,
                                        request.headers.get("x-sha256"))
        finally:
            temporary.unlink(missing_ok=True)

    @app.get("/v1/segments/{device_id}/{session_id}")
    async def list_segments(device_id: str, session_id: str, request: Request):
        authenticate(request)
        segments = store.status(device_id, session_id)["segments"]
        return {"segments": [{"file": f"seg_{int(item['id']):03d}.wav", "size": item["bytes"]} for item in segments]}

    @app.post("/v1/sessions/{device_id}/{session_id}/complete")
    async def complete_session(device_id: str, session_id: str, request: Request):
        authenticate(request)
        store.ensure_active(device_id, session_id)
        data = bytearray()
        async for chunk in request.stream():
            data.extend(chunk)
            if len(data) > 160000:
                raise HTTPException(413, "manifest too large")
        import json
        try:
            payload = json.loads(data)
        except (ValueError, UnicodeError) as exc:
            raise HTTPException(400, "invalid manifest JSON") from exc
        return store.complete(device_id, session_id, payload)

    @app.get("/v1/sessions/{device_id}/{session_id}")
    async def session_status(device_id: str, session_id: str, request: Request):
        authenticate(request)
        return store.status(device_id, session_id)

    @app.delete("/v1/sessions/{device_id}/{session_id}")
    async def delete_session(device_id: str, session_id: str, request: Request, response: Response):
        authenticate(request)
        result = store.request_delete(device_id, session_id)
        response.status_code = 200 if result["deleted"] else 202
        return result

    @app.get("/v1/devices/{device_id}/sessions-index")
    async def sessions_index(device_id: str, request: Request, after: str = ""):
        authenticate(request)
        page = store.sessions_index(device_id, after)
        lines = [f"CARDPUTER1\t{page['next']}"]
        lines.extend(f"{item['session_id']}\t{item['committed_epoch']}\t{item['pcm_bytes']}\t{item['status']}"
                     for item in page["sessions"])
        return Response(content="\n".join(lines) + "\n", media_type="text/plain")

    return app


# Fail closed at startup, as the original service did.
app = create_app()
