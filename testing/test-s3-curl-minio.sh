#!/usr/bin/env bash
#
# Start a temporary MinIO server and exercise the S3-curl IOR backend against it.
#
# Requirements:
#   - IOR built with --with-S3-curl (set IOR_BIN if not at src/ior)
#   - MinIO server binary (set MINIO_BIN=/path/to/minio or put minio in PATH)
#   - mpiexec, curl, python3
#
# Optional environment:
#   IOR_BIN       path to the IOR executable
#   MINIO_BIN     path to the MinIO server executable
#   MPIEXEC       MPI launcher (default: mpiexec)
#   MPI_RANKS     number of ranks for MPI tests (default: 2)
#   MINIO_ACCESS  access key (default: ioraccess)
#   MINIO_SECRET  secret key (default: iorsecret123)
#   KEEP_WORKDIR  set to 1 to keep logs and MinIO data directory

set -euo pipefail

ROOT=$(CDPATH= cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)

if [[ -z "${IOR_BIN:-}" ]]; then
  for candidate in "$ROOT/src/ior" "$ROOT/build/src/ior"; do
    if [[ -x "$candidate" ]]; then
      IOR_BIN="$candidate"
      break
    fi
  done
fi
if [[ -z "${IOR_BIN:-}" || ! -x "$IOR_BIN" ]]; then
  echo "ERROR: IOR executable not found. Set IOR_BIN=/path/to/ior" >&2
  exit 1
fi

if [[ -z "${MINIO_BIN:-}" ]]; then
  if command -v minio >/dev/null 2>&1; then
    MINIO_BIN=$(command -v minio)
  elif [[ -x "$ROOT/testing/minio" ]]; then
    MINIO_BIN="$ROOT/testing/minio"
  elif [[ -x "$ROOT/minio" ]]; then
    MINIO_BIN="$ROOT/minio"
  fi
fi
if [[ -z "${MINIO_BIN:-}" || ! -x "$MINIO_BIN" ]]; then
  echo "ERROR: MinIO server binary not found." >&2
  echo "Set MINIO_BIN=/path/to/minio or put minio in PATH." >&2
  echo "Note: MinIO official binary downloads at dl.min.io currently return HTTP 410." >&2
  exit 1
fi

if ! command -v python3 >/dev/null 2>&1; then
  echo "ERROR: python3 is required for bucket setup and port selection" >&2
  exit 1
fi

MPIEXEC=${MPIEXEC:-mpiexec}
read -r -a MPI_CMD <<< "$MPIEXEC"
if ! command -v "${MPI_CMD[0]}" >/dev/null 2>&1; then
  echo "ERROR: MPI launcher '${MPI_CMD[0]}' not found" >&2
  exit 1
fi

RANKS=${MPI_RANKS:-2}
ACCESS=${MINIO_ACCESS:-ioraccess}
SECRET=${MINIO_SECRET:-iorsecret123}
BUCKET=${MINIO_BUCKET:-ior-minio-test}

pick_port() {
  python3 - <<'PY'
import socket
s = socket.socket()
s.bind(("127.0.0.1", 0))
print(s.getsockname()[1])
s.close()
PY
}

PORT=$(pick_port)
CONSOLE_PORT=$(pick_port)
WORKDIR=$(mktemp -d "${TMPDIR:-/tmp}/ior-minio-test.XXXXXX")
DATA_DIR="$WORKDIR/data"
MINIO_PID=""

cleanup() {
  local rc=$?
  if [[ -n "$MINIO_PID" ]] && kill -0 "$MINIO_PID" 2>/dev/null; then
    kill "$MINIO_PID" 2>/dev/null || true
    wait "$MINIO_PID" 2>/dev/null || true
  fi
  if [[ $rc -ne 0 || "${KEEP_WORKDIR:-0}" == "1" ]]; then
    echo "Logs and data kept in: $WORKDIR" >&2
  else
    rm -rf "$WORKDIR"
  fi
}
trap cleanup EXIT

mkdir -p "$DATA_DIR"
export MINIO_ROOT_USER="$ACCESS"
export MINIO_ROOT_PASSWORD="$SECRET"
# Compatibility with older MinIO releases.
export MINIO_ACCESS_KEY="$ACCESS"
export MINIO_SECRET_KEY="$SECRET"

echo "Starting MinIO on 127.0.0.1:${PORT} (data: $DATA_DIR)"
"$MINIO_BIN" --quiet server "$DATA_DIR" \
  --address "127.0.0.1:${PORT}" \
  --console-address "127.0.0.1:${CONSOLE_PORT}" \
  >"$WORKDIR/minio.log" 2>&1 &
MINIO_PID=$!

ready=0
for _ in $(seq 1 120); do
  if curl -fsS "http://127.0.0.1:${PORT}/minio/health/ready" >/dev/null 2>&1; then
    ready=1
    break
  fi
  if ! kill -0 "$MINIO_PID" 2>/dev/null; then
    break
  fi
  sleep 0.25
done
if [[ $ready -ne 1 ]]; then
  echo "ERROR: MinIO did not become ready" >&2
  cat "$WORKDIR/minio.log" >&2 || true
  exit 1
fi
echo "MinIO is ready"

echo "Creating bucket '$BUCKET' with a signed S3 CreateBucket request"
python3 - "$PORT" "$ACCESS" "$SECRET" "$BUCKET" <<'PY'
import datetime
import hashlib
import hmac
import sys
import urllib.error
import urllib.request

port, access, secret, bucket = sys.argv[1:]
host = f"127.0.0.1:{port}"
region = "us-east-1"
service = "s3"
method = "PUT"
path = "/" + bucket
query = ""
now = datetime.datetime.now(datetime.timezone.utc)
amz_date = now.strftime("%Y%m%dT%H%M%SZ")
date_stamp = now.strftime("%Y%m%d")
payload_hash = hashlib.sha256(b"").hexdigest()

headers = [
    ("host", host),
    ("x-amz-content-sha256", payload_hash),
    ("x-amz-date", amz_date),
]
headers.sort()
canonical_headers = "".join(f"{name}:{value}\n" for name, value in headers)
signed_headers = ";".join(name for name, _ in headers)
canonical_request = (
    f"{method}\n{path}\n{query}\n"
    f"{canonical_headers}\n{signed_headers}\n{payload_hash}"
)
scope = f"{date_stamp}/{region}/{service}/aws4_request"
string_to_sign = (
    "AWS4-HMAC-SHA256\n"
    f"{amz_date}\n{scope}\n"
    f"{hashlib.sha256(canonical_request.encode()).hexdigest()}"
)

def sign(key, msg):
    return hmac.new(key, msg.encode(), hashlib.sha256).digest()

k_date = sign(("AWS4" + secret).encode(), date_stamp)
k_region = sign(k_date, region)
k_service = sign(k_region, service)
k_signing = sign(k_service, "aws4_request")
signature = hmac.new(k_signing, string_to_sign.encode(), hashlib.sha256).hexdigest()
authorization = (
    f"AWS4-HMAC-SHA256 Credential={access}/{scope}, "
    f"SignedHeaders={signed_headers}, Signature={signature}"
)

request = urllib.request.Request(f"http://{host}{path}", method=method, data=b"")
request.add_header("Host", host)
request.add_header("x-amz-content-sha256", payload_hash)
request.add_header("x-amz-date", amz_date)
request.add_header("Authorization", authorization)
try:
    with urllib.request.urlopen(request, timeout=30) as response:
        if response.status not in (200, 204):
            raise SystemExit(f"unexpected CreateBucket status: {response.status}")
except urllib.error.HTTPError as exc:
    if exc.code == 409:
        pass  # bucket already exists
    else:
        body = exc.read().decode(errors="replace")
        raise SystemExit(f"CreateBucket failed: HTTP {exc.code}: {body}")
PY

COMMON=(
  -a S3-curl
  "--S3-curl.host=http://127.0.0.1:${PORT}"
  --S3-curl.use-ssl=0
  --S3-curl.verify-ssl=0
  --S3-curl.path-style=1
  "--S3-curl.bucket=${BUCKET}"
  --S3-curl.region=us-east-1
  "--S3-curl.access-key=${ACCESS}"
  "--S3-curl.secret-key=${SECRET}"
  --S3-curl.timeout=120
)

run_ior() {
  local label="$1"
  local ranks="$2"
  local logfile
  shift 2
  logfile="$WORKDIR/$(printf '%s' "$label" | tr -cs '[:alnum:]._-' '-').log"
  echo "== Running: $label"
  if "${MPI_CMD[@]}" -n "$ranks" "$IOR_BIN" "$@" >"$logfile" 2>&1; then
    echo "PASS: $label"
  else
    echo "FAIL: $label" >&2
    tail -100 "$logfile" >&2 || true
    exit 1
  fi
}

run_ior "small file-per-process write/read/verify" "$RANKS" \
  "${COMMON[@]}" -F -w -r -W -R -k \
  -b 8k -t 4k -s 4 -G 123 -o smoke-small

run_ior "multipart upload write/read/verify" "$RANKS" \
  "${COMMON[@]}" -F -w -r -W -R -k \
  --S3-curl.part-size=5m \
  -b 8m -t 1m -s 1 -G 123 -o smoke-multipart

run_ior "random-offset write" 1 \
  "${COMMON[@]}" -F -w -k \
  -b 8k -t 4k -s 4 -G 123 -o smoke-random

run_ior "random-offset range read/verify" 1 \
  "${COMMON[@]}" -F -r -R -k \
  -b 8k -t 4k -s 4 -G 123 -z -z -z \
  --random-permutation=feistel --random-offset-seed=7 \
  -o smoke-random

run_ior "multiple repetitions write/read/verify" "$RANKS" \
  "${COMMON[@]}" -F -w -r -W -R -k -i 2 \
  -b 8k -t 4k -s 2 -G 123 -o smoke-repeat

run_ior "fsync-per-phase write/read/verify" "$RANKS" \
  "${COMMON[@]}" -F -w -r -W -R -k -e \
  -b 8k -t 4k -s 2 -G 123 -o smoke-fsync

run_ior "reordered-read write" "$RANKS" \
  "${COMMON[@]}" -F -w -k \
  -b 8k -t 4k -s 4 -G 123 -o smoke-reorder
run_ior "reordered-read verify" "$RANKS" \
  "${COMMON[@]}" -F -C -r -R -k \
  -b 8k -t 4k -s 4 -G 123 -o smoke-reorder

run_ior "multipart 3-part upload/read/verify" "$RANKS" \
  "${COMMON[@]}" -F -w -r -W -R -k \
  --S3-curl.part-size=5m \
  -b 12m -t 1m -s 1 -G 123 -o smoke-multipart3

echo "== Running: reject invalid part size"
set +e
"${MPI_CMD[@]}" -n 1 "$IOR_BIN" "${COMMON[@]}" --S3-curl.part-size=1m \
  -F -w -k -b 8k -t 4k -s 1 -G 123 -o smoke-badpart \
  >"$WORKDIR/bad-part-size.log" 2>&1
badpart_rc=$?
set -e
if [[ $badpart_rc -eq 0 ]] || ! grep -q "part size must be between" "$WORKDIR/bad-part-size.log"; then
  echo "FAIL: invalid part size was not rejected" >&2
  tail -100 "$WORKDIR/bad-part-size.log" >&2 || true
  exit 1
fi
echo "PASS: invalid part size rejected"

echo "== Running: missing credentials diagnosed"
set +e
env -u AWS_ACCESS_KEY_ID -u AWS_SECRET_ACCESS_KEY -u AWS_SESSION_TOKEN \
  "${MPI_CMD[@]}" -n 1 "$IOR_BIN" \
  -a S3-curl \
  "--S3-curl.host=http://127.0.0.1:${PORT}" \
  --S3-curl.use-ssl=0 --S3-curl.verify-ssl=0 \
  "--S3-curl.bucket=${BUCKET}" \
  -F -w -k -b 8k -t 4k -s 1 -G 123 -o smoke-nocreds \
  >"$WORKDIR/no-credentials.log" 2>&1
nocreds_rc=$?
set -e
if [[ $nocreds_rc -eq 0 ]] || ! grep -q "access key not specified" "$WORKDIR/no-credentials.log"; then
  echo "FAIL: missing credentials were not diagnosed" >&2
  tail -100 "$WORKDIR/no-credentials.log" >&2 || true
  exit 1
fi
echo "PASS: missing credentials diagnosed"

echo "== Running: environment-variable credential fallback"
if ! env \
  AWS_ACCESS_KEY_ID="$ACCESS" \
  AWS_SECRET_ACCESS_KEY="$SECRET" \
  AWS_REGION="us-east-1" \
  AWS_ENDPOINT_URL="http://127.0.0.1:${PORT}" \
  "${MPI_CMD[@]}" -n "$RANKS" "$IOR_BIN" \
  -a S3-curl \
  "--S3-curl.bucket=${BUCKET}" \
  --S3-curl.use-ssl=0 \
  --S3-curl.verify-ssl=0 \
  --S3-curl.timeout=120 \
  -F -w -r -W -R -k \
  -b 8k -t 4k -s 4 -G 123 -o smoke-env \
  >"$WORKDIR/env-credentials.log" 2>&1; then
  echo "FAIL: environment-variable credential fallback" >&2
  tail -100 "$WORKDIR/env-credentials.log" >&2 || true
  exit 1
fi
echo "PASS: environment-variable credential fallback"

echo "== Running: reject multi-rank shared-object writes"
set +e
"${MPI_CMD[@]}" -n "$RANKS" "$IOR_BIN" "${COMMON[@]}" \
  -w -k -b 8k -t 4k -s 1 -G 123 -o smoke-shared \
  >"$WORKDIR/shared-write.log" 2>&1
shared_rc=$?
set -e
if [[ $shared_rc -eq 0 ]] || ! grep -q "parallel multi-rank writes" "$WORKDIR/shared-write.log"; then
  echo "FAIL: multi-rank shared-object write was not rejected" >&2
  tail -100 "$WORKDIR/shared-write.log" >&2 || true
  exit 1
fi
echo "PASS: multi-rank shared-object write rejected"

echo "All S3-curl MinIO tests passed."
