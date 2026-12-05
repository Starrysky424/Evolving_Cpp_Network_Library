
#!/usr/bin/env bash

set -Eeuo pipefail
export LC_ALL=C

# ============================================================
# Evolving C++ Network Library - Unified Benchmark
#
# Test suites:
#   1. TCP fixed-load baseline
#   2. TCP connection staircase
#   3. HTTP warmup
#   4. HTTP baseline
#   5. HTTP connection staircase
#   6. HTTP sustained stability test
#
# The server must already be running.
# This script does not build or start the server.
# ============================================================

# -------------------------- Paths ---------------------------

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-${ROOT_DIR}/build-release}"
BENCHMARK_BIN="${BENCHMARK_BIN:-${BUILD_DIR}/benchmark/tcp_benchmark}"
RESULT_DIR="${RESULT_DIR:-${ROOT_DIR}/results}"

# ---------------------- Server settings ---------------------

SERVER_HOST="${SERVER_HOST:-127.0.0.1}"
SERVER_PORT="${SERVER_PORT:-8080}"
HTTP_URL="${HTTP_URL:-http://${SERVER_HOST}:${SERVER_PORT}/}"
SERVER_THREADS="${SERVER_THREADS:-unknown}"

# ---------------------- TCP benchmark -----------------------

RUN_TCP_BASELINE="${RUN_TCP_BASELINE:-1}"
RUN_TCP_STAIRCASE="${RUN_TCP_STAIRCASE:-1}"

TCP_BASELINE_CONNECTIONS="${TCP_BASELINE_CONNECTIONS:-100}"
TCP_BASELINE_REQUESTS="${TCP_BASELINE_REQUESTS:-1000}"
TCP_PAYLOAD_SIZE="${TCP_PAYLOAD_SIZE:-1024}"
TCP_BASELINE_REPEATS="${TCP_BASELINE_REPEATS:-5}"

TCP_STAIRCASE_CONNECTIONS="${TCP_STAIRCASE_CONNECTIONS:-10 50 100 200}"
TCP_STAIRCASE_REQUESTS="${TCP_STAIRCASE_REQUESTS:-1000}"
TCP_STAIRCASE_REPEATS="${TCP_STAIRCASE_REPEATS:-2}"

# ---------------------- HTTP benchmark ----------------------

RUN_HTTP_BENCHMARK="${RUN_HTTP_BENCHMARK:-1}"

WRK_THREADS="${WRK_THREADS:-$(nproc)}"

# Keep the original HTTP benchmark parameters.
WRK_WARMUP_DURATION="${WRK_WARMUP_DURATION:-60s}"
WRK_BASELINE_CONNECTIONS="${WRK_BASELINE_CONNECTIONS:-100}"
WRK_BASELINE_DURATION="${WRK_BASELINE_DURATION:-30s}"
WRK_STEP_DURATION="${WRK_STEP_DURATION:-30s}"

WRK_STAIRCASE_CONNECTIONS="${WRK_STAIRCASE_CONNECTIONS:-100 200 400 600 800 1000 1200 1400 1600 1800 2000 2200 2400 2600 2800 3000 4000 5000 7000 10000 15000 20000 30000 40000 50000 60000 70000 80000 90000 100000 110000 120000 130000 140000 150000}"

WRK_STABILITY_DURATION="${WRK_STABILITY_DURATION:-300s}"

# Stop the staircase when wrk fails or connection errors occur.
STOP_ON_WRK_FAILURE="${STOP_ON_WRK_FAILURE:-1}"

# -------------------------- Reporting -----------------------

mkdir -p "${RESULT_DIR}"

TIMESTAMP="$(date '+%Y%m%d_%H%M%S')"
REPORT_FILE="${RESULT_DIR}/benchmark_${TIMESTAMP}.txt"

exec > >(tee -a "${REPORT_FILE}") 2>&1

BASELINE_FAILURES=0
TCP_STAIRCASE_FAILED_TIERS=0
HTTP_STAIRCASE_FAILED_TIERS=0
HTTP_FAILURES=0

BEST_HTTP_CONNECTIONS=0
BEST_HTTP_RPS=0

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

is_enabled() {
    [[ "${1:-}" == "1" || "${1:-}" == "true" || "${1:-}" == "yes" ]]
}

is_numeric() {
    [[ "${1:-}" =~ ^[0-9]+([.][0-9]+)?([eE][-+]?[0-9]+)?$ ||
       "${1:-}" =~ ^[.][0-9]+([eE][-+]?[0-9]+)?$ ]]
}

is_non_negative_integer() {
    [[ "${1:-}" =~ ^[0-9]+$ ]]
}

# wrk latency values contain units, for example:
# 123us, 1.23ms, 0.45s.
is_latency() {
    [[ "${1:-}" =~ ^[0-9]+([.][0-9]+)?(ns|us|µs|ms|s)$ ||
       "${1:-}" =~ ^[.][0-9]+(ns|us|µs|ms|s)$ ]]
}

validate_positive_integer() {
    local name="$1"
    local value="$2"

    if [[ ! "${value}" =~ ^[1-9][0-9]*$ ]]; then
        echo "ERROR: ${name} must be a positive integer: ${value}"
        exit 1
    fi
}

validate_non_negative_integer() {
    local name="$1"
    local value="$2"

    if [[ ! "${value}" =~ ^[0-9]+$ ]]; then
        echo "ERROR: ${name} must be a non-negative integer: ${value}"
        exit 1
    fi
}

validate_duration() {
    local name="$1"
    local value="$2"

    if [[ ! "${value}" =~ ^[1-9][0-9]*[smh]$ ]]; then
        echo "ERROR: ${name} must look like 30s, 5m, or 1h: ${value}"
        exit 1
    fi
}

extract_metric() {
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
        echo "${name}: N/A"
        return
    fi

    printf '%s\n' "${values[@]}" | awk '
        {
            value = $1 + 0
            sum += value
            sum_square += value * value

            if (NR == 1 || value < min) min = value
            if (NR == 1 || value > max) max = value
        }

        END {
            if (NR == 0) exit

            mean = sum / NR
            variance = sum_square / NR - mean * mean

            if (variance < 0) variance = 0

            printf "%s: mean=%.3f, stddev=%.3f, min=%.3f, max=%.3f\n",
                   "'"${name}"'", mean, sqrt(variance), min, max
        }
    '
}

new_temp_file() {
    REPLY="$(mktemp)"
    TEMP_FILES+=("${REPLY}")
}

remove_temp_file() {
    local target="$1"
    local item
    local -a remaining=()

    rm -f "${target}"

    for item in "${TEMP_FILES[@]:-}"; do
        [[ "${item}" == "${target}" || -z "${item}" ]] || remaining+=("${item}")
    done

    TEMP_FILES=("${remaining[@]}")
}

# ---------------------- Environment -------------------------

print_environment() {
    log_section "Benchmark Environment"

    echo "Time: $(date -Is)"
    echo "Server: ${SERVER_HOST}:${SERVER_PORT}"
    echo "HTTP URL: ${HTTP_URL}"
    echo "Server threads: ${SERVER_THREADS}"

    if command -v lscpu >/dev/null 2>&1; then
        echo "CPU: $(lscpu | awk -F: '/Model name/ {gsub(/^[ \t]+/, "", $2); print $2; exit}')"
        echo "Logical CPUs: $(nproc)"
    fi

    if command -v free >/dev/null 2>&1; then
        echo "Memory: $(free -h | awk '/^Mem:/ {print $2; exit}')"
    fi

    echo "File descriptor limit: $(ulimit -n)"

    if command -v sysctl >/dev/null 2>&1; then
        echo "TCP local port range: $(sysctl -n net.ipv4.ip_local_port_range 2>/dev/null || echo N/A)"
        echo "TCP backlog limit: $(sysctl -n net.core.somaxconn 2>/dev/null || echo N/A)"
    fi

    echo "wrk threads: ${WRK_THREADS}"
    echo "Report: ${REPORT_FILE}"
}

check_server() {
    log_section "Server Readiness"

    if ! (echo > "/dev/tcp/${SERVER_HOST}/${SERVER_PORT}") >/dev/null 2>&1; then
        echo "ERROR: Server is not accepting TCP connections."
        echo "Start the server before running the benchmark."
        exit 1
    fi

    echo "TCP endpoint: reachable"

    if command -v curl >/dev/null 2>&1; then
        local http_code

        http_code="$(curl --max-time 5 -sS -o /dev/null \
            -w '%{http_code}' "${HTTP_URL}" || true)"

        if [[ -n "${http_code}" && "${http_code}" != "000" ]]; then
            echo "HTTP endpoint: responded (${http_code})"
        else
            echo "WARNING: HTTP probe failed. HTTP tests may fail."
        fi
    fi
}

# ----------------------- TCP benchmark ----------------------

run_tcp_case() {
    local label="$1"
    local connections="$2"
    local requests="$3"
    local payload="$4"
    local repeats="$5"

    local sample_file
    new_temp_file
    sample_file="${REPLY}"

    echo
    echo "[TCP] ${label}"
    echo "Connections=${connections}, Requests/connection=${requests}, Payload=${payload}B"

    local valid_samples=0
    local invalid_samples=0
    local total_errors=0

    local sample status errors qps p50 p95 p99

    local -a qps_values=()
    local -a p50_values=()
    local -a p95_values=()
    local -a p99_values=()

    for ((sample = 1; sample <= repeats; sample++)); do
        status=0

        "${BENCHMARK_BIN}" \
            "${connections}" \
            "${requests}" \
            "${payload}" \
            >"${sample_file}" 2>&1 || status=$?

        errors="$(extract_metric Errors "${sample_file}")"
        qps="$(extract_metric QPS "${sample_file}")"
        p50="$(extract_metric P50 "${sample_file}")"
        p95="$(extract_metric P95 "${sample_file}")"
        p99="$(extract_metric P99 "${sample_file}")"

        if is_non_negative_integer "${errors}"; then
            total_errors=$((total_errors + errors))
        fi

        if [[ "${status}" -eq 0 ]] &&
           grep -Eq 'Benchmark status[[:space:]]*:[[:space:]]*VALID([[:space:]]|$)' "${sample_file}" &&
           is_non_negative_integer "${errors}" &&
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

            echo "  Sample ${sample}/${repeats}: QPS=${qps}, P99=${p99}ms, errors=0"
        else
            invalid_samples=$((invalid_samples + 1))
            echo "  Sample ${sample}/${repeats}: INVALID (exit=${status}, errors=${errors:-N/A})"
        fi
    done

    remove_temp_file "${sample_file}"

    echo "  Valid samples: ${valid_samples}/${repeats}"
    echo "  Total errors: ${total_errors}"

    print_statistics "  QPS" "${qps_values[@]}"
    print_statistics "  P50_ms" "${p50_values[@]}"
    print_statistics "  P95_ms" "${p95_values[@]}"
    print_statistics "  P99_ms" "${p99_values[@]}"

    if [[ "${invalid_samples}" -ne 0 ]]; then
        echo "  Result: FAILED"
        return 1
    fi

    echo "  Result: PASSED"
    return 0
}

# ----------------------- HTTP benchmark ---------------------

# Global metrics populated by run_wrk_case.
WRK_RPS=""
WRK_AVG_LATENCY=""
WRK_P99=""
WRK_CONNECT_ERRORS=0
WRK_SOCKET_ERRORS=0
WRK_HTTP_ERRORS=0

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

    echo
    echo "[HTTP] ${label}"
    echo "Connections=${connections}, Duration=${duration}"

    if command -v vmstat >/dev/null 2>&1; then
        vmstat 1 >"${vmstat_output}" 2>&1 &
        monitor_pid="$!"
        MONITOR_PIDS+=("${monitor_pid}")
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

    WRK_RPS="$(awk '/Requests\/sec:/ {print $2; exit}' "${wrk_output}")"
    WRK_AVG_LATENCY="$(awk '$1 == "Latency" && $2 != "Distribution" {print $2; exit}' "${wrk_output}")"
    WRK_P99="$(awk '$1 == "99%" {print $2; exit}' "${wrk_output}")"

    WRK_CONNECT_ERRORS="$(awk '
        /Socket errors:/ {
            for (i = 1; i <= NF; ++i) {
                if ($i == "connect") {
                    value = $(i + 1)
                    gsub(/[^0-9]/, "", value)
                    print value
                    exit
                }
            }
        }
    ' "${wrk_output}")"

    WRK_SOCKET_ERRORS="$(awk '
        /Socket errors:/ {
            for (i = 1; i <= NF; ++i) {
                if ($(i - 1) ~ /^(connect|read|write|timeout)$/) {
                    value = $i
                    gsub(/[^0-9]/, "", value)
                    sum += value
                }
            }
        }
        END {print sum + 0}
    ' "${wrk_output}")"

    WRK_HTTP_ERRORS="$(awk -F: '
        /Non-2xx or 3xx responses:/ {
            gsub(/[[:space:]]/, "", $2)
            print $2
            exit
        }
    ' "${wrk_output}")"

    WRK_CONNECT_ERRORS="${WRK_CONNECT_ERRORS:-0}"
    WRK_SOCKET_ERRORS="${WRK_SOCKET_ERRORS:-0}"
    WRK_HTTP_ERRORS="${WRK_HTTP_ERRORS:-0}"

    echo "  Requests/sec : ${WRK_RPS:-N/A}"
    echo "  Avg latency  : ${WRK_AVG_LATENCY:-N/A}"
    echo "  P99 latency  : ${WRK_P99:-N/A}"
    echo "  Socket errors: ${WRK_SOCKET_ERRORS}"
    echo "  HTTP errors  : ${WRK_HTTP_ERRORS}"

    # Summarize vmstat instead of printing every sampling row.
    if [[ -s "${vmstat_output}" ]]; then
        local vmstat_summary

        vmstat_summary="$(awk '
            $1 == "r" && $2 == "b" {
                for (i = 1; i <= NF; ++i) {
                    if ($i == "free") free_col = i
                    if ($i == "id") idle_col = i
                }
                next
            }

            free_col && idle_col && $1 ~ /^[0-9]+$/ {
                if (count > 0) {
                    free_sum += $free_col
                    idle_sum += $idle_col
                    count++
                } else {
                    count = 1
                }
            }

            END {
                if (count > 1) {
                    printf "CPU idle avg: %.1f%%, free memory avg: %.0f MB",
                           idle_sum / (count - 1),
                           free_sum / (count - 1) / 1024
                }
            }
        ' "${vmstat_output}")"

        [[ -n "${vmstat_summary}" ]] && echo "  Resources    : ${vmstat_summary}"
    fi

    remove_temp_file "${wrk_output}"
    remove_temp_file "${vmstat_output}"

    if [[ "${status}" -ne 0 ]] ||
       [[ "${WRK_CONNECT_ERRORS}" -gt 0 ]] ||
       [[ "${WRK_SOCKET_ERRORS}" -gt 0 ]] ||
       [[ "${WRK_HTTP_ERRORS}" -gt 0 ]] ||
       ! is_numeric "${WRK_RPS}" ||
       ! is_latency "${WRK_AVG_LATENCY}" ||
       ! is_latency "${WRK_P99}"; then

        echo "  Result: FAILED (exit=${status})"
        return 1
    fi

    echo "  Result: PASSED"
    return 0
}

run_http_benchmark() {
    log_section "HTTP Benchmark"

    local warmup_ok=1
    local baseline_ok=1
    local connections

    # 1. Warmup
    if ! run_wrk_case \
        "Warmup" \
        100 \
        "${WRK_WARMUP_DURATION}"; then

        warmup_ok=0
        HTTP_FAILURES=$((HTTP_FAILURES + 1))
        echo "WARNING: HTTP warmup failed."
    fi

    # Do not continue HTTP performance tests if warmup failed.
    if [[ "${warmup_ok}" -eq 0 ]]; then
        echo "HTTP benchmark skipped because warmup failed."
        return 1
    fi

    # 2. Baseline
    if ! run_wrk_case \
        "Baseline" \
        "${WRK_BASELINE_CONNECTIONS}" \
        "${WRK_BASELINE_DURATION}"; then

        baseline_ok=0
        HTTP_FAILURES=$((HTTP_FAILURES + 1))
        echo "WARNING: HTTP baseline failed."
    fi

    if [[ "${baseline_ok}" -eq 0 ]]; then
        echo "HTTP staircase skipped because baseline failed."
        return 1
    fi

    # 3. Connection staircase
    echo
    echo "HTTP connection staircase"
    echo "Duration per tier: ${WRK_STEP_DURATION}"

    for connections in ${WRK_STAIRCASE_CONNECTIONS}; do
        validate_positive_integer WRK_STAIRCASE_CONNECTIONS_ITEM "${connections}"

        if run_wrk_case \
            "Connections=${connections}" \
            "${connections}" \
            "${WRK_STEP_DURATION}"; then

            # Preserve the original selection strategy:
            # choose the connection count with the highest Requests/sec.
            # Compare floating-point values without rounding.
            if awk -v current="${WRK_RPS}" -v best="${BEST_HTTP_RPS}" \
                'BEGIN { exit !(current > best) }'; then

                BEST_HTTP_RPS="${WRK_RPS}"
                BEST_HTTP_CONNECTIONS="${connections}"
            fi

        else
            HTTP_STAIRCASE_FAILED_TIERS=$((HTTP_STAIRCASE_FAILED_TIERS + 1))

            echo "WARNING: HTTP tier ${connections} failed."

            if is_enabled "${STOP_ON_WRK_FAILURE}"; then
                echo "Stopping HTTP staircase."
                break
            fi
        fi
    done

    # 4. Summary
    echo
    echo "HTTP staircase summary:"
    echo "  Best connections : ${BEST_HTTP_CONNECTIONS}"
    echo "  Best Requests/sec: ${BEST_HTTP_RPS}"

    if [[ "${BEST_HTTP_CONNECTIONS}" -eq 0 ]]; then
        echo "No valid HTTP staircase result."
        HTTP_FAILURES=$((HTTP_FAILURES + 1))
        return 1
    fi

    # 5. Stability test at the best-throughput connection count.
    if ! run_wrk_case \
        "Sustained stability" \
        "${BEST_HTTP_CONNECTIONS}" \
        "${WRK_STABILITY_DURATION}"; then

        HTTP_FAILURES=$((HTTP_FAILURES + 1))
        echo "WARNING: HTTP stability test failed."
        return 1
    fi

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

validate_duration WRK_WARMUP_DURATION "${WRK_WARMUP_DURATION}"
validate_duration WRK_BASELINE_DURATION "${WRK_BASELINE_DURATION}"
validate_duration WRK_STEP_DURATION "${WRK_STEP_DURATION}"
validate_duration WRK_STABILITY_DURATION "${WRK_STABILITY_DURATION}"

if [[ ! -x "${BENCHMARK_BIN}" ]] && {
    is_enabled "${RUN_TCP_BASELINE}" || is_enabled "${RUN_TCP_STAIRCASE}"
}; then
    echo "ERROR: tcp_benchmark not found or not executable:"
    echo "  ${BENCHMARK_BIN}"
    exit 1
fi

if is_enabled "${RUN_HTTP_BENCHMARK}" && ! command -v wrk >/dev/null 2>&1; then
    echo "ERROR: wrk is not installed."
    exit 1
fi

if ! is_enabled "${RUN_TCP_BASELINE}" &&
   ! is_enabled "${RUN_TCP_STAIRCASE}" &&
   ! is_enabled "${RUN_HTTP_BENCHMARK}"; then
    echo "ERROR: all benchmark suites are disabled."
    exit 1
fi

# --------------------------- Start --------------------------

log_section "Evolving C++ Network Library - Benchmark"

echo "Start time: $(date -Is)"
echo "Report file: ${REPORT_FILE}"
echo "Build directory: ${BUILD_DIR}"

print_environment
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
fi

# ------------------ 2. TCP connection steps -----------------

if is_enabled "${RUN_TCP_STAIRCASE}"; then
    log_section "TCP Connection Staircase"

    echo "Client model: one OS thread per connection"
    echo "Connection tiers: ${TCP_STAIRCASE_CONNECTIONS}"

    for connections in ${TCP_STAIRCASE_CONNECTIONS}; do
        validate_positive_integer TCP_STAIRCASE_CONNECTIONS_ITEM "${connections}"

        if ! run_tcp_case \
            "Connections=${connections}" \
            "${connections}" \
            "${TCP_STAIRCASE_REQUESTS}" \
            "${TCP_PAYLOAD_SIZE}" \
            "${TCP_STAIRCASE_REPEATS}"; then

            TCP_STAIRCASE_FAILED_TIERS=$((TCP_STAIRCASE_FAILED_TIERS + 1))
        fi
    done
fi

# ---------------------- 3. HTTP benchmark --------------------

if is_enabled "${RUN_HTTP_BENCHMARK}"; then
    if ! run_http_benchmark; then
        echo "HTTP benchmark completed with failures."
    fi
fi

# -------------------------- Summary -------------------------

log_section "Benchmark Summary"

echo "TCP baseline failures : ${BASELINE_FAILURES}"
echo "TCP staircase failures: ${TCP_STAIRCASE_FAILED_TIERS}"
echo "HTTP staircase failures: ${HTTP_STAIRCASE_FAILED_TIERS}"
echo "HTTP failures          : ${HTTP_FAILURES}"

if [[ "${BEST_HTTP_CONNECTIONS}" -gt 0 ]]; then
    echo
    echo "Best HTTP throughput:"
    echo "  Connections : ${BEST_HTTP_CONNECTIONS}"
    echo "  Requests/sec: ${BEST_HTTP_RPS}"
fi

echo
echo "End time: $(date -Is)"
echo "Report: ${REPORT_FILE}"

if [[ "${BASELINE_FAILURES}" -ne 0 || "${HTTP_FAILURES}" -ne 0 ]]; then
    echo "Overall result: ATTENTION REQUIRED"
    exit 1
elif [[ "${TCP_STAIRCASE_FAILED_TIERS}" -ne 0 ||
        "${HTTP_STAIRCASE_FAILED_TIERS}" -ne 0 ]]; then
    echo "Overall result: COMPLETED WITH STRESS LIMIT"
    exit 0
else
    echo "Overall result: COMPLETED"
    exit 0
fi
