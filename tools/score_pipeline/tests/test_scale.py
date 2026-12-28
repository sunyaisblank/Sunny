"""A long queue: only what changed is worked out again, and a passing engine fault is retried."""

import fixtures
from conftest import items, one
from score_pipeline.pipeline import Pipeline
from score_pipeline.review import Review


def with_engine(env, mode):
    env.cfg["engines"]["homr"] = env.engine.spec(mode)
    env.cfg["retry_wait"] = 0


def failures(env) -> int:
    return len(env.engine.script.with_name("failures").read_text())


def test_a_passing_engine_fault_is_retried_in_the_same_run(env):
    with_engine(env, "no_memory_twice")
    env.put("a.pdf", fixtures.pdf_bytes(fixtures.printed()))
    report = env.run()
    assert failures(env) == 2
    assert items(report, "a.pdf")[0]["read_state"] == "ok"


def test_retries_are_bounded(env):
    with_engine(env, "no_memory")
    env.put("a.pdf", fixtures.pdf_bytes(fixtures.printed()))
    report = env.run()
    assert one(report, "a.pdf")["outcome"] == "UNREADABLE"
    assert failures(env) == env.cfg["transient_retries"] + 1
    env.run()
    assert failures(env) == env.cfg["transient_retries"] + 1


def test_an_unchanged_queue_is_not_worked_out_again(env, monkeypatch):
    env.put("a.musicxml", fixtures.musicxml())
    env.put("b.pdf", fixtures.pdf_bytes(fixtures.printed()))
    first = env.run()
    pipeline = env.pipeline()
    worked = []
    monkeypatch.setattr(Pipeline, "_file_units", lambda self, sha, *a: worked.append(sha))
    again = pipeline.evaluate()
    assert worked == []
    assert again["units"] == first["units"]


def test_a_decision_reworks_only_its_file_and_keeps_the_rules(env, monkeypatch):
    env.put("a.pdf", fixtures.pdf_bytes(fixtures.printed()))
    env.put("b.pdf", fixtures.pdf_bytes(fixtures.printed(seed=2)))
    report = env.run()
    review = Review(env.pipeline())
    uid = one(report, "a.pdf")["units"][0]
    worked = []
    real = Pipeline._file_units

    def watched(self, sha, *a):
        worked.append(sha)
        return real(self, sha, *a)

    monkeypatch.setattr(Pipeline, "_file_units", watched)
    fields = dict(token=review.token, unit=uid, action="accept", reviewer="test, not a person")
    fields["sha"] = review.report["units"][uid]["sha"]
    review.decide(fields, None)
    assert worked == [one(report, "a.pdf")["sha"]]
    assert review.report["units"][uid]["outcome"] == "ACCEPTED"
    other = one(report, "b.pdf")["units"][0]
    assert review.report["units"][other]["outcome"] == "REVIEW"
    # and a fresh process reaches the same from what is stored
    assert env.pipeline().evaluate()["units"] == review.report["units"]


def test_a_record_added_by_another_process_is_seen(env):
    env.put("a.pdf", fixtures.pdf_bytes(fixtures.printed()))
    report = env.run()
    pipeline = env.pipeline()
    pipeline.evaluate()
    uid = one(report, "a.pdf")["units"][0]
    env.pipeline().store.record("reject", "test, not a person", unit=uid, note="x")
    assert pipeline.evaluate()["units"][uid]["outcome"] == "REFUSED"
