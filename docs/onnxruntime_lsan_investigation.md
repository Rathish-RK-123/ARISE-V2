# ONNX Runtime LeakSanitizer investigation

Date: 2026-08-15

## Build and command

The clean sanitizer build was configured with:

```sh
cmake -S . -B build_lsan_clean -DARISE_FETCH_GTEST=ON \
  -DARISE_USE_ONNX=ON -DARISE_USE_WHISPERCPP=ON -DARISE_USE_LLAMACPP=OFF \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_FLAGS='-fsanitize=address,leak -fno-omit-frame-pointer -g' \
  -DCMAKE_CXX_FLAGS='-fsanitize=address,leak -fno-omit-frame-pointer -g'
```

All leak runs use exactly:

```sh
ASAN_OPTIONS='detect_leaks=1:halt_on_error=0:fast_unwind_on_malloc=0:symbolize=1' \
LSAN_OPTIONS='fast_unwind_on_malloc=0:verbosity=0'
```

The pinned prebuilt binary reports ONNX Runtime `1.17.3`, with ELF build ID
`5a07b07ecce4abe834387a8f358627b72d63b0ae`.

## Lifecycle results

| Program or C-ABI lifecycle | Model load / inference | LSan result |
|---|---:|---:|
| `NLPPluginLifecycleTest.CreatesAndDestroysCAbiBackendWithoutModelOrInference` | no / no | two direct 128-byte allocations |
| `NLPPluginLifecycleTest.CreatesLoadsInfersAndDestroysCAbiResources` | yes / one | the exact same two direct 128-byte allocations |
| `arise_onnxruntime_lsan_repro` | no / no | the exact same two direct 128-byte allocations |
| `arise_onnxruntime_lsan_repro models/nlp/distilbert-sst2-int8.onnx infer` | yes / one | the exact same two direct 128-byte allocations |

The standalone reproducer links only ONNX Runtime and contains no ARISE header,
plugin, backend, model resolver, or C-ABI code. Its source is
`tests/onnxruntime_lsan_repro.cpp`.

## Complete standalone allocation stacks

The following are the full two LSan stacks from the no-model standalone run.
The inference run has the same allocation sites, offsets, and total.

```text
Direct leak of 128 byte(s) in 1 object(s) allocated from:
    #0  calloc (asan_malloc_linux.cpp:77)
    #1  libonnxruntime.so.1.17.3+0xa4a549
         BuildId: 5a07b07ecce4abe834387a8f358627b72d63b0ae
    #2  __pthread_once_slow (nptl/pthread_once.c:116)
    #3  libonnxruntime.so.1.17.3+0x2a9ebc
    #4  libonnxruntime.so.1.17.3+0x2aac91
    #5  libonnxruntime.so.1.17.3+0x252d9c
    #6  libonnxruntime.so.1.17.3+0x229b24
    #7  Ort::Env::Env (onnxruntime_cxx_inline.h:471)
    #8  main (tests/onnxruntime_lsan_repro.cpp:13)
    #9  __libc_start_call_main (libc-start_call_main.h:58)
    #10 __libc_start_main_impl (csu/libc-start_main.h:360)
    #11 _start (arise_onnxruntime_lsan_repro)

Direct leak of 128 byte(s) in 1 object(s) allocated from:
    #0  calloc (asan_malloc_linux.cpp:77)
    #1  libonnxruntime.so.1.17.3+0xa4a52d
         BuildId: 5a07b07ecce4abe834387a8f358627b72d63b0ae
    #2  __pthread_once_slow (nptl/pthread_once.c:116)
    #3  libonnxruntime.so.1.17.3+0x2a9ebc
    #4  libonnxruntime.so.1.17.3+0x2aac91
    #5  libonnxruntime.so.1.17.3+0x252d9c
    #6  libonnxruntime.so.1.17.3+0x229b24
    #7  Ort::Env::Env (onnxruntime_cxx_inline.h:471)
    #8  main (tests/onnxruntime_lsan_repro.cpp:13)
    #9  __libc_start_call_main (libc-start_call_main.h:58)
    #10 __libc_start_main_impl (csu/libc-start_main.h:360)
    #11 _start (arise_onnxruntime_lsan_repro)

SUMMARY: AddressSanitizer: 256 byte(s) leaked in 2 allocation(s).
```

The vendor binary is stripped, so offsets inside `libonnxruntime.so` cannot be
resolved further without that vendor's debug symbols. The complete ARISE test
stacks add only the expected caller frames between `Ort::Env` and the test;
they do not contain session creation, model inference, tensor allocation, or
C-ABI output allocation frames.

## ARISE ownership correction

`NLPBackend` now owns model handles with `std::unique_ptr`. It declares the
ONNX engine last, causing the engine worker and its request bookkeeping to be
destroyed before any `Ort::Session` held by a model handle. Explicit unload
erases both the canonical model path and owned handle. The C-ABI caller frees
the copied logits with `arise_plugin_free_output`; input IDs, attention mask,
ONNX allocator, ONNX input/output values, and temporary vectors have lexical
lifetimes ending before backend destruction.

## Compatibility upgrade and current limitation

The actual PatchTST model is ONNX IR v10, while 1.17.3 rejects every IR above
v9 before graph/operator validation. The official Linux CPU prebuilt **ONNX
Runtime 1.29.0** loads and executes the unchanged model, so ARISE pins this
exact release in `CMakeLists.txt`:

| Architecture | Release archive SHA-256 |
|---|---|
| Linux x86_64 | `c3fddc4f139a045b0c4902c57410f0694f1c2fdf9b6939fbe38b1aeae7cd14ba` |
| Linux AArch64 | `e1799098ebc054b370f6176a450f158720f297818c613e5dc99b92e2ec82346f` |

The tested x86_64 binary reports version `1.29.0`, upstream commit
`2e2543fbe9fae542f921d47a72d21d5a4ef0b710`, and ELF build ID
`9dc172d7cc94579defbfc0e5b5948211230ee96b`. It eliminates the prior two
128-byte allocations from 1.17.3, but a separate direct 14-byte allocation
remains in the vendor binary.

The exact 1.29.0 standalone command was:

```sh
ASAN_OPTIONS='detect_leaks=1:halt_on_error=0:fast_unwind_on_malloc=0:symbolize=1' \
LSAN_OPTIONS='fast_unwind_on_malloc=0:verbosity=0' \
./build-lsan-ort129/arise_onnxruntime_lsan_repro --default-env
```

That executable links only the prebuilt runtime. `--default-env` constructs
the default `Ort::Env` overload, loads no ARISE code or model, and still
reports exactly one 14-byte direct allocation: `malloc` ->
`libonnxruntime.so.1+0x1415fc7` -> vendor offsets through
`+0x3bf58c` -> `Ort::Env::Env` -> standalone `main`. The Time-Series dynamic
C-ABI lifecycle (`create -> backend -> two model handles -> real inference ->
free output -> unload -> destroy -> dlclose`) reports the identical 14-byte
allocation and vendor offsets; it adds only expected ARISE `ONNXEngine` and
`TimeSeriesBackend` constructor frames after `Ort::Env`. It contains no
ARISE-owned allocation stack and no extra model/session/tensor/output leak.

No LSan suppression, ignorelist, test disablement, expected-exit rule, or
"known third-party leak" pass exception is used. The sanitizer run remains
truthfully non-zero because of this formally documented third-party binary
limitation; it is not represented as clean.

## Anomaly Detection confirmation

The 1.29.0 limitation was rechecked after implementing the real Anomaly
Detection C-ABI path. The exact command was:

```sh
ASAN_OPTIONS='detect_leaks=1:halt_on_error=0:fast_unwind_on_malloc=0:symbolize=1' \
LSAN_OPTIONS='fast_unwind_on_malloc=0:verbosity=0' \
./build-lsan-ort129/tests/arise_anomaly_test \
  --gtest_filter='AnomalyPluginTest.DynamicCAbiRoutesModelsAndReturnsOwnedRealScores'
```

This test dynamically loads the plugin, creates the ONNX backend, loads two
explicit handles for the actual `jena-isolation-forest.onnx` model, performs
real scoring, verifies and frees all three C-ABI outputs (`label`, `scores`,
`score_samples`), unloads both handles, destroys the backend and plugin, and
calls `dlclose`. Its functional assertions passed in 211,875 ms under ASan.
LSan then reported exactly one direct 14-byte allocation at the same vendor
offset `libonnxruntime.so.1+0x1415fc7`, same runtime build ID
`9dc172d7cc94579defbfc0e5b5948211230ee96b`, and the same vendor-only stack as
the standalone `--default-env` program. The ARISE path contributes only
`Ort::Env -> ONNXEngine -> AnomalyBackend` caller frames; it contains no
ARISE-owned output, model-handle, session, tensor, allocator, or temporary
buffer allocation in the reported stack.

## Reinforcement Learning confirmation

The final RL dynamic C-ABI test was run with the same sanitizer environment:

```sh
./build-lsan-ort129/tests/arise_rl_test \
  --gtest_filter='RLPolicyPluginTest.DynamicCAbiRoutesHandlesAndReturnsOwnedRealActions'
```

It dynamically loads the plugin, loads two explicit handles for the actual
Go1 PPO ONNX policy, performs real policy inference, validates/frees the
malloc-owned action buffer, unloads both handles, destroys the backend and
plugin, and calls `dlclose`. Functional assertions passed in 1,866 ms. The
only LSan report is one direct 14-byte allocation at the same 1.29.0 vendor
offset `libonnxruntime.so.1+0x1415fc7` and build ID
`9dc172d7cc94579defbfc0e5b5948211230ee96b` as the no-ARISE standalone
`Ort::Env` reproducer. The test stack adds only
`Ort::Env -> ONNXEngine -> RLBackend` caller frames; it contains no
ARISE-owned action, model, session, tensor, allocator, or temporary-buffer
leak.

## Robotics Workload Abstraction confirmation

The Robotics plugin has no ONNX Runtime, model, or ROS 2 backend by design, so
its dynamic C-ABI ownership test has a clean, directly applicable LSan result:

```sh
ctest --test-dir build-lsan-ort129 \
  -R 'RoboticsWorkloadTest.DynamicCAbiHasOwnedProfileOutputsAndNoPretendModelBackend' \
  --output-on-failure -V
```

`build-lsan-ort129` was configured with
`-fsanitize=address,leak -fno-omit-frame-pointer -g`. The test dynamically
loads `arise_plugin_robotics.so`, creates and initializes the plugin, obtains
and frees six heap-owned key/value QoS profile entries, frees metric, graph,
and resource allocations, proves that backend/model/inference calls correctly
return unavailable, destroys the plugin, and calls `dlclose`. It passed with
**zero LeakSanitizer reports**. No suppression, ignorelist, expected-exit
rule, or test exception was used.

## Sensor Fusion confirmation

The Sensor Fusion dynamic C-ABI test was also run in the same
`-fsanitize=address,leak -fno-omit-frame-pointer -g` build:

```sh
ctest --test-dir build-lsan-ort129 \
  -R 'SensorFusionTest.DynamicCAbiRoutesConfigHandlesAndTransfersOwnedOutputs' \
  --output-on-failure -V
```

That test `dlopen`s the plugin, creates the real `WeightedFusionCPU` backend,
loads two canonical weighted-fusion configuration handles, computes and frees
all three C-ABI outputs per handle, unloads both handles, destroys backend and
plugin, then calls `dlclose`. An initial sanitizer execution exposed an
ARISE-owned stack-use-after-return: the scalar output shape pointed at a local
array in `arise_plugin_backend_infer`. The code now uses static-lifetime ABI
metadata, and the final dynamic run passes with **zero ASan/LSan reports**.
No sanitizer suppression, ignorelist, expected-exit rule, or exception was
introduced.
