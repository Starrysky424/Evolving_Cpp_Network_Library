#!/usr/bin/env bash

# ============================================================
# Evolving C++ Network Library - Unified Benchmark & Stress Test
#
# Test suites:
#   1. TCP fixed-load baseline (tcp_benchmark)
#   2. TCP connection staircase (tcp_benchmark; one client thread/connection)
#   3. HTTP concurrency staircase (wrk)
#   4. HTTP sustained stability test (wrk)
#   5. Environment snapshot and vmstat sampling during wrk tests
#
# The server must already be running. This script does not build or start it.
# ============================================================

set -Eeuo pipefail
export LC_ALL=C

# -------------------------- Paths ---------------------------

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-${ROOT_DIR}/build-release}"
BENCHMARK_BIN="${BENCHMARK_BIN:-${BUILD_DIR}/benchmark/tcp_benchmark}"
RESULT_DIR="${RESULT_DIR:-${ROOT_DIR}/results}"

# ---------------------- Server settings ---------------------

SERVER_HOST="${SERVER_HOST:-127.0.0.1}"
SERVER_PORT="${SERVER_PORT:-8080}"
HTTP_URL="${HTTP_URL:-http://${SERVER_HOST}:${SERVER_PORT}/}"
SERVER_THREADS="${SERVER_THREADS:-unknown}" # Metadata only; not auto-detected.

# ---------------------- TCP benchmark -----------------------

RUN_TCP_BASELINE="${RUN_TCP_BASELINE:-1}"
RUN_TCP_STAIRCASE="${RUN_TCP_STAIRCASE:-1}"

TCP_BASELINE_CONNECTIONS="${TCP_BASELINE_CONNECTIONS:-100}"
TCP_BASELINE_REQUESTS="${TCP_BASELINE_REQUESTS:-1000}"
TCP_PAYLOAD_SIZE="${TCP_PAYLOAD_SIZE:-1024}"
TCP_BASELINE_REPEATS="${TCP_BASELINE_REPEATS:-5}"

# tcp_benchmark creates one OS thread per client connection. Keep this modest.
TCP_STAIRCASE_CONNECTIONS="${TCP_STAIRCASE_CONNECTIONS:-10 50 100 200}"
TCP_STAIRCASE_REQUESTS="${TCP_STAIRCASE_REQUESTS:-1000}"
TCP_STAIRCASE_REPEATS="${TCP_STAIRCASE_REPEATS:-2}"

# ----------------------- wrk settings -----------------------

RUN_WRK_STAIRCASE="${RUN_WRK_STAIRCASE:-1}"
RUN_WRK_STABILITY="${RUN_WRK_STABILITY:-1}"

WRK_THREADS="${WRK_THREADS:-4}"
WRK_STEP_DURATION="${WRK_STEP_DURATION:-30s}"
WRK_STAIRCASE_CONNECTIONS="${WRK_STAIRCASE_CONNECTIONS:-100 200 400 600 1000 2000 5000 10000 20000 30000}"

STABILITY_CONNECTIONS="${STABILITY_CONNECTIONS:-400}"
STABILITY_DURATION="${STABILITY_DURATION:-300s}"

# Stop after the first wrk staircase tier with a non-zero exit or reported errors.
STOP_ON_WRK_FAILURE="${STOP_ON_WRK_FAILURE:-1}"

# -------------------------- Reporting -----------------------

mkdir -p "${RESULT_DIR}"
TIMESTAMP="$(date '+%Y%m%d_%H%M%S')"
REPORT_FILE="${RESULT_DIR}/benchmark_${TIMESTAMP}.txt"
exec > >(tee -a "${REPORT_FILE}") 2>&1

BASELINE_FAILURES=0
STABILITY_FAILURES=0
TCP_STAIRCASE_FAILED_TIERS=0
WRK_STAIRCASE_FAILED_TIERS=0
WRK_TESTS_SKIPPED=0

TEMP_FILES=()
MONITOR_PIDS=()

cleanup() {
    local pid file

    for pid in "${MONITOR_PIDS[@]:-}"; do
        if [[ -n "${pid}" ]]; then
            kill "${pid}" >/dev/null 2>&1 || true
            wait "${pid}" 2>/dev/null || true
        fi
    done

    for file in "${TEMP_FILES[@]:-}"; do
        [[ -n "${file}" ]] && rm -f "${file}"
    done
}

trap cleanup EXIT

# -------------------------- Helpers -------------------------

log_section() {
    echo
    echo "============================================================"
    echo "$1"
    echo "============================================================"
}

validate_positive_integer() {
    if [[ $# -ne 2 ]]; then
        echo "ERROR: validate_positive_integer expects 2 arguments (name, value); got $#" >&2
        return 2
    fi

    local name="$1"
    local value="$2"

    if [[ ! "${value}" =~ ^[1-9][0-9]*$ ]]; then
        echo "ERROR: ${name} must be a positive integer; got '${value}'"
        exit 1
    fi
}

validate_non_negative_integer() {
    if [[ $# -ne 2 ]]; then
        echo "ERROR: validate_non_negative_integer expects 2 arguments (name, value); got $#" >&2
        return 2
    fi

    local name="$1"
    local value="$2"

    if [[ ! "${value}" =~ ^[0-9]+$ ]]; then
        echo "ERROR: ${name} must be a non-negative integer; got '${value}'"
        exit 1
    fi
}

validate_duration() {
    if [[ $# -ne 2 ]]; then
        echo "ERROR: validate_duration expects 2 arguments (name, value); got $#" >&2
        return 2
    fi

    local name="$1"
    local value="$2"

    if [[ ! "${value}" =~ ^[1-9][0-9]*[smh]$ ]]; then
        echo "ERROR: ${name} must look like 30s, 5m, or 1h; got '${value}'"
        exit 1
    fi
}

is_enabled() {
    [[ "${1:-}" == "1" || "${1:-}" == "true" || "${1:-}" == "yes" ]]
}

is_numeric() {
    local value="${1:-}"

    [[ "${value}" =~ ^[0-9]+([.][0-9]+)?([eE][-+]?[0-9]+)?$ ||
       "${value}" =~ ^[.][0-9]+([eE][-+]?[0-9]+)?$ ]]
}

# Extract the first numeric value after a metric's colon.
# This strips units such as "ms".
# Examples:
#   P50 : 0.311 ms
#   QPS: 154321.5
#   Errors: 0
extract_metric() {
    if [[ $# -ne 2 ]]; then
        echo "ERROR: extract_metric expects 2 arguments (key, file); got $#" >&2
        return 2
    fi

    local key="$1"
    local file="$2"

    awk -F: -v key="${key}" '
        {
            lhs = $1
            gsub(/^[[:space:]]+|[[:space:]]+$/, "", lhs)

            if (lhs != key) {
                next
            }

            rhs = $2

            if (match(rhs, /[0-9]+([.][0-9]+)?([eE][-+]?[0-9]+)?|[.][0-9]+([eE][-+]?[0-9]+)?/)) {
                print substr(rhs, RSTART, RLENGTH)
                exit
            }
        }
    ' "${file}"
}

print_statistics() {
    local name="$1"
    shift

    local values=("$@")

    if [[ ${#values[@]} -eq 0 ]]; then
        echo "${name}: N/A (no valid samples)"
        return
    fi

    printf '%s\n' "${values[@]}" | awk '
        {
            value = $1 + 0
            sum += value
            sum_square += value * value

            if (NR == 1 || value < min) {
                min = value
            }

            if (NR == 1 || value > max) {
                max = value
            }
        }

        END {
            if (NR == 0) {
                exit
            }

            mean = sum / NR
            variance = sum_square / NR - mean * mean

            if (variance < 0) {
                variance = 0
            }

            printf "mean=%.3f, stddev=%.3f, min=%.3f, max=%.3f\n", \
                   mean, sqrt(variance), min, max
        }
    ' | sed "s/^/${name}: /"
}

new_temp_file() {
    # Do not use command substitution here.
    # Command substitution runs in a subshell, so TEMP_FILES updates would be lost.
    REPLY="$(mktemp)"
    TEMP_FILES+=("${REPLY}")
}

remove_temp_file() {
    local target="$1"
    local item

    rm -f "${target}"

    local -a remaining=()

    for item in "${TEMP_FILES[@]:-}"; do
        [[ "${item}" == "${target}" || -z "${item}" ]] || remaining+=("${item}")
    done

    TEMP_FILES=("${remaining[@]}")
}

print_system_environment() {
    log_section "System Environment"

    echo "Timestamp: $(date -Is)"

    echo "Kernel:"
    uname -a

    echo
    echo "CPU:"

    if command -v lscpu >/dev/null 2>&1; then
        lscpu | grep -E 'Architecture|CPU\(s\)|Model name|Thread|Core|Socket' || true
    else
        echo "lscpu unavailable"
    fi

    echo
    echo "Memory:"

    if command -v free >/dev/null 2>&1; then
        free -h
    else
        echo "free unavailable"
    fi

    echo
    echo "File descriptor limit:"
    ulimit -n

    echo
    echo "TCP settings:"

    if command -v sysctl >/dev/null 2>&1; then
        sysctl net.core.somaxconn 2>/dev/null || true
        sysctl net.ipv4.ip_local_port_range 2>/dev/null || true
        sysctl net.ipv4.tcp_fin_timeout 2>/dev/null || true
    else
        echo "sysctl unavailable"
    fi

    echo
    echo "Tool versions:"

    bash --version | head -n 1

    if command -v wrk >/dev/null 2>&1; then
        wrk --version 2>&1 | head -n 1 || true
    else
        echo "wrk: not installed"
    fi

    command -v cmake >/dev/null 2>&1 && cmake --version | head -n 1 || true
    command -v g++ >/dev/null 2>&1 && g++ --version | head -n 1 || true
}

check_server() {
    log_section "Server Readiness"

    if ! (echo > "/dev/tcp/${SERVER_HOST}/${SERVER_PORT}") >/dev/null 2>&1; then
        echo "ERROR: Server is not accepting TCP connections at ${SERVER_HOST}:${SERVER_PORT}"
        echo "Start it first, for example:"
        echo "  ${BUILD_DIR}/main --port ${SERVER_PORT} --threads 4"
        exit 1
    fi

    echo "TCP endpoint is reachable: ${SERVER_HOST}:${SERVER_PORT}"

    if command -v curl >/dev/null 2>&1; then
        local http_code

        http_code="$(curl --max-time 3 -sS -o /dev/null -w '%{http_code}' "${HTTP_URL}" || true)"

        if [[ -n "${http_code}" && "${http_code}" != "000" ]]; then
            echo "HTTP endpoint responded: ${HTTP_URL} (status ${http_code})"
        else
            echo "WARNING: HTTP probe did not receive a valid HTTP response."
            echo "The TCP tests may still run, but wrk HTTP tests may fail."
        fi
    else
        echo "curl unavailable; skipping HTTP readiness probe."
    fi
}

run_tcp_case() {
    local label="$1"
    local connections="$2"
    local requests="$3"
    local payload="$4"
    local repeats="$5"

    local sample_file

    new_temp_file
    sample_file="${REPLY}"

    log_section "TCP: ${label}"

    echo "Connections: ${connections}"
    echo "Requests/connection: ${requests}"
    echo "Payload: ${payload} bytes"
    echo "Samples: ${repeats}"

    local valid_samples=0
    local invalid_samples=0
    local total_errors=0

    local sample
    local status
    local errors
    local qps
    local p50
    local p95
    local p99

    local -a qps_values=()
    local -a p50_values=()
    local -a p95_values=()
    local -a p99_values=()

    for ((sample = 1; sample <= repeats; sample++)); do
        echo
        echo "---------------- TCP sample ${sample}/${repeats} ----------------"

        status=0

        "${BENCHMARK_BIN}" \
            "${connections}" \
            "${requests}" \
            "${payload}" \
            >"${sample_file}" 2>&1 || status=$?

        cat "${sample_file}"

        errors="$(extract_metric Errors "${sample_file}")"
        qps="$(extract_metric QPS "${sample_file}")"
        p50="$(extract_metric P50 "${sample_file}")"
        p95="$(extract_metric P95 "${sample_file}")"
        p99="$(extract_metric P99 "${sample_file}")"

        if is_numeric "${errors}"; then
            total_errors=$((total_errors + errors))
        fi

        if [[ "${status}" -eq 0 ]] &&
           grep -Eq 'Benchmark status[[:space:]]*:[[:space:]]*VALID([[:space:]]|$)' "${sample_file}" &&
           is_numeric "${errors}" &&
           [[ "${errors}" == "0" ]] &&
           is_numeric "${qps}" &&
           is_numeric "${p50}" &&
           is_numeric "${p95}" &&
           is_numeric "${p99}"; then

            valid_samples=$((valid_samples + 1))

            qps_values+=("${qps}")
            p50_values+=("${p50}")
            p95_values+=("${p95}")
            p99_values+=("${p99}")

            echo "TCP sample result: VALID"
        else
            invalid_samples=$((invalid_samples + 1))

            echo "TCP sample result: INVALID (exit=${status}; errors='${errors}'; QPS='${qps}'; P50='${p50}'; P95='${p95}'; P99='${p99}')"
        fi
    done

    remove_temp_file "${sample_file}"

    echo
    echo "TCP case summary:"
    echo "Valid samples: ${valid_samples}/${repeats}"
    echo "Invalid samples: ${invalid_samples}"
    echo "Reported errors (sum across samples): ${total_errors}"

    print_statistics "QPS" "${qps_values[@]}"
    print_statistics "P50_ms" "${p50_values[@]}"
    print_statistics "P95_ms" "${p95_values[@]}"
    print_statistics "P99_ms" "${p99_values[@]}"

    if [[ "${invalid_samples}" -ne 0 ]]; then
        echo "TCP case result: FAILED"
        return 1
    fi

    echo "TCP case result: PASSED"
    return 0
}

run_wrk_case() {
    local label="$1"
    local connections="$2"
    local duration="$3"

    local wrk_output
    local vmstat_output
    local monitor_pid=""
    local status=0

    new_temp_file
    wrk_output="${REPLY}"

    new_temp_file
    vmstat_output="${REPLY}"

    log_section "HTTP/wrk: ${label}"

    echo "URL: ${HTTP_URL}"
    echo "wrk threads: ${WRK_THREADS}"
    echo "Connections: ${connections}"
    echo "Duration: ${duration}"

    if command -v vmstat >/dev/null 2>&1; then
        vmstat 1 >"${vmstat_output}" 2>&1 &
        monitor_pid="$!"
        MONITOR_PIDS+=("${monitor_pid}")
    else
        echo "vmstat unavailable; skipping interval resource sampling."
    fi

    wrk \
        -t"${WRK_THREADS}" \
        -c"${connections}" \
        -d"${duration}" \
        --latency \
        "${HTTP_URL}" \
        >"${wrk_output}" 2>&1 || status=$?

    if [[ -n "${monitor_pid}" ]]; then
        kill "${monitor_pid}" >/dev/null 2>&1 || true
        wait "${monitor_pid}" 2>/dev/null || true

        local -a remaining_pids=()
        local pid

        for pid in "${MONITOR_PIDS[@]:-}"; do
            [[ "${pid}" == "${monitor_pid}" || -z "${pid}" ]] || remaining_pids+=("${pid}")
        done

        MONITOR_PIDS=("${remaining_pids[@]}")
    fi

    cat "${wrk_output}"

    if [[ -s "${vmstat_output}" ]]; then
        echo
        echo "Resource samples (vmstat 1; system-wide, not process-specific):"
        cat "${vmstat_output}"
    fi

    local socket_error_line
    local has_socket_errors=0
    local has_http_errors=0

    socket_error_line="$(grep -E 'Socket errors:' "${wrk_output}" || true)"

    if [[ -n "${socket_error_line}" ]] &&
       echo "${socket_error_line}" | grep -Eq '(connect|read|write|timeout)[[:space:]]+[1-9][0-9]*'; then
        has_socket_errors=1
    fi

    if grep -Eq 'Non-2xx or 3xx responses:[[:space:]]*[1-9][0-9]*' "${wrk_output}"; then
        has_http_errors=1
    fi

    remove_temp_file "${wrk_output}"
    remove_temp_file "${vmstat_output}"

    if [[ "${status}" -ne 0 ||
          "${has_socket_errors}" -eq 1 ||
          "${has_http_errors}" -eq 1 ]]; then

        echo "HTTP/wrk case result: FAILED (exit=${status}, socket_errors=${has_socket_errors}, http_errors=${has_http_errors})"
        return 1
    fi

    echo "HTTP/wrk case result: PASSED (no reported socket/HTTP errors)"
    return 0
}

# -------------------------- Validate ------------------------

validate_positive_integer SERVER_PORT "${SERVER_PORT}"
validate_positive_integer WRK_THREADS "${WRK_THREADS}"

validate_positive_integer TCP_BASELINE_CONNECTIONS "${TCP_BASELINE_CONNECTIONS}"
validate_positive_integer TCP_BASELINE_REQUESTS "${TCP_BASELINE_REQUESTS}"
validate_non_negative_integer TCP_PAYLOAD_SIZE "${TCP_PAYLOAD_SIZE}"
validate_positive_integer TCP_BASELINE_REPEATS "${TCP_BASELINE_REPEATS}"

validate_positive_integer TCP_STAIRCASE_REQUESTS "${TCP_STAIRCASE_REQUESTS}"
validate_positive_integer TCP_STAIRCASE_REPEATS "${TCP_STAIRCASE_REPEATS}"

validate_positive_integer STABILITY_CONNECTIONS "${STABILITY_CONNECTIONS}"

validate_duration WRK_STEP_DURATION "${WRK_STEP_DURATION}"
validate_duration STABILITY_DURATION "${STABILITY_DURATION}"

if [[ ! -x "${BENCHMARK_BIN}" ]] && {
    is_enabled "${RUN_TCP_BASELINE}" || is_enabled "${RUN_TCP_STAIRCASE}"
}; then
    echo "ERROR: tcp_benchmark executable not found or not executable:"
    echo "  ${BENCHMARK_BIN}"
    echo "Build it with:"
    echo "  cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release"
    echo "  cmake --build build-release -j\"\$(nproc)\""
    exit 1
fi

if {
    is_enabled "${RUN_WRK_STAIRCASE}" || is_enabled "${RUN_WRK_STABILITY}"
} && ! command -v wrk >/dev/null 2>&1; then
    echo "WARNING: wrk is not installed. HTTP staircase and stability tests will be skipped."

    RUN_WRK_STAIRCASE=0
    RUN_WRK_STABILITY=0
    WRK_TESTS_SKIPPED=1
fi

if ! is_enabled "${RUN_TCP_BASELINE}" &&
   ! is_enabled "${RUN_TCP_STAIRCASE}" &&
   ! is_enabled "${RUN_WRK_STAIRCASE}" &&
   ! is_enabled "${RUN_WRK_STABILITY}"; then

    echo "ERROR: all benchmark suites are disabled."
    exit 1
fi

# --------------------------- Header -------------------------

log_section "Evolving C++ Network Library - Full Benchmark"

echo "Start time: $(date -Is)"
echo "Report file: ${REPORT_FILE}"
echo "Repository: ${ROOT_DIR}"
echo "Build directory: ${BUILD_DIR}"
echo "TCP benchmark binary: ${BENCHMARK_BIN}"
echo "Server: ${SERVER_HOST}:${SERVER_PORT}"
echo "HTTP URL: ${HTTP_URL}"
echo "Server threads (metadata only): ${SERVER_THREADS}"

print_system_environment
check_server

# ---------------------- 1. TCP baseline ---------------------

if is_enabled "${RUN_TCP_BASELINE}"; then
    if ! run_tcp_case \
        "Fixed-load baseline" \
        "${TCP_BASELINE_CONNECTIONS}" \
        "${TCP_BASELINE_REQUESTS}" \
        "${TCP_PAYLOAD_SIZE}" \
        "${TCP_BASELINE_REPEATS}"; then

        BASELINE_FAILURES=$((BASELINE_FAILURES + 1))
    fi
else
    echo "Skipping TCP baseline."
fi

# ------------------ 2. TCP connection steps -----------------

if is_enabled "${RUN_TCP_STAIRCASE}"; then
    log_section "TCP Connection Staircase"

    echo "WARNING: tcp_benchmark creates one client thread per connection."
    echo "Configured connection tiers: ${TCP_STAIRCASE_CONNECTIONS}"

    for connections in ${TCP_STAIRCASE_CONNECTIONS}; do
        validate_positive_integer TCP_STAIRCASE_CONNECTIONS_ITEM "${connections}"

        if ! run_tcp_case \
            "TCP connections=${connections}" \
            "${connections}" \
            "${TCP_STAIRCASE_REQUESTS}" \
            "${TCP_PAYLOAD_SIZE}" \
            "${TCP_STAIRCASE_REPEATS}"; then

            TCP_STAIRCASE_FAILED_TIERS=$((TCP_STAIRCASE_FAILED_TIERS + 1))
            echo "WARNING: TCP tier ${connections} had invalid samples; continuing."
        fi
    done
else
    echo "Skipping TCP connection staircase."
fi

# ------------------ 3. HTTP wrk staircase -------------------

if is_enabled "${RUN_WRK_STAIRCASE}"; then
    log_section "HTTP Concurrency Staircase"

    echo "wrk threads: ${WRK_THREADS}"
    echo "Per-tier duration: ${WRK_STEP_DURATION}"
    echo "Connection tiers: ${WRK_STAIRCASE_CONNECTIONS}"

    for connections in ${WRK_STAIRCASE_CONNECTIONS}; do
        validate_positive_integer WRK_STAIRCASE_CONNECTIONS_ITEM "${connections}"

        if ! run_wrk_case \
            "HTTP connections=${connections}" \
            "${connections}" \
            "${WRK_STEP_DURATION}"; then

            WRK_STAIRCASE_FAILED_TIERS=$((WRK_STAIRCASE_FAILED_TIERS + 1))
            echo "WARNING: HTTP staircase tier ${connections} failed."

            if is_enabled "${STOP_ON_WRK_FAILURE}"; then
                echo "Stopping further HTTP staircase tiers because STOP_ON_WRK_FAILURE=1."
                break
            fi
        fi
    done
else
    echo "Skipping HTTP concurrency staircase."
fi

# ------------------ 4. Sustained stability ------------------

if is_enabled "${RUN_WRK_STABILITY}"; then
    if ! run_wrk_case \
        "Sustained stability" \
        "${STABILITY_CONNECTIONS}" \
        "${STABILITY_DURATION}"; then

        STABILITY_FAILURES=$((STABILITY_FAILURES + 1))
        echo "WARNING: sustained stability test reported errors."
    fi
else
    echo "Skipping HTTP sustained stability test."
fi

# -------------------------- Footer --------------------------

log_section "Final Environment Snapshot"

echo "End time: $(date -Is)"
echo "Report file: ${REPORT_FILE}"

if command -v free >/dev/null 2>&1; then
    echo
    free -h
fi

if command -v ss >/dev/null 2>&1; then
    echo
    echo "Listening server socket:"
    ss -ltnp 2>/dev/null | grep -E ":${SERVER_PORT}[[:space:]]" || true
fi

echo
echo "Baseline failures: ${BASELINE_FAILURES}"
echo "TCP staircase failed tiers: ${TCP_STAIRCASE_FAILED_TIERS}"
echo "HTTP staircase failed tiers: ${WRK_STAIRCASE_FAILED_TIERS}"
echo "Stability failures: ${STABILITY_FAILURES}"
echo "HTTP tests skipped because wrk was unavailable: ${WRK_TESTS_SKIPPED}"

if [[ "${BASELINE_FAILURES}" -ne 0 ||
      "${STABILITY_FAILURES}" -ne 0 ]]; then

    echo "Overall result: ATTENTION REQUIRED"
    FINAL_STATUS=1

elif [[ "${TCP_STAIRCASE_FAILED_TIERS}" -ne 0 ||
        "${WRK_STAIRCASE_FAILED_TIERS}" -ne 0 ]]; then

    echo "Overall result: COMPLETED_WITH_STRESS_LIMIT"
    echo "One or more staircase tiers failed; inspect the tier output to identify the observed stress limit."
    FINAL_STATUS=0

else
    echo "Overall result: COMPLETED"
    FINAL_STATUS=0
fi

echo "TCP samples are valid only when the process exits successfully, benchmark status is VALID, errors are zero, and all required metrics parse as numbers."
echo "wrk resource samples are system-wide vmstat observations, not process-specific measurements."
echo "============================================================"

exit "${FINAL_STATUS}"