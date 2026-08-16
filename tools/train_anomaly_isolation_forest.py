#!/usr/bin/env python3
"""Train ARISE's small numerical anomaly model from Jena Climate observations.

This is an offline build-time provenance tool.  It does not run in ARISE and
is deliberately deterministic: the checked-in ONNX artifact is regenerated
from the TensorFlow-published archive identified in the model-evidence doc.
"""

from __future__ import annotations

import argparse
import csv
import hashlib
import json
import sys
import zipfile
from pathlib import Path

import numpy as np
import onnx
import onnxruntime as ort
import sklearn
import skl2onnx
from sklearn.ensemble import IsolationForest
from skl2onnx import to_onnx


COLUMNS = (
    "p (mbar)",
    "T (degC)",
    "Tdew (degC)",
    "rh (%)",
    "VPmax (mbar)",
    "VPact (mbar)",
    "rho (g/m**3)",
)
SEED = 20260815
TRAINING_ROWS = 50_000


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def load_observations(archive: Path) -> np.ndarray:
    with zipfile.ZipFile(archive) as container:
        csv_name = next(name for name in container.namelist() if name.endswith(".csv"))
        with container.open(csv_name, "r") as source:
            reader = csv.DictReader(line.decode("utf-8") for line in source)
            rows = []
            for row in reader:
                values = [float(row[column]) for column in COLUMNS]
                if np.isfinite(values).all():
                    rows.append(values)
                if len(rows) == TRAINING_ROWS:
                    break
    if len(rows) != TRAINING_ROWS:
        raise RuntimeError(f"expected {TRAINING_ROWS} finite observations, got {len(rows)}")
    return np.asarray(rows, dtype=np.float32)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--jena-archive", required=True, type=Path)
    parser.add_argument("--output-dir", required=True, type=Path)
    arguments = parser.parse_args()

    observations = load_observations(arguments.jena_archive)
    model = IsolationForest(
        n_estimators=128,
        max_samples=256,
        contamination=0.01,
        random_state=SEED,
        n_jobs=1,
    ).fit(observations)

    # score_samples adds the continuous real-valued isolation score in addition
    # to the model's -1/1 anomaly decision.  The output schema is subsequently
    # checked, not assumed.
    exported = to_onnx(
        model,
        observations[:1],
        target_opset={"": 15, "ai.onnx.ml": 3},
        options={id(model): {"score_samples": True}},
    )
    # skl2onnx 1.20 leaves score_samples with an omitted tensor shape even
    # though its graph produces [batch, 1].  Declare the model's real output
    # shape before serializing so the artifact passes the ONNX checker.
    for output in exported.graph.output:
        tensor_type = output.type.tensor_type
        if not tensor_type.HasField("shape"):
            tensor_type.shape.dim.add().dim_param = "batch"
            tensor_type.shape.dim.add().dim_value = 1
    onnx.checker.check_model(exported)

    arguments.output_dir.mkdir(parents=True, exist_ok=True)
    model_path = arguments.output_dir / "jena-isolation-forest.onnx"
    metadata_path = arguments.output_dir / "jena-isolation-forest.onnx.json"
    onnx.save_model(exported, model_path)

    session = ort.InferenceSession(str(model_path), providers=["CPUExecutionProvider"])
    input_name = session.get_inputs()[0].name
    outputs = session.run(None, {input_name: observations[:1]})
    if not outputs or any(not np.isfinite(np.asarray(value)).all() for value in outputs if np.issubdtype(np.asarray(value).dtype, np.floating)):
        raise RuntimeError("exported ONNX model did not produce finite validation output")

    metadata = {
        "artifact": model_path.name,
        "archive_sha256": sha256(arguments.jena_archive),
        "feature_columns": list(COLUMNS),
        "model": "sklearn.ensemble.IsolationForest",
        "n_estimators": 128,
        "max_samples": 256,
        "contamination": 0.01,
        "random_seed": SEED,
        "training_rows": TRAINING_ROWS,
        "training_status": "fit from the first 50,000 finite 10-minute Jena Climate observations",
        "versions": {
            "onnx": onnx.__version__,
            "onnxruntime_validation": ort.__version__,
            "scikit_learn": sklearn.__version__,
            "skl2onnx": skl2onnx.__version__,
        },
        "onnx_contract": {
            "input": {"name": input_name, "shape": ["batch", 7], "type": "float32"},
            "outputs": [
                {"name": output.name, "shape": [dimension if dimension else "batch" for dimension in output.shape], "type": output.type}
                for output in session.get_outputs()
            ],
        },
    }
    metadata_path.write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(metadata, indent=2))
    print(f"model_sha256={sha256(model_path)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
