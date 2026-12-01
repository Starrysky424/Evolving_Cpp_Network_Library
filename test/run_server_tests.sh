
#!/usr/bin/env bash

set -Eeuo pipefail

if [[ $# -ne 3 ]]; then
    echo "Usage: $0 <server> <half-close-test> <idle-timeout-test>" >&2
    exit 2
fi

SERVER="$1"
HALF_CLOSE_TEST="$2"
IDLE_TIMEOUT_TEST="$3"

SERVER_PORT=8080
SERVER_LOG="$(mktemp)"

SERVER_PID=""

cleanup() {
    local exit_code=$?

    if [[ -n "${SERVER_PID}" ]]; then
        if kill -0 "${SERVER_PID}" 2>/dev/null; then
            kill -TERM "${SERVER_PID}" 2>/dev/null || true
        fi

        wait "${SERVER_PID}" 2>/dev/null || true
    fi

    if [[ ${exit_code} -ne 0 ]]; then
        echo "===== Server log =====" >&2
        cat "${SERVER_LOG}" >&2 || true
        echo "======================" >&2
    fi

    rm -f "${SERVER_LOG}"

    exit "${exit_code}"
}

trap cleanup EXIT

echo "[Integration] Starting server..."

"${SERVER}" --port "${SERVER_PORT}" --threads 1 \
    >"${SERVER_LOG}" 2>&1 &

SERVER_PID=$!

# 最多等待 5 秒，检查服务端是否启动成功
SERVER_READY=0

for _ in $(seq 1 50); do
    if ! kill -0 "${SERVER_PID}" 2>/dev/null; then
        echo "[Integration] Server exited unexpectedly" >&2
        exit 1
    fi

    if (echo >"/dev/tcp/127.0.0.1/${SERVER_PORT}") \
        >/dev/null 2>&1; then
        SERVER_READY=1
        break
    fi

    sleep 0.1
done

if [[ ${SERVER_READY} -ne 1 ]]; then
    echo "[Integration] Server startup timeout" >&2
    exit 1
fi

echo "[Integration] Server is ready."

echo "[Integration] Running half-close test..."
"${HALF_CLOSE_TEST}"

echo "[Integration] Half-close test passed."

echo "[Integration] Running idle-timeout test..."
"${IDLE_TIMEOUT_TEST}"

echo "[Integration] Idle-timeout test passed."

echo "[Integration] All server integration tests passed."
