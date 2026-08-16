# Phase-2 model and runtime evidence

## TTS

The TTS reference plugin uses the host's offline **eSpeak NG** runtime through
its C API (`libespeak-ng.so.1`).  It synthesizes real PCM samples on CPU; it is
not presented as a neural TTS model.  `en` is a runtime-provided voice ID, so
there is no separately supplied model-weight file to checksum.  The C ABI
returns owned `Float32` PCM and requires `arise_plugin_free_output`.

The only implemented degradation lever is `INCREASE_SPEECH_RATE`.  It calls
eSpeak's speech-rate parameter and is verified by a reduced generated PCM byte
count; `RESTORE_NOMINAL` restores 175 words per minute.

## NLP

`models/nlp/distilbert-sst2-int8.onnx` is the 67,537,148-byte int8 ONNX export
of `onnx-community/distilbert-base-uncased-finetuned-sst-2-english-ONNX`,
downloaded from its `onnx/model_int8.onnx` artifact.  The paired
`models/nlp/vocab.txt` comes from the DistilBERT base tokenizer vocabulary.

The plugin uses the supplied model path through `resolve_model_file`, which
canonicalizes a regular file and rejects traversal-bearing model IDs.  It
tokenizes UTF-8 ABI input into `input_ids` and `attention_mask` int64 tensors.
The real acceptance sentence is `this movie is wonderful and inspiring`; the
model's positive logit must exceed its negative logit.

`TRUNCATE_MAX_SEQ_LEN` reduces the actual model input from 128 to 32 tokens;
`RESTORE_NOMINAL` returns it to 128.  The focused test records both measured
wall time and output change, then requires deterministic recovery.

## Time-Series

`models/timeseries/granite-patchtst-int8.onnx` is the 773,922-byte int8 ONNX
artifact from `onnx-community/granite-timeseries-patchtst`, downloaded from
its `onnx/model_int8.onnx` artifact. Its SHA-256 is
`3e267583dc9f9ec68d04307154e610f0cfd8e7abd375920c441e8f22c5292aee`.

ONNX checker validates it as **IR v10**, opset **ai.onnx v11**, with 321 nodes
including `DynamicQuantizeLinear` and `MatMulInteger`. The actual metadata
contract is Float32 `past_values [batch_size, sequence_length, 7]` to Float32
`prediction_outputs [batch_size, 96, 7]`; ARISE deliberately admits the
deployment contract `[1, 512, 7] -> [1, 96, 7]` rather than inventing a shorter
history or horizon.

`tests/fixtures/timeseries_jena_climate_512x7.csv` is a 512-row observed
seven-channel trace derived from TensorFlow's published Jena Climate
2009–2016 archive. The fixture records its source URL, upstream archive
SHA-256 (`63d757501e92284a7de7cdbef0337f03b24e13ead7ac2b5b8c86a18d8e38ba5b`),
source columns, and its own SHA-256
(`8748dea7f5a673e0df2c3257d5b35048a9d260907f54416ed5c30fb8d6845584`).

The plugin resolves the supplied model through `resolve_model_file`, checks
the loaded ONNX metadata before accepting a handle, and passes the actual
Float32 tensor to `ONNXEngine`. Its C ABI returns a malloc-owned Float32
forecast through `arise_plugin_free_output`; the immutable output shape is
borrowed static metadata. The only safe degradation lever is
`REDUCE_INFERENCE_FREQUENCY`: it rate-limits real model admission without
changing the model's required dimensions. `RESTORE_NOMINAL` immediately
removes that interval.

## Anomaly Detection

`models/anomaly/jena-isolation-forest.onnx` is a 1,131,120-byte ONNX
`sklearn.ensemble.IsolationForest` artifact. Its SHA-256 is
`624018dece8d393e19492fa5caccc3897728fbfb907042db9412d422cc683182`.
It was deterministically trained by
`tools/train_anomaly_isolation_forest.py` (script SHA-256
`303e9e25da384dbe0de8991f13d2eb1a979c2cacddc3d9961c090f10e6cacab4`)
from the first 50,000 finite, 10-minute rows of TensorFlow's published Jena
Climate archive. The source archive URL and SHA-256 are the same as the
Time-Series fixture above:
`https://storage.googleapis.com/tensorflow/tf-keras-datasets/jena_climate_2009_2016.csv.zip`,
`63d757501e92284a7de7cdbef0337f03b24e13ead7ac2b5b8c86a18d8e38ba5b`.

The deterministic training/export tool used scikit-learn 1.5.2, skl2onnx
1.20.0, ONNX 1.16.2, and ONNX Runtime 1.27.0 for export validation. It fits
128 trees with `max_samples=256`, `contamination=0.01`, and random seed
20260815. `onnx.checker` validates the final artifact as IR v8 with
`ai.onnx` opset 15 and `ai.onnx.ml` opset 3; it contains 3,466 real inference
nodes including `TreeEnsembleRegressor`.

Its inspected inference contract is Float32 `X [batch, 7]` to Int64
`label [batch, 1]`, Float32 `scores [batch, 1]`, and Float32
`score_samples [batch, 1]`. `scores` is the Isolation Forest decision margin:
the documented model threshold is zero, so negative labels/margins denote an
anomaly and positive margins denote an inlier. The plugin deliberately admits
the single-observation deployment shape `[1, 7]` and returns all three actual
model outputs through the C ABI with independently malloc-owned data buffers.

`tests/fixtures/anomaly_jena_climate_vectors.csv` (SHA-256
`f5d0a825398e30a239e749ac95a8e3a572f0ab5667d1efadecf4dd665ff70be3`)
contains three held-out, measured Jena Climate vectors. The test requires a
real cold observation from 27 January 2010 to have label -1 and decision
margin about -0.0495325, while two held-out inliers have positive margins.
This validates an actual model decision on representative observations, not
random or hardcoded output data.

The supported degradation action is `REDUCE_INFERENCE_FREQUENCY`. The model
has one validated feature contract and one trained tier, so ARISE safely
reduces only the admission rate; it never changes feature count or invents a
smaller forest. `RESTORE_NOMINAL` clears the interval immediately.

## Reinforcement Learning

`models/rl/go1-velocity-ppo.onnx` is the 765,313-byte ONNX export of the
pretrained Unitree Go1 velocity policy from
`robomotic/mjlab-policies`, Apache-2.0, repository revision
`f277ca88cd8defb034d38cf0dab658de2b1f4950`, task `go1_velocity`, run
`2026-04-27_13-40-37`. Its SHA-256 is
`72db4c1eaaf1d7e3f1a756a6bb0d81916d34656ce902aed71abcf0a9ddca56af`.
The upstream run card identifies it as a PPO policy at final iteration 9999;
ARISE performs inference only and does not train, fine-tune, or modify the
policy.

`onnx.checker` validates the artifact as PyTorch 2.9.0 output, ONNX IR v8,
`ai.onnx` opset 18, seven `Gemm`/`Elu` nodes. The inspected contract is
Float32 `obs [1, 48]` to Float32 `actions [1, 12]`. The ONNX metadata names
the state groups (`base_lin_vel`, `base_ang_vel`, `projected_gravity`,
`joint_pos`, `joint_vel`, `actions`, `command`), all 12 Go1 joints, their
documented default positions, and action scaling. The plugin checks that
loaded metadata exactly matches this deployed contract before admitting a
handle.

`tests/fixtures/rl_go1_velocity_states.csv` (SHA-256
`a7d65d51ce8541aaa93cfe32d25ac2f2b6941de8ecd35d681725d3763594fdfa`)
contains a source-derived standing Go1 simulation state under nominal forward
and reverse velocity commands. It is not a random vector and does not claim
robot hardware capture. The focused test requires the actual forward action
vector to begin `0.2982564` and end `-1.7286063`, and requires the action
vector to change by L2 > 0.5 when that representative locomotion command is
reversed.

The only safe QoS lever for this single validated policy is
`REDUCE_POLICY_FREQUENCY`: it rate-limits real action inference without
changing the 48-state or 12-action model contract. `RESTORE_NOMINAL` removes
the admission interval immediately.

## Robotics Workload Abstraction

The Robotics Workload Abstraction plugin is intentionally a **generic,
in-process workload representation**, not a ROS 2, rclcpp, DDS, robot-hardware,
or sensor-driver integration.  Its manifest accurately reports `None` as its
backend and publishes `ros2_integration=not_implemented` in every profile
snapshot.  It creates no node, topic, transport, queue, model, or model handle;
the null backend factory is an explicit ABI boundary rather than a fallback.

The owned C-ABI profile exposes node execution rate, effective sensor update
rate, sensor subsample factor, QoS reliability, and QoS depth.  The generic
actions mutate this represented state under a mutex: `REDUCE_NODE_RATE` changes
the declared node rate, `SUBSAMPLE_SENSOR_TOPICS` changes effective delivery
rate, and `LOWER_QOS_RELIABILITY_DEPTH` changes reliability and declared depth.
For the acceptance profile, 100 Hz becomes 25 Hz, 100 Hz sensor delivery becomes
50 Hz with a factor of two, and depth 10 becomes 2.  These are exact, measurable
profile effects; ARISE makes no claim that Phase 2 thereby changed an external
ROS process's CPU, network, or hardware behavior. `RESTORE_NOMINAL` restores
the 100 Hz/100 Hz/reliable/depth-10 profile.

## Sensor Fusion

`models/sensor_fusion/weighted_fusion_v1.json` is a versioned, 3-axis
weighted-fusion configuration (SHA-256
`12fcc2dcdc450f06f6733bbd3a91e7dc9f1743262f853930a7e0a8e4fba913a1`). It
specifies actual normalized source weights of 0.20 for `imu`, 0.30 for
`wheel_odometry`, and 0.50 for `gps`. The plugin resolves this regular file
through `resolve_model_file`—including the `ARISE_MODEL_DIR` fallback—and
rejects traversal-bearing identifiers, malformed configurations, a wrong
algorithm marker, a wrong state dimension, or non-positive weights.

The real CPU workload accepts two or three named Float32 `[1,3]` streams and
returns malloc-owned Float32 `[1,3]` `fused_state`, `[1,3]` normalized
`sensor_weights`, and `[1,1]` `innovation_rms`. It computes a weighted mean of
the currently present streams and a weighted RMS residual; it is not an ONNX,
placeholder, or hardcoded forecast. The fixture
`tests/fixtures/sensor_fusion_streams.csv` has SHA-256
`9d56f4d0e1af03a1ffd0a5eb859377025a1d485ba7f90163297222225f8a45b2`. For
its nominal inputs, the independently checkable result is
`[1.3, 2.6, 5.86]` with weights `[0.2, 0.3, 0.5]`; a deliberately noisy GPS
stream increases the measured innovation RMS. Missing GPS is handled as a
degraded two-stream case with renormalized `[0.4, 0.6, 0.0]` weights, whereas
one-stream, duplicate, unknown, malformed, or non-finite input fails.

`REDUCE_FUSION_FREQUENCY` is the safe degradation lever: it rate-limits actual
fusion admission without corrupting stream dimensions or configuration. The
focused measurement records 6/6 real fusions nominally and 1/6 at 2 Hz over a
120 ms request sequence; `RESTORE_NOMINAL` immediately admits the next real
fusion. The concurrent test performed 20,000 real fusions while validating
control-loop snapshots, with a maximum measured tick of 0.001273 ms and 140
KiB repeated-operation RSS growth.
