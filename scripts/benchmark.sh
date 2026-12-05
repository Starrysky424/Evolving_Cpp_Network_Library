
#!/usr/bin/env bash

set -Eeuo pipefail

export LC_ALL=C

# ============================================================
# Paths
# ============================================================

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

BUILD_DIR="${BUILD_DIR:-${ROOT_DIR}/build-release}"

BENCHMARK_BIN="${BENCHMARK_BIN:-${BUILD_DIR}/benchmark/tcp_benchmark}"

RESULT_DIR="${ROOT_DIR}/results"

mkdir -p "${RESULT_DIR}"

TIMESTAMP="$(date +"%Y%m%d_%H%M%S")"

REPORT_FILE="${RESULT_DIR}/benchmark_${TIMESTAMP}.txt"

exec > >(tee -a "${REPORT_FILE}") 2>&1

# ============================================================
# Fixed Workload
# ============================================================

CONNECTIONS="${CONNECTIONS:-100}"

REQUESTS_PER_CONNECTION="${REQUESTS_PER_CONNECTION:-1000}"

PAYLOAD_SIZE="${PAYLOAD_SIZE:-1024}"

REPEATS="${REPEATS:-5}"

SERVER_THREADS="${SERVER_THREADS:-unknown}"

# ============================================================
# Helpers
# ============================================================

validate_positive_integer() {
    local name="$1"
    local value="$2"

    if [[ ! "${value}" =~ ^[1-9][0-9]*$ ]]; then
        echo "Invalid ${name}: ${value}"
        exit 1
    fi
}

validate_non_negative_integer() {
    local name="$1"
    local value="$2"

    if [[ ! "${value}" =~ ^[0-9]+$ ]]; then
        echo "Invalid ${name}: ${value}"
        exit 1
    fi
}

extract_metric() {
    local key="$1"
    local file="$2"

    awk -F: -v key="${key}" '
        $1 ~ "^[[:space:]]*" key "[[:space:]]*$" {
            gsub(/^[[:space:]]+|[[:space:]]+$/, "", $2)
            print $2
            exit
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
            values[NR] = $1
            sum += $1
            sum_square += $1 * $1

            if (NR == 1 || $1 < min) {
                min = $1
            }

            if (NR == 1 || $1 > max) {
                max = $1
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

            stddev = sqrt(variance)

            printf "%s: mean=%.2f, stddev=%.2f, min=%.2f, max=%.2f\n",
                   "'"${name}"'",
                   mean,
                   stddev,
                   min,
                   max
        }
    '
}

# ============================================================
# Validate
# ============================================================

validate_positive_integer CONNECTIONS "${CONNECTIONS}"

validate_positive_integer REQUESTS_PER_CONNECTION \
    "${REQUESTS_PER_CONNECTION}"

validate_non_negative_integer PAYLOAD_SIZE "${PAYLOAD_SIZE}"

validate_positive_integer REPEATS "${REPEATS}"

if [[ ! -x "${BENCHMARK_BIN}" ]]; then
    echo "Benchmark executable not found:"
    echo "${BENCHMARK_BIN}"
    exit 1
fi

# ============================================================
# Environment
# ============================================================

echo "=============================================="
echo "Evolving C++ Network Library Benchmark"
echo "=============================================="

echo "Start time: $(date -Is)"
echo "Report: ${REPORT_FILE}"

echo
echo "========== Test Configuration =========="

echo "Connections: ${CONNECTIONS}"
echo "Requests per connection: ${REQUESTS_PER_CONNECTION}"
echo "Payload size: ${PAYLOAD_SIZE} bytes"
echo "Total requests: $((CONNECTIONS * REQUESTS_PER_CONNECTION))"
echo "Samples: ${REPEATS}"
echo "Server threads: ${SERVER_THREADS}"
echo "Server address: 127.0.0.1:8080"

echo
echo "========== System Environment =========="

echo "Kernel:"
uname -a

echo
echo "CPU:"
if command -v lscpu >/dev/null 2>&1; then
    lscpu | grep -E \
        'Architecture|CPU\(s\)|Model name|Thread|Core|Socket'
else
    echo "lscpu unavailable"
fi

echo
echo "Memory:"
if command -v free >/dev/null 2>&1; then
    free -h
fi

echo
echo "File descriptor limit:"
ulimit -n

echo
echo "TCP configuration:"
if command -v sysctl >/dev/null 2>&1; then
    sysctl net.core.somaxconn || true
    sysctl net.ipv4.ip_local_port_range || true
fi

echo
echo "========== Dependency Check =========="

if ! command -v bash >/dev/null 2>&1; then
    echo "bash is required"
    exit 1
fi

if ! (echo > /dev/tcp/127.0.0.1/8080) >/dev/null 2>&1; then
    echo "Server is not available at 127.0.0.1:8080"
    exit 1
fi

echo "Server is available."

# ============================================================
# Benchmark
# ============================================================

declare -a QPS_VALUES=()
declare -a P50_VALUES=()
declare -a P95_VALUES=()
declare -a P99_VALUES=()

TOTAL_ERRORS=0
INVALID_SAMPLES=0

SAMPLE_FILE="$(mktemp)"

cleanup() {
    rm -f "${SAMPLE_FILE}"
}

trap cleanup EXIT

for ((i = 1; i <= REPEATS; ++i)); do

    echo
    echo "=============================================="
    echo "Benchmark Sample ${i}/${REPEATS}"
    echo "=============================================="

    set +e

    "${BENCHMARK_BIN}" \
        "${CONNECTIONS}" \
        "${REQUESTS_PER_CONNECTION}" \
        "${PAYLOAD_SIZE}" \
        > "${SAMPLE_FILE}" 2>&1

    STATUS=$?

    set -e

    cat "${SAMPLE_FILE}"

    QPS="$(extract_metric QPS "${SAMPLE_FILE}")"

    P50="$(extract_metric P50 "${SAMPLE_FILE}")"

    P95="$(extract_metric P95 "${SAMPLE_FILE}")"

    P99="$(extract_metric P99 "${SAMPLE_FILE}")"

    ERRORS="$(extract_metric Errors "${SAMPLE_FILE}")"

    if [[ -n "${ERRORS}" && "${ERRORS}" =~ ^[0-9]+$ ]]; then
        TOTAL_ERRORS=$((TOTAL_ERRORS + ERRORS))
    else
        INVALID_SAMPLES=$((INVALID_SAMPLES + 1))
        continue
    fi

    if [[ "${STATUS}" -ne 0 ||
          -z "${QPS}" ||
          -z "${P50}" ||
          -z "${P95}" ||
          -z "${P99}" ]]; then

        echo "Sample ${i} is INVALID."

        INVALID_SAMPLES=$((INVALID_SAMPLES + 1))

        continue
    fi

    QPS_VALUES+=("${QPS}")
    P50_VALUES+=("${P50}")
    P95_VALUES+=("${P95}")
    P99_VALUES+=("${P99}")

    echo
    echo "Sample ${i} accepted."

done

# ============================================================
# Summary
# ============================================================

echo
echo "=============================================="
echo "Benchmark Summary"
echo "=============================================="

echo "Configured samples: ${REPEATS}"
echo "Valid samples: ${#QPS_VALUES[@]}"
echo "Invalid samples: ${INVALID_SAMPLES}"
echo "Total errors: ${TOTAL_ERRORS}"

print_statistics QPS "${QPS_VALUES[@]}"

print_statistics P50_ms "${P50_VALUES[@]}"

print_statistics P95_ms "${P95_VALUES[@]}"

print_statistics P99_ms "${P99_VALUES[@]}"

echo
echo "=============================================="

if [[ ${INVALID_SAMPLES} -ne 0 ||
      ${TOTAL_ERRORS} -ne 0 ||
      ${#QPS_VALUES[@]} -ne ${REPEATS} ]]; then

    echo "Benchmark status: INVALID"

    exit 1
fi

echo "Benchmark status: VALID"

echo "End time: $(date -Is)"

echo "Report file: ${REPORT_FILE}"

echo "=============================================="
