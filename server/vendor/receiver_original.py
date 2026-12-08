"""
receiver.py — приёмник аудио-сегментов Cardputer-рекордера.

Однофайловый FastAPI-сервис (только fastapi+uvicorn в проде): принимает WAV-сегменты
по HTTPS PUT, атомарно сохраняет их на диск (tmp -> fsync -> rename) и кладёт
задание в очередь STT (pending_stt/). Ядро контракта: см. .omc/autopilot/spec.md.

Запуск (см. recorder-receiver.service):
    uvicorn receiver:app --host 0.0.0.0 --port 8443 \
        --ssl-keyfile /etc/recorder-receiver/key.pem \
        --ssl-certfile /etc/recorder-receiver/cert.pem
"""
import json
import os
import re
import secrets
import shutil
import uuid
from datetime import datetime, timezone
from pathlib import Path

from fastapi import FastAPI, HTTPException, Request

# ---------- конфигурация из окружения ----------

RECORDER_TOKEN = os.environ.get("RECORDER_TOKEN")
if not RECORDER_TOKEN:
    # Без токена сервис не должен подниматься вообще — иначе аплоад открыт всем.
    raise RuntimeError("RECORDER_TOKEN не задан в окружении — отказ старта")

DATA_DIR = Path(os.environ.get("RECORDER_DATA_DIR", "/var/lib/recorder"))
INCOMING_DIR = DATA_DIR / "incoming"
STORAGE_DIR = DATA_DIR / "storage"
PENDING_STT_DIR = DATA_DIR / "pending_stt"

for _d in (INCOMING_DIR, STORAGE_DIR, PENDING_STT_DIR):
    _d.mkdir(parents=True, exist_ok=True)

MAX_BODY_BYTES = 25 * 1024 * 1024  # лимит на тело сегмента
MIN_FREE_BYTES = 1 * 1024 * 1024 * 1024  # минимум свободного места перед приёмом

# device_id/session_id: только [A-Za-z0-9_-], точка запрещена намеренно (закрывает "..")
ID_RE = re.compile(r"^[A-Za-z0-9_-]{1,64}$")

app = FastAPI()


# ---------- вспомогательные функции ----------

def _check_auth(request: Request) -> None:
    """Проверка Bearer-токена constant-time сравнением. Сам токен нигде не логируется."""
    auth = request.headers.get("authorization", "")
    if not auth.startswith("Bearer "):
        raise HTTPException(status_code=401, detail="unauthorized")
    token = auth[len("Bearer "):]
    if not secrets.compare_digest(token, RECORDER_TOKEN):
        raise HTTPException(status_code=401, detail="unauthorized")


def _validate_id(value: str, field: str) -> str:
    if not ID_RE.match(value):
        raise HTTPException(status_code=400, detail=f"invalid {field}")
    return value


def _atomic_write_json(target: Path, data: dict) -> None:
    tmp = target.with_name(target.name + f".{uuid.uuid4().hex}.tmp")
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(data, f, ensure_ascii=False, indent=2)
        f.flush()
        os.fsync(f.fileno())
    os.rename(tmp, target)


async def _drain(request: Request) -> None:
    """Дочитывает и отбрасывает тело запроса (нужно для dedup/ошибок до записи на диск)."""
    async for _ in request.stream():
        pass


# ---------- эндпоинты ----------

@app.get("/healthz")
async def healthz():
    # без auth — поэтому без деталей об инфраструктуре
    return {"ok": True}


@app.put("/v1/segments/{device_id}/{session_id}/{seg_id}")
async def put_segment(device_id: str, session_id: str, seg_id: int, request: Request):
    _check_auth(request)

    device_id = _validate_id(device_id, "device_id")
    session_id = _validate_id(session_id, "session_id")
    if not (1 <= seg_id <= 999):
        raise HTTPException(status_code=400, detail="invalid seg_id")

    session_dir = STORAGE_DIR / device_id / session_id
    wav_path = session_dir / f"seg_{seg_id:03d}.wav"
    sidecar_path = session_dir / f"seg_{seg_id:03d}.json"

    # Идемпотентность: сегмент уже доставлен — не трогаем файл, просто дочитываем тело.
    if wav_path.exists():
        await _drain(request)
        return {"committed": True, "dedup": True}

    usage = shutil.disk_usage(DATA_DIR)
    if usage.free < MIN_FREE_BYTES:
        await _drain(request)
        raise HTTPException(status_code=507, detail="insufficient storage")

    session_dir.mkdir(parents=True, exist_ok=True)

    tmp_path = INCOMING_DIR / f"{uuid.uuid4().hex}.part"
    total = 0
    try:
        with open(tmp_path, "wb") as f:
            async for chunk in request.stream():
                total += len(chunk)
                if total > MAX_BODY_BYTES:
                    raise HTTPException(status_code=413, detail="payload too large")
                f.write(chunk)
            f.flush()
            os.fsync(f.fileno())
    except HTTPException:
        tmp_path.unlink(missing_ok=True)
        raise
    except Exception:
        tmp_path.unlink(missing_ok=True)
        raise HTTPException(status_code=400, detail="upload failed") from None

    dir_fd = os.open(tmp_path.parent, os.O_RDONLY)
    try:
        os.fsync(dir_fd)  # fsync директории incoming/ перед rename — гарантия на диске
    finally:
        os.close(dir_fd)
    os.rename(tmp_path, wav_path)

    sidecar = {
        "device_id": device_id,
        "session_id": session_id,
        "seg_id": seg_id,
        "start_epoch": request.headers.get("x-start-epoch"),
        "end_epoch": request.headers.get("x-end-epoch"),
        "ntp_synced": request.headers.get("x-ntp-synced"),
        "sample_rate": request.headers.get("x-sample-rate"),
        "seconds": request.headers.get("x-seconds"),
        "boot_id": request.headers.get("x-boot-id"),
        "fw_version": request.headers.get("x-fw-version"),
        "received_at": datetime.now(timezone.utc).isoformat(),
        "size": total,
    }
    _atomic_write_json(sidecar_path, sidecar)

    job = {
        "device_id": device_id,
        "session_id": session_id,
        "seg_id": seg_id,
        "wav_path": str(wav_path),
        "sidecar_path": str(sidecar_path),
    }
    # "@" не входит в ID-алфавит → имена job-файлов не коллидируют
    job_path = PENDING_STT_DIR / f"{device_id}@{session_id}@{seg_id}.json"
    _atomic_write_json(job_path, job)

    return {"committed": True}


@app.get("/v1/segments/{device_id}/{session_id}")
async def list_segments(device_id: str, session_id: str, request: Request):
    _check_auth(request)
    device_id = _validate_id(device_id, "device_id")
    session_id = _validate_id(session_id, "session_id")

    session_dir = STORAGE_DIR / device_id / session_id
    if not session_dir.is_dir():
        return {"segments": []}

    segments = [
        {"file": wav.name, "size": wav.stat().st_size}
        for wav in sorted(session_dir.glob("seg_*.wav"))
    ]
    return {"segments": segments}
