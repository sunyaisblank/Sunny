import json

import numpy as np
import pytest

import fixtures
from score_pipeline import page_model, pages
from score_pipeline.config import Config

SURE = {"printed": 0.95, "aside": 0.9, "other": 0.9, "turn": 0.9}


def test_only_a_sure_judgement_leaves_review():
    assert page_model.decide([0.96, 0.02, 0.01, 0.01], SURE) == "printed_music"
    assert page_model.decide([0.90, 0.05, 0.03, 0.02], SURE) == "uncertain_music"
    assert page_model.decide([0.02, 0.95, 0.02, 0.01], SURE) == "other_notation"
    assert page_model.decide([0.05, 0.80, 0.10, 0.05], SURE) == "uncertain_music"
    assert page_model.decide([0.01, 0.02, 0.95, 0.02], SURE) == "text"
    assert page_model.decide([0.01, 0.01, 0.01, 0.97], SURE) == "blank"
    assert page_model.decide([0.30, 0.10, 0.55, 0.05], SURE) == "uncertain_music"


def test_page_is_fitted_into_a_square():
    out = page_model.fit(np.full((200, 100), 200, np.uint8), 64)
    assert out.shape == (64, 64)
    assert set(np.unique(out)) == {200}


def test_the_model_decides_the_class_and_the_rule_is_kept():
    class Fake:
        def judge(self, grey):
            return "other_notation", {"other": 0.99}

    result = {"class": "handwritten", "reasons": ["by rule"]}
    pages._judge(Fake(), None, result)
    assert result["class"] == "handwritten" and result["rule_class"] == "handwritten"
    result = {"class": "printed_music", "reasons": []}
    pages._judge(Fake(), None, result)
    assert result["class"] == "other_notation" and result["reasons"]


def test_another_model_reads_again(tmp_path):
    card = tmp_path / "card.json"
    cfg = Config.load()
    none = cfg.key()
    cfg["page_model"] = str(card)
    card.write_text('{"sha256": "a"}', encoding="utf-8")
    first = cfg.key()
    card.write_text('{"sha256": "b"}', encoding="utf-8")
    assert len({none, first, cfg.key()}) == 3


@pytest.mark.parametrize("missing", ["file", "size", "temperature", "thresholds", "other"])
def test_a_card_that_lacks_a_value_stops_the_run(tmp_path, missing):
    pytest.importorskip("onnxruntime")
    (tmp_path / "m.onnx").write_bytes(b"model")
    card = {"file": "m.onnx", "sha256": "", "size": 448, "temperature": 1.0, "thresholds": SURE}
    card = {k: v for k, v in card.items() if k != missing}
    if missing == "other":
        card["thresholds"] = {k: v for k, v in SURE.items() if k != missing}
    path = tmp_path / "card.json"
    path.write_text(json.dumps(card), encoding="utf-8")
    with pytest.raises(page_model.ModelProblem, match=f"does not state '{missing}'"):
        page_model.PageModel(path)


class Turning:
    """A model that gives one answer for every page: by default, turn it over."""

    def __init__(self, unsure, degrees=180):
        self.unsure, self.degrees = unsure, degrees

    def orientation(self, grey):
        return self.degrees, self.unsure


@pytest.mark.parametrize("unsure", [True, False])
def test_a_doubted_turn_of_an_upright_page_of_music_is_not_taken(unsure):
    grey = np.array(fixtures.printed())
    degrees, flagged = pages._model_turn(Turning(unsure), grey, pages.binary(grey))
    assert (degrees, flagged) == (0, True)


def test_a_sure_turn_is_taken_where_there_are_no_staves_to_speak_against_it():
    grey = np.array(fixtures.text())
    assert pages._model_turn(Turning(False), grey, pages.binary(grey)) == (180, False)


def test_a_sure_turn_is_taken_when_the_staves_agree():
    grey = np.array(fixtures.printed().rotate(180))
    assert pages._model_turn(Turning(False), grey, pages.binary(grey)) == (180, False)


@pytest.mark.parametrize("unsure", [True, False])
def test_the_rule_is_consulted_when_the_model_says_upright(unsure):
    grey = np.array(fixtures.printed().rotate(180))
    assert pages._model_turn(Turning(unsure, 0), grey, pages.binary(grey)) == (180, True)


@pytest.mark.parametrize(
    "rule, model, unsure, expected",
    [
        # the rule is sure of itself: it stands, and a model that differs leaves a flag
        ((180, False), 0, True, (180, True)),
        ((0, False), 180, False, (0, True)),
        ((180, False), 180, True, (180, False)),
        # the rule is in doubt: only a sure model moves the page
        ((0, True), 180, False, (180, True)),
        ((180, True), 0, False, (0, True)),
        ((0, True), 180, True, (0, True)),
        ((180, True), 0, True, (180, True)),
        ((0, True), 0, False, (0, False)),
        # agreement of two doubtful answers stays doubtful
        ((180, True), 180, True, (180, True)),
    ],
)
def test_the_turn_taken_from_the_two_sources(monkeypatch, rule, model, unsure, expected):
    grey = np.array(fixtures.printed())  # a page with staves
    monkeypatch.setattr(pages, "orientation", lambda ink: rule)
    assert pages._model_turn(Turning(unsure, model), grey, pages.binary(grey)) == expected


def test_without_staves_an_unsure_model_turns_nothing():
    grey = np.array(fixtures.text())
    assert pages._model_turn(Turning(True), grey, pages.binary(grey)) == (0, True)
