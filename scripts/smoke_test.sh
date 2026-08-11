#!/usr/bin/env bash
# ARISE End-to-End Thermal Stress & FSM Degradation Smoke Test
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

cd "${ROOT_DIR}"

echo "======================================================================"
echo " Building ARISE C++20 Daemon..."
echo "======================================================================"
cmake -B build >/dev/null
cmake --build build >/dev/null

echo "======================================================================"
echo " Executing FSM Cascade Demo (Controlled Synthetic Thermal Ramp)..."
echo "======================================================================"
./build/arise-fsm-cascade-demo

RUN_DIR="/tmp/arise_smoke_run"
CONFIG_FILE="${RUN_DIR}/smoke_contract.yaml"
mkdir -p "${RUN_DIR}"
rm -f "${RUN_DIR}/last_exit_code"

cp tests/fixtures/heavy.onnx "${RUN_DIR}/heavy.onnx"
cp tests/fixtures/medium.onnx "${RUN_DIR}/medium.onnx"
cp tests/fixtures/light.onnx "${RUN_DIR}/light.onnx"

# Create low-threshold YAML contract for rapid thermal response testing
cat << EOF > "${CONFIG_FILE}"
arise_contract:
  mission: smoke_test_thermal
  version: '2.0'
  workload_type: ComputerVision
  constraints:
    min_rate: 10
    max_latency_p99_ms: 100
    min_quality_score: 0.1
    max_power_w: 15.0
    max_temp_c: 50
  priority_order: [latency, accuracy, fps, power]
  model_degradation_order: [heavy, medium, light]
  models:
    - id: heavy
      path: ${RUN_DIR}/heavy.onnx
      backend: onnx
      quality_score: 0.8
      input_shape: [1, 3, 640, 640]
    - id: medium
      path: ${RUN_DIR}/medium.onnx
      backend: onnx
      quality_score: 0.5
      input_shape: [1, 3, 480, 480]
    - id: light
      path: ${RUN_DIR}/light.onnx
      backend: onnx
      quality_score: 0.2
      input_shape: [1, 3, 320, 320]
  degradation_steps:
    - action: switch_model
    - action: reduce_fps
    - action: emergency_alert
  thermal_thresholds:
    t_safe: 35
    t_warn: 40
    t_action: 45
    t_crit: 50
    t_hard: 52
    t_shutdown: 55
  calibration:
    n_warmup: 2
    n_measure: 5
    thermal_test_duration_s: 1
  policy:
    control_interval_ms: 100
    prediction_horizon_steps: 5
  safety:
    hardware_trip_c: 55
    register_kernel_trip: true
  contract_infeasible_policy: warn_and_use_lightest
EOF

echo "======================================================================"
echo " Starting ARISE Daemon in Background (ARISE_RUN_DIR=${RUN_DIR})"
echo "======================================================================"

ARISE_RUN_DIR="${RUN_DIR}" ARISE_PLUGIN_DIR="${ROOT_DIR}/build" ./build/arised "${CONFIG_FILE}" &
DAEMON_PID=$!

echo "Daemon launched (PID: ${DAEMON_PID})."

cleanup() {
    if kill -0 "${DAEMON_PID}" 2>/dev/null; then
        echo "Terminating daemon (PID: ${DAEMON_PID})..."
        kill -SIGINT "${DAEMON_PID}" 2>/dev/null || true
        wait "${DAEMON_PID}" 2>/dev/null || true
    fi
}
trap cleanup EXIT

echo "Waiting for calibration and daemon initialization..."
sleep 3

echo "======================================================================"
echo " Applying Synthetic CPU Thermal Load..."
echo "======================================================================"
if command -v stress-ng >/dev/null 2>&1; then
    echo "Running stress-ng --cpu 4 --timeout 8s..."
    stress-ng --cpu 4 --timeout 8s || true
elif command -v stress >/dev/null 2>&1; then
    echo "Running stress --cpu 4 --timeout 8s..."
    stress --cpu 4 --timeout 8s || true
else
    echo "stress-ng not installed. Running parallel bash CPU loop for thermal load..."
    (for i in {1..4}; do do_stress() { local end=$((SECONDS+6)); while [ $SECONDS -lt $end ]; do :; done; }; do_stress & done; wait) || true
fi

echo "======================================================================"
echo " Checking Daemon Run Status & Thermal Exit Code Marker"
echo "======================================================================"
sleep 2

if [ -f "${RUN_DIR}/last_exit_code" ]; then
    EXIT_MARKER=$(cat "${RUN_DIR}/last_exit_code")
    echo "Found /run/arise/last_exit_code marker: ${EXIT_MARKER}"
else
    echo "No exit marker found (daemon running normally)."
fi

echo "Smoke test complete."
