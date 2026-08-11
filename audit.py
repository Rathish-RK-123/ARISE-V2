import os
import subprocess
import glob

def run_cmd(cmd):
    try:
        result = subprocess.run(cmd, shell=True, capture_output=True, text=True, executable='/bin/bash')
        return result.stdout + result.stderr
    except Exception as e:
        return str(e)

def read_file(path):
    if not os.path.exists(path):
        return "Does not exist."
    try:
        with open(path, 'r') as f:
            return f.read()
    except Exception as e:
        return f"Error reading {path}: {str(e)}"

subsystems = {
    "Core": [
        "src/contract.cpp", "include/arise/contract.hpp",
        "src/fsm.cpp", "include/arise/fsm.hpp",
        "src/policy_engine.cpp", "include/arise/policy_engine.hpp",
        "src/safety.cpp", "include/arise/safety.hpp",
        "src/calibration.cpp", "include/arise/calibration.hpp",
        "src/action_executor.cpp", "include/arise/action_executor.hpp",
        "src/telemetry.cpp", "include/arise/telemetry.hpp",
        "src/sensors/sensor_provider.cpp", "include/arise/sensors/sensor_provider.hpp"
    ],
    "WAL / plugin framework": [
        "include/arise/wal/workload_plugin.hpp",
        "src/wal/plugin_manager.cpp", "include/arise/wal/plugin_manager.hpp",
        "include/arise/wal/plugin_abi.h",
        "src/plugins/cv/cv_plugin.cpp"
    ],
    "Backends": [
        "src/onnx_engine.cpp", "include/arise/backend/onnx_engine.hpp",
        "src/backend/llama_engine.cpp", "include/arise/backend/llama_engine.hpp",
        "include/arise/backend/backend_interface.hpp",
        "src/inference_manager.cpp", "include/arise/backend/inference_manager.hpp",
        "include/arise/backend/tensor.hpp"
    ],
    "Domain plugins claimed built": [
        "src/plugins/asr/asr_plugin.cpp", "src/backend/whisper_engine.cpp", "include/arise/backend/whisper_engine.hpp",
        "src/plugins/tts/tts_plugin.cpp",
        "src/plugins/nlp/nlp_plugin.cpp",
        "src/plugins/timeseries/timeseries_plugin.cpp",
        "src/plugins/anomaly/anomaly_plugin.cpp"
    ],
    "Arbiter": [
        "include/arise/arbiter/cgroup_manager.hpp",
        "include/arise/arbiter/resource_arbiter.hpp",
        "src/arbiter/arbiterd_main.cpp"
    ]
}

# Find anything else
all_src = glob.glob("src/**/*.cpp", recursive=True) + glob.glob("src/**/*.hpp", recursive=True)
all_inc = glob.glob("include/arise/**/*.hpp", recursive=True) + glob.glob("include/arise/**/*.h", recursive=True)
all_files = set(all_src + all_inc)

mapped_files = set()
for category, files in subsystems.items():
    mapped_files.update(files)

unmapped = list(all_files - mapped_files)
subsystems["Anything else"] = sorted(unmapped)

def map_test_file(f):
    name = os.path.basename(f)
    if "contract" in name: return "tests/contract_cal_test.cpp"
    if "calibration" in name: return "tests/contract_cal_test.cpp"
    if "fsm" in name: return "tests/fsm_safety_test.cpp"
    if "safety" in name: return "tests/fsm_safety_test.cpp"
    if "policy" in name: return "tests/policy_test.cpp"
    if "action_executor" in name or "main" in name: return "tests/integration_runtime_loop_test.cpp"
    if "telemetry" in name: return "tests/telemetry_test.cpp"
    if "sensor" in name: return "tests/sensor_discovery_test.cpp"
    if "workload_plugin" in name: return "tests/wal_test.cpp"
    if "plugin_manager" in name: return "tests/plugin_manager_test.cpp"
    if "cv_plugin" in name: return "tests/wal_test.cpp"
    if "onnx_engine" in name: return "tests/backend_test.cpp"
    if "llama_engine" in name: return "tests/backend_test.cpp"
    if "inference_manager" in name: return "tests/backend_test.cpp"
    if "asr" in name or "whisper" in name: return "tests/asr_test.cpp"
    if "tts" in name: return "tests/tts_test.cpp"
    if "nlp" in name: return "tests/nlp_test.cpp"
    if "timeseries" in name: return "tests/timeseries_test.cpp"
    if "anomaly" in name: return "tests/anomaly_test.cpp"
    if "arbiter" in name or "cgroup" in name: return "tests/arbiter_test.cpp"
    if "logger" in name: return "None"
    return "None"

def get_test_binary(test_file):
    if test_file == "None": return None
    base = os.path.basename(test_file).replace(".cpp", "")
    bin_name = f"arise_{base}"
    # handle special cases
    if "backend_test" in bin_name: bin_name = "arise_backend_test"
    if "contract_cal_test" in bin_name: bin_name = "arise_contract_cal_test"
    if "fsm_safety_test" in bin_name: bin_name = "arise_fsm_safety_test"
    if "policy_test" in bin_name: bin_name = "arise_policy_test"
    if "telemetry_test" in bin_name: bin_name = "arise_telemetry_test"
    if "sensor_discovery_test" in bin_name: bin_name = "arise_sensor_discovery_test"
    if "wal_test" in bin_name: bin_name = "arise_wal_test"
    if "plugin_manager_test" in bin_name: bin_name = "arise_plugin_manager_test"
    if "integration_runtime_loop_test" in bin_name: bin_name = "arise_integration_test" # Special map
    if "asr_test" in bin_name: bin_name = "arise_asr_test"
    if "tts_test" in bin_name: bin_name = "arise_tts_test"
    if "nlp_test" in bin_name: bin_name = "arise_nlp_test"
    if "timeseries_test" in bin_name: bin_name = "arise_timeseries_test"
    if "anomaly_test" in bin_name: bin_name = "arise_anomaly_test"
    if "arbiter_test" in bin_name: bin_name = "arise_arbiter_test"
    return f"./build/tests/{bin_name}"

output_md = "# ARISE Re-Audit Analysis\n\n"
output_md += "| Component | File(s) | Exists? | Real or Stub/Mock/Missing | Test proof (command + result) | Notes |\n"
output_md += "| --- | --- | --- | --- | --- | --- |\n"

raw_outputs = "## RAW COMMAND OUTPUTS AND FILE CONTENTS\n\n"

for comp, files in subsystems.items():
    for f in files:
        exists = "Yes" if os.path.exists(f) else "No"
        file_content = read_file(f)
        test_file = map_test_file(f)
        
        test_content = read_file(test_file) if test_file != "None" else "No test file mapped"
        
        test_bin = get_test_binary(test_file)
        test_output = ""
        if test_bin and os.path.exists(test_file):
            test_output = run_cmd(f"{test_bin} --gtest_color=no")
        elif test_file != "None":
            test_output = f"Test binary {test_bin} not mapped correctly or doesn't exist."
        else:
            test_output = "No test run."

        # Quick heuristic for mock/real in test
        real_status = "Missing" if not os.path.exists(f) else "Unknown (Check Raw)"
        if "MOCK" in file_content.upper() or "DEADBEEF" in file_content.upper() or "STUB" in file_content.upper() or "Simulated" in file_content:
            real_status = "Stub/Mock"
        elif exists == "Yes" and len(file_content.splitlines()) < 20 and not f.endswith(".hpp"):
            real_status = "Stub/Skeleton"
        elif exists == "Yes":
            real_status = "Real code present"
            
        test_cmd_disp = test_bin if test_bin else "N/A"
        
        output_md += f"| {comp} | {f} | {exists} | {real_status} | Cmd: `{test_cmd_disp}` | See raw output below |\n"
        
        raw_outputs += f"### {f}\n"
        raw_outputs += f"**Exists:** {exists} (`ls {f}`)\n\n"
        raw_outputs += f"**File Content:**\n```cpp\n{file_content}\n```\n\n"
        raw_outputs += f"**Test File mapped:** {test_file}\n\n"
        raw_outputs += f"**Test File Content:**\n```cpp\n{test_content}\n```\n\n"
        raw_outputs += f"**Test Command Output:**\n```text\n$ {test_cmd_disp}\n{test_output}\n```\n\n"

output_md += "\n"

# Portability Audit
output_md += "## PORTABILITY AUDIT\n\n"

output_md += "### 1. Grep for Raspberry Pi / ARM assumptions\n"
grep_cmd = "grep -rn 'vcgencmd\\|/boot/firmware\\|raspberry\\|bcm2711\\|aarch64' --include=\\*.cpp --include=\\*.hpp --include=CMakeLists.txt ."
grep_out = run_cmd(grep_cmd)
output_md += f"**Command:** `{grep_cmd}`\n\n```text\n{grep_out}\n```\n\n"

output_md += "### 2. Build and run binary on host architecture\n"
build_out = run_cmd("cmake -B build && cmake --build build -j$(nproc)")
run_out = run_cmd("./build/arised")
output_md += f"**Build Output:**\n```text\n{build_out}\n```\n\n"
output_md += f"**Run Output (Generic x86 Linux box test):**\n```text\n{run_out}\n```\n\n"

output_md += "### 3. Third-party dependency build logic\n"
cmake_content = read_file("CMakeLists.txt")
output_md += f"**CMakeLists.txt Content:**\n```cmake\n{cmake_content}\n```\n\n"

output_md += "### 4. Packaging\n"
systemd_exists = os.path.exists("arised.service")
install_exists = os.path.exists("install.sh")
output_md += f"**systemd unit (arised.service) exists:** {systemd_exists}\n"
output_md += f"**install script (install.sh) exists:** {install_exists}\n"
if systemd_exists:
    output_md += f"**arised.service:**\n```ini\n{read_file('arised.service')}\n```\n"
if install_exists:
    output_md += f"**install.sh:**\n```bash\n{read_file('install.sh')}\n```\n"

output_md += "\n" + raw_outputs

with open('audit_results.md', 'w') as f:
    f.write(output_md)
print("Audit complete, saved to audit_results.md")
