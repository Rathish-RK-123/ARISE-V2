import os

report_path = "ARISE_PROJECT_HANDOFF_REPORT.md"
with open(report_path, "r") as f:
    report_content = f.read()

# Add the new section about what needs to be built
new_section = """
## 29. Critical Directives for the Next AI
### Universal AI Workload Management & Universal Linux Deployment
**Strategic Goal:** ARISE must be capable of managing **any AI workload** (CV, LLM, ASR, etc.) and must be deployable on **any Linux distribution** (not just Raspberry Pi/Debian).

**What Must Be Built:**
1. **Universal Telemetry & Hardware Actuation:** Replace the hardcoded Raspberry Pi `/usr/bin/vcgencmd` checks in `LinuxSensorProvider` with generic Linux `hwmon` and `sysfs` thermal zone parsing. Ensure it gracefully handles missing sensors and supports generic `cpufreq` throttling and `cgroups v2` for resource arbitration across any Linux kernel.
2. **Real, Agnostic Inference Backends:** Implement the missing CMake linkage and actual tensor evaluation logic for `llama.cpp` and `whisper.cpp`. The Workload Abstraction Layer (WAL) must dynamically load plugins for any AI workload type without hardcoded domain assumptions.
3. **Graceful Daemonization:** Fix the hardcoded `/etc/arise/arise.yaml` crash. The daemon must gracefully fall back to local configs and correctly integrate with systemd for universal Linux deployment.
4. **Action Execution Enforcement:** Connect the `ActionExecutor` to real system commands (e.g., process pausing, priority shifting, hardware throttling) instead of just logging state transitions.

---
## 30. Complete Codebase Source Files
The following contains the raw contents of every significant source file in the project, so you have full context of what is currently built.

"""

report_content += new_section

# Gather all source files
extensions = ('.cpp', '.hpp', '.h', 'CMakeLists.txt', '.yaml', '.sh')
exclude_dirs = ('.git', 'build', 'build-arm64', 'build-onnx', 'build-tsan', 'third_party')

for root, dirs, files in os.walk("."):
    dirs[:] = [d for d in dirs if d not in exclude_dirs]
    for file in sorted(files):
        if file.endswith(extensions):
            file_path = os.path.join(root, file)
            try:
                with open(file_path, "r") as f:
                    content = f.read()
                report_content += f"### {file_path[2:]}\n```{'cmake' if file == 'CMakeLists.txt' else 'cpp' if file.endswith(('.cpp', '.hpp', '.h')) else 'bash' if file.endswith('.sh') else 'yaml'}\n{content}\n```\n\n"
            except Exception as e:
                report_content += f"### {file_path[2:]}\nError reading file: {e}\n\n"

with open(report_path, "w") as f:
    f.write(report_content)

print(f"Updated {report_path} with all source files.")
