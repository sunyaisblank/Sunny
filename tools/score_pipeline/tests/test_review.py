import re
import threading
import urllib.error
import urllib.parse
import urllib.request

import pytest

import fixtures as fx
from conftest import one
from score_pipeline import review

NASTY = "<img src=x onerror=alert(1)>"


@pytest.fixture
def web(env):
    env.put("s.pdf", fx.pdf_bytes(fx.printed()), dict(fx.RECORD, work={"title": NASTY}))
    env.run()
    http = review.server(env.pipeline(), 0)
    threading.Thread(target=http.serve_forever, daemon=True).start()
    yield env, http, f"http://127.0.0.1:{http.server_address[1]}"
    http.shutdown()


def get(url, **headers):
    return urllib.request.urlopen(urllib.request.Request(url, headers=headers)).read()


def post(base, **fields):
    data = urllib.parse.urlencode(fields).encode()
    return urllib.request.urlopen(urllib.request.Request(base + "/decide", data)).read()


def test_loopback_only_escaped_and_scriptless(web):
    env, http, base = web
    assert http.server_address[0] == "127.0.0.1"
    (uid,) = http.review.report["units"]
    for url in (base + "/", f"{base}/unit/{uid}"):
        text = get(url).decode()
        assert NASTY not in text and "&lt;img" in text and "<script" not in text
    sha = one(http.review.report, "s.pdf")["sha"]
    assert get(f"{base}/img/{sha}/1.png").startswith(b"\x89PNG")
    assert get(f"{base}/svg/{uid}/1.svg").startswith(b"<svg")
    with pytest.raises(urllib.error.HTTPError) as e:
        get(base + "/", Host="attacker.example")
    assert e.value.code == 403
    for bad in ("/img/../../x/1.png", "/reading/../decisions.jsonl", "/unit/nothing"):
        with pytest.raises(urllib.error.HTTPError):
            get(base + bad)


def test_acceptance_needs_the_token_the_name_and_the_version_seen(web):
    env, http, base = web
    (uid,) = http.review.report["units"]
    text = get(f"{base}/unit/{uid}").decode()
    token = re.search(r"name='token' value='([^']+)'", text).group(1)
    sha = re.search(r"name='sha' value='([^']+)'", text).group(1)
    for wrong in (
        dict(token="x", sha=sha, reviewer="R"),
        dict(token=token, sha="0" * 64, reviewer="R"),
        dict(token=token, sha=sha, reviewer=""),
    ):
        with pytest.raises(urllib.error.HTTPError):
            post(base, unit=uid, action="accept", **wrong)
    assert env.pipeline().evaluate()["units"][uid]["outcome"] == "REVIEW"
    post(base, unit=uid, action="accept", token=token, sha=sha, reviewer="A Reviewer")
    assert env.pipeline().evaluate()["units"][uid]["outcome"] == "ACCEPTED"


def test_replacement_upload(web):
    env, http, base = web
    (uid,) = http.review.report["units"]
    boundary = "x" * 20
    fields = dict(token=http.review.token, unit=uid, action="replace", reviewer="R")
    body = b"".join(
        f'--{boundary}\r\nContent-Disposition: form-data; name="{k}"\r\n\r\n{v}\r\n'.encode()
        for k, v in fields.items()
    )
    body += (
        (
            f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="c.musicxml"\r\n'
            "Content-Type: application/xml\r\n\r\n"
        ).encode()
        + fx.musicxml(step="A")
        + f"\r\n--{boundary}--\r\n".encode()
    )
    urllib.request.urlopen(
        urllib.request.Request(
            base + "/decide", body, {"Content-Type": f"multipart/form-data; boundary={boundary}"}
        )
    ).read()
    unit = env.pipeline().evaluate()["units"][uid]
    assert unit["replaced"] and unit["outcome"] == "REVIEW"
