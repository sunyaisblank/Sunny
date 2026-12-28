"""Optional trained judgement of a page's class and which way up it goes.

The model is a file the user names: a small JSON card beside an ONNX file, with the file's hash, the
temperature and the thresholds chosen on calibration pages. Without it the rules in pages.py are used.
It favours review: a page is only called printed, set aside or left unread when the model is sure.
"""

from __future__ import annotations

import hashlib
import json
from functools import lru_cache
from pathlib import Path

import cv2
import numpy as np

KINDS = ("printed", "other", "text", "blank")


class ModelProblem(RuntimeError):
    pass


def fit(grey: np.ndarray, size: int) -> np.ndarray:
    """The page shrunk into a square, padded with the page's middle grey. As in training."""
    h, w = grey.shape
    s = size / max(h, w)
    small = cv2.resize(
        grey, (max(1, round(w * s)), max(1, round(h * s))), interpolation=cv2.INTER_AREA
    )
    out = np.full((size, size), int(np.median(small)), np.uint8)
    y, x = (size - small.shape[0]) // 2, (size - small.shape[1]) // 2
    out[y : y + small.shape[0], x : x + small.shape[1]] = small
    return out


def softmax(v: np.ndarray) -> np.ndarray:
    e = np.exp(v - v.max())
    return e / e.sum()


class PageModel:
    def __init__(self, card: Path):
        try:
            import onnxruntime
        except ImportError as e:
            raise ModelProblem("a page model is set but onnxruntime is not installed") from e
        try:
            self.card = json.loads(Path(card).read_text(encoding="utf-8"))
            data = (Path(card).parent / self.card["file"]).read_bytes()
            limits = self.card["thresholds"]
            numbers = [self.card["size"], self.card["temperature"]]
            numbers += [limits[k] for k in ("printed", "aside", "other", "turn")]
            if not all(isinstance(v, (int, float)) and v > 0 for v in numbers):
                raise ValueError("its size, temperature and thresholds must be positive numbers")
        except KeyError as e:
            raise ModelProblem(f"the page model card does not state {e}") from e
        except (OSError, ValueError, TypeError) as e:
            raise ModelProblem(f"the page model card could not be read: {e}") from e
        if hashlib.sha256(data).hexdigest() != self.card["sha256"]:
            raise ModelProblem("the page model file does not match the hash on its card")
        options = onnxruntime.SessionOptions()
        options.intra_op_num_threads = 2
        self.session = onnxruntime.InferenceSession(
            data, options, providers=["CPUExecutionProvider"]
        )

    def _run(self, grey):
        x = fit(grey, self.card["size"]).astype(np.float32)[None, None] / 255
        cls, rot = self.session.run(None, {self.session.get_inputs()[0].name: x})
        return cls[0], rot[0]

    def classes(self, grey) -> np.ndarray:
        """Probabilities of KINDS for an upright page."""
        return softmax(self._run(grey)[0] / self.card["temperature"])

    def orientation(self, grey) -> tuple[int, bool]:
        """Degrees to turn clockwise (0, 90, 180, 270) and whether that is uncertain."""
        p = softmax(self._run(grey)[1])
        k = int(p.argmax())  # the page arrives turned k quarter turns clockwise
        return (-90 * k) % 360, bool(p[k] < self.card["thresholds"]["turn"])

    def judge(self, grey) -> tuple[str, dict]:
        p = self.classes(grey)
        return decide(p, self.card["thresholds"]), {
            k: round(float(v), 4) for k, v in zip(KINDS, p, strict=True)
        }


def decide(p, thresholds: dict) -> str:
    """printed_music, other_notation, text, blank or, when not sure enough, uncertain_music."""
    if p[0] >= thresholds["printed"]:
        return "printed_music"
    k = int(np.argmax(p))
    if k in (2, 3) and p[k] >= thresholds["aside"]:
        return KINDS[k]
    if k == 1 and p[k] >= thresholds["other"]:
        return "other_notation"
    return "uncertain_music"


@lru_cache(maxsize=2)
def load(card: str) -> PageModel:
    return PageModel(Path(card))
