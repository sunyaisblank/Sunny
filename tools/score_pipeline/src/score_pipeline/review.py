"""The review page: original page beside the rendered reading, doubtful bars first. Loopback only.

Titles, file names and everything read from a file are untrusted: all of it is escaped, the page runs
no script, and pictures are served as images.
"""

from __future__ import annotations

import email.parser
import email.policy
import html
import io
import os
import secrets
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

from . import hold, mxml, pages

MAX_UPLOAD = 32 * 1024 * 1024
PER_PAGE = 100
CSP = (
    "default-src 'none'; img-src 'self'; style-src 'self'; form-action 'self'; base-uri 'none'; "
    "frame-ancestors 'none'"
)
STYLE = b"""
body{font:14px/1.4 system-ui,sans-serif;margin:1em;color:#111;background:#fff}
table{border-collapse:collapse}td,th{border:1px solid #bbb;padding:2px 6px;text-align:left;vertical-align:top}
.two{display:grid;grid-template-columns:1fr 1fr;gap:1em;align-items:start}
.scan{position:relative}.scan img,.render img{width:100%;border:1px solid #999}
.scan svg{position:absolute;left:0;top:0;width:100%;height:100%}
.scan rect{fill:none;stroke-width:2;vector-effect:non-scaling-stroke}
rect.doubtful{stroke:#c00}rect.repaired{stroke:#c70}
tr.doubtful td:first-child{background:#fdd}tr.repaired td:first-child{background:#fe8}
form{margin:.5em 0;padding:.5em;border:1px solid #ccc}
"""


def esc(value) -> str:
    return html.escape(str(value), quote=True)


class Review:
    def __init__(self, pipeline):
        self.pipeline = pipeline
        self.token = secrets.token_urlsafe(24)
        self.lock = threading.Lock()
        self.report = pipeline.evaluate()

    # ---------------------------------------------------------------- pages
    def index(self, number: int = 0, only: str = "") -> str:
        units, files = self.report["units"], self.report["files"]
        order = dict(REVIEW=0, UNREADABLE=1, REFUSED=2, ACCEPTED=3)
        chosen = sorted(
            ((uid, u) for uid, u in units.items() if not only or u["outcome"] == only),
            key=lambda kv: (order.get(kv[1]["outcome"], 9), kv[1]["title"]),
        )
        total = len(chosen)
        span = slice(number * PER_PAGE, (number + 1) * PER_PAGE)
        rows = "".join(
            f"<tr><td>{esc(u['outcome'])}</td><td><a href='/unit/{uid}'>{esc(u['title'])}</a></td>"
            f"<td>{esc(u['reason'])}</td><td>{u['counts']['doubtful']}</td><td>{u['counts']['repaired']}</td></tr>"
            for uid, u in chosen[span]
        )
        listed = "".join(
            f"<tr><td>{esc(f['rel'])}</td><td>{esc(f['outcome'])}</td><td>{esc(f['reason'])}</td>"
            f"<td>{f['page_count']}</td><td>{self._page_list(f)}</td></tr>"
            for _, f in sorted(files.items())[span]
        )
        skipped = "".join(
            f"<li>{esc(k.rsplit('/', 1)[-1])}: {esc(v)}</li>"
            for k, v in sorted(self.report["not_queued"].items())
        )
        pages_in_all = max(1, -(-max(total, len(files)) // PER_PAGE))
        turn = " ".join(
            f"<a href='/queue/{n}{'/' + only if only else ''}'>{label}</a>"
            for n, label in ((number - 1, "previous"), (number + 1, "next"))
            if 0 <= n < pages_in_all
        )
        counts = self.report["totals"]["item_outcomes"]
        shown = " | ".join(
            f"<a href='/queue/0/{o}'>{o} {counts[o]}</a>" for o in order if counts.get(o)
        )
        head = (
            f"<p><a href='/'>all {len(units)}</a> | {shown}<br>page {number + 1} of "
            f"{pages_in_all} {turn}</p>"
        )
        return (
            f"<h1>Review queue</h1>{head}<table><tr><th>Outcome</th><th>Item</th><th>Why</th><th>Doubtful bars</th>"
            f"<th>Repaired bars</th></tr>{rows}</table><h2>Every file</h2><table><tr><th>File</th><th>Outcome</th>"
            f"<th>Why</th><th>Pages</th><th>Each page</th></tr>{listed}</table><ul>{skipped}</ul>"
        )

    def _page_list(self, f) -> str:
        return "<br>".join(
            f"<a href='/page/{f['sha']}/{r['page']}'>{r['page']}{esc(r['half'])}</a> {esc(r['cls'])}"
            + (f" (systems {esc(r['seg'])})" if r.get("seg") else "")
            for r in f["pages"]
        )

    def unit(self, uid) -> str:
        u = self.report["units"][uid]
        out = [
            f"<p><a href='/'>Queue</a></p><h1>{esc(u['title'])}</h1>",
            f"<p><b>{esc(u['outcome'])}</b>: {esc(u['reason'])}</p>",
            "<p>Bar states only order the review. A bar with no flag is <b>not</b> thereby right: "
            "check every bar against the page.</p>",
            "<ul>" + "".join(f"<li>{esc(t)}</li>" for t in u["flags"]) + "</ul>",
        ]
        aside = [
            f"{r['page']}{r['half']} ({r['cls']})"
            for f in self.report["files"].values()
            if f["sha"] in u["files"]
            for r in f["pages"]
            if str(r["disposition"]).startswith("set aside")
        ]
        if aside:
            out.append(f"<p>Pages set aside as not music, check them: {esc(', '.join(aside))}</p>")
        record = u["record"]
        out.append(
            f"<p>Rights: {esc(u['rights'][0])} {esc(u['rights'][1])}<br>Source record: {esc(record)}</p>"
        )
        pictures = []
        for sha, index, half, _ in u["spans"]:
            marks = "".join(
                f"<rect class='{esc(b['state'])}' x='{b['region'][0] * 1000:.1f}' y='{b['region'][1] * 1000:.1f}' "
                f"width='{(b['region'][2] - b['region'][0]) * 1000:.1f}' "
                f"height='{(b['region'][3] - b['region'][1]) * 1000:.1f}'><title>bar {b['bar']}</title></rect>"
                for b in u["bars"]
                if b.get("region")
                and (b["file"], b["page"], b["half"]) == (sha, index + 1, half)
                and b["state"] != "consistent"
            )
            pictures.append(
                f"<h3 id='p{sha[:8]}-{index + 1}{half}'>Page {index + 1}{esc(half)}</h3><div class='scan'>"
                f"<img alt='original page' src='/img/{sha}/{index + 1}.png'>"
                f"<svg viewBox='0 0 1000 1000' preserveAspectRatio='none'>{marks}</svg></div>"
                + self._boundary_forms(uid, sha, index, half)
            )
        count = self.rendered_pages(uid)
        renders = "".join(
            f"<img alt='reading, page {n}' src='/svg/{uid}/{n}.svg'>" for n in range(1, count + 1)
        )
        out.append(
            f"<div class='two'><div>{''.join(pictures)}</div><div class='render'><h3>Reading</h3>"
            f"{renders or '<p>No reading is claimed.</p>'}</div></div>"
        )
        rank = dict(doubtful=0, repaired=1, consistent=2)
        rows = []
        for b in sorted(
            u["bars"], key=lambda b: (rank[b["state"]], b.get("second") is True, b["bar"])
        ):
            where = (
                f"<a href='#p{b['file'][:8]}-{b['page']}{b['half']}'>page {b['page']}{esc(b['half'])}</a>"
                if b.get("page")
                else ""
            )
            second = {
                True: "second reader read the same",
                False: "second reader differs",
                None: "",
            }[b.get("second")]
            rows.append(
                f"<tr class='{b['state']}'><td>{b['bar']} {b['state']}</td><td>{where}</td><td>"
                + "<br>".join(esc(t) for t in b["notes"] + b.get("checks", []))
                + f"</td><td>{second}</td></tr>"
            )
        out.append("<h2>Bars, doubtful first</h2><table>" + "".join(rows) + "</table>")
        if u["sha"]:
            ext = "mid" if u["format"] == "midi" and not u["replaced"] else "musicxml"
            out.append(f"<p><a href='/reading/{uid}.{ext}'>Download the score</a></p>")
        out.append(self._forms(uid, u))
        return "".join(out)

    def _boundary_forms(self, uid, sha, index, half) -> str:
        """Say for each system of a page whether a movement begins there, to add, move or remove one."""
        from .common import read_json

        page = read_json(self.pipeline.object_dir(sha) / "pages" / f"{index + 1:04d}.json") or {}
        count = next(
            (len(p.get("systems", [])) for p in page.get("parts", []) if p["half"] == half), 0
        )
        if not count:
            return ""
        options = "".join(f"<option>{n + 1}</option>" for n in range(count))
        return (
            "<form method='post' action='/decide' enctype='multipart/form-data'>"
            f"<input type='hidden' name='token' value='{self.token}'>"
            f"<input type='hidden' name='unit' value='{uid}'>"
            "<input type='hidden' name='action' value='boundary'>"
            f"<input type='hidden' name='file_sha' value='{sha}'>"
            f"<input type='hidden' name='page' value='{index + 1}'>"
            f"<input type='hidden' name='half' value='{esc(half)}'>"
            "Your name <input name='reviewer' required maxlength='100'> "
            f"System <select name='system'>{options}</select> from the top "
            "<select name='on'><option value='yes'>begins a movement</option>"
            "<option value='no'>continues the one before</option></select> "
            "<button>Record</button> (then run the queue again)</form>"
        )

    def _forms(self, uid, u) -> str:
        head = (
            f"<form method='post' action='/decide' enctype='multipart/form-data'>"
            f"<input type='hidden' name='token' value='{self.token}'>"
            f"<input type='hidden' name='unit' value='{uid}'>"
            f"<input type='hidden' name='sha' value='{u['sha'] or ''}'>"
            "Your name <input name='reviewer' required maxlength='100'> "
        )
        out = []
        if u.get("blocked"):
            out.append(f"<p><b>{esc(u['blocked'])}</b></p>")
            if u["sha"] and hold.may_state(u.get("held")):
                out.append(head + self._in_step_fields(u["held"]) + "</form>")
        elif u["sha"]:
            out.append(
                head + "<input type='hidden' name='action' value='accept'>"
                "<label><input type='checkbox' name='checked' required> I have checked this score against "
                "its source</label> <button>Accept</button></form>"
            )
        out.append(
            head
            + "<input type='hidden' name='action' value='reject'>Reason <input name='note' required> "
            "<button>Reject</button></form>"
        )
        out.append(
            head + "<input type='hidden' name='action' value='replace'>Corrected MusicXML "
            "<input type='file' name='file' accept='.musicxml,.xml,.mxl' required> "
            + ("Bars that are rests <input name='rests' size='60'> " if u.get("held") else "")
            + "<button>Replace</button></form>"
        )
        for sha in u["files"]:
            out.append(
                head + "<input type='hidden' name='action' value='rights'>"
                f"<input type='hidden' name='file_sha' value='{sha}'><br>"
                "Composer <input name='composer'> died <input name='died' size='5'> basis "
                "<input name='composer_basis'><br>Edition <input name='edition'> rights <select name='rights'>"
                + "".join(
                    f"<option>{esc(r)}</option>"
                    for r in ["unknown", *self.pipeline.cfg["rights_allowed"], "in_copyright"]
                )
                + "</select> basis <input name='rights_basis'> <button>Record rights</button></form>"
            )
            out.append(
                head + "<input type='hidden' name='action' value='page_class'>"
                f"<input type='hidden' name='file_sha' value='{sha}'>Page <input name='page' size='4' required> "
                "half <select name='half'><option value=''>whole</option><option>a</option><option>b</option>"
                "</select> is <select name='class'>"
                + "".join(f"<option>{c}</option>" for c in pages.CLASSES)
                + "</select> <button>Set page class</button> (then run the queue again)</form>"
            )
            out.append(
                head + "<input type='hidden' name='action' value='turn'>"
                f"<input type='hidden' name='file_sha' value='{sha}'>Turn page "
                "<input name='page' size='4' required> of the source by <select name='degrees'>"
                "<option>180</option><option>90</option><option>270</option><option>0</option></select> "
                "degrees clockwise <button>Turn</button> (then run the queue again)</form>"
            )
        return "".join(out)

    @staticmethod
    def _in_step_fields(held) -> str:
        """One box for each stretch that was not joined, all of which must be ticked."""
        boxes = "".join(
            f"<br><label><input type='checkbox' name='stretch{n}' required> {esc(text)}</label>"
            for n, text in enumerate(held["stretches"])
        )
        return (
            "<input type='hidden' name='action' value='in_step'><br>I have checked each of these "
            "stretches against the parts; the parts are in step there and nothing needs changing:"
            f"{boxes}<br><button>State as checked</button>"
        )

    def toolkit(self, uid):
        import verovio

        data = self.pipeline.store.path("readings", uid + ".musicxml")
        u = self.report["units"][uid]
        if not u["sha"] or not data.exists() or (u["format"] == "midi" and not u["replaced"]):
            return None
        verovio.enableLog(verovio.LOG_OFF)
        # the resource path is per thread in Verovio, and requests are served on their own threads
        tk = verovio.toolkit(False)
        tk.setResourcePath(os.path.join(os.path.dirname(verovio.__file__), "data"))
        tk.setOptions(
            {
                "pageWidth": 2100,
                "pageHeight": 2970,
                "scale": 40,
                "mnumInterval": 1,
                "adjustPageHeight": True,
                "footer": "none",
                "header": "none",
            }
        )
        return tk if tk.loadData(data.read_text(encoding="utf-8")) else None

    def rendered_pages(self, uid) -> int:
        tk = self.toolkit(uid)
        return tk.getPageCount() if tk else 0

    def image(self, sha, number) -> bytes | None:
        """A page of an admitted file, as the source shows it."""
        if not any(f["sha"] == sha for f in self.report["files"].values()):
            return None
        folder = self.pipeline.object_dir(sha)
        from .common import read_json

        info = read_json(folder / "admit.json") or {}
        if not 1 <= number <= info.get("pages", 0):
            return None
        grey, _ = pages.render(folder, info, number - 1, 1200)
        from PIL import Image

        out = io.BytesIO()
        Image.fromarray(grey).save(out, "PNG")
        return out.getvalue()

    # ---------------------------------------------------------------- decisions
    def decide(self, fields: dict, upload: bytes | None) -> str:
        if not secrets.compare_digest(fields.get("token", ""), self.token):
            raise PermissionError("this form is out of date: reload the page")
        uid, action, who = (
            fields.get("unit", ""),
            fields.get("action", ""),
            fields.get("reviewer", ""),
        )
        unit = self.report["units"].get(uid)
        if unit is None:
            raise ValueError("no such item")
        store = self.pipeline.store
        if action == "accept":
            if not unit["sha"] or fields.get("sha") != unit["sha"]:
                raise ValueError(
                    "the score changed since this page was shown: reload and check it again"
                )
            if unit.get("blocked"):
                raise ValueError(unit["blocked"])
            store.record("accept", who, unit=uid, sha=unit["sha"])
        elif action == "in_step":
            held = unit.get("held")
            if not unit["sha"] or fields.get("sha") != unit["sha"]:
                raise ValueError(
                    "the score changed since this page was shown: reload and check it again"
                )
            if not hold.may_state(held):
                raise ValueError(
                    "no statement can stand here: bars were put in or pages were not read"
                )
            if not all(fields.get(f"stretch{n}") for n in range(len(held["stretches"]))):
                raise ValueError("every stretch listed must be ticked as checked")
            store.record("in_step", who, unit=uid, sha=unit["sha"], stretches=held["stretches"])
        elif action == "reject":
            store.record("reject", who, unit=uid, note=fields.get("note", "")[:500])
        elif action == "replace":
            if not upload:
                raise ValueError("no file was chosen")
            data = mxml.dump(mxml.parse(upload))
            if not who.strip():
                raise ValueError("a decision needs the name of the person making it")
            rests = fields.get("rests", "")[:20000]
            sha = store.keep_replacement(uid, data)
            store.record("replace", who, unit=uid, sha=sha, rests=rests)
        elif action in ("rights", "page_class", "turn", "boundary"):
            sha = fields.get("file_sha", "")
            if sha not in unit["files"]:
                raise ValueError("no such file")
            if action == "turn":
                if fields.get("degrees") not in ("0", "90", "180", "270"):
                    raise ValueError("unknown angle")
                store.record(
                    "turn",
                    who,
                    sha=sha,
                    page=int(fields["page"]) - 1,
                    degrees=int(fields["degrees"]),
                )
            elif action == "boundary":
                if fields.get("half") not in ("", "a", "b") or fields.get("on") not in (
                    "yes",
                    "no",
                ):
                    raise ValueError("unknown boundary")
                page, system = int(fields["page"]) - 1, int(fields["system"]) - 1
                if page < 0 or system < 0:
                    raise ValueError("pages and systems are counted from 1")
                store.record(
                    "boundary",
                    who,
                    sha=sha,
                    page=page,
                    half=fields["half"],
                    system=system,
                    on=fields["on"] == "yes",
                )
            elif action == "rights":
                store.record("rights", who, sha=sha, record=rights_from(fields))
            else:
                if fields.get("class") not in pages.CLASSES or fields.get("half") not in (
                    "",
                    "a",
                    "b",
                ):
                    raise ValueError("unknown page class")
                store.record(
                    "page_class",
                    who,
                    sha=sha,
                    page=int(fields["page"]) - 1,
                    half=fields["half"],
                    **{"class": fields["class"]},
                )
        else:
            raise ValueError("unknown action")
        changed = set(unit["files"])
        self.report = self.pipeline.evaluate(dirty=changed, write=False)
        return "/unit/" + uid if uid in self.report["units"] else "/"


def rights_from(fields) -> dict:
    composer = {
        k: v
        for k, v in (
            ("name", fields.get("composer", "").strip()),
            ("basis", fields.get("composer_basis", "").strip()),
        )
        if v
    }
    if fields.get("died", "").strip():
        composer["died"] = int(fields["died"])
    edition = {
        k: v
        for k, v in (
            ("description", fields.get("edition", "").strip()),
            ("basis", fields.get("rights_basis", "").strip()),
        )
        if v
    }
    if fields.get("rights", "unknown") != "unknown":
        edition["rights"] = fields["rights"]
    return dict(composer=composer, edition=edition)


def parse_form(content_type: str, body: bytes) -> tuple[dict, bytes | None]:
    fields, upload = {}, None
    if content_type.startswith("multipart/form-data"):
        message = email.parser.BytesParser(policy=email.policy.HTTP).parsebytes(
            b"Content-Type: " + content_type.encode("latin-1") + b"\r\n\r\n" + body
        )
        for part in message.iter_parts():
            name = part.get_param("name", header="content-disposition")
            data = part.get_payload(decode=True) or b""
            if name == "file":
                upload = data
            elif name:
                fields[name] = data.decode("utf-8", errors="replace")
    else:
        fields = {k: v[0] for k, v in parse_qs(body.decode("utf-8", errors="replace")).items()}
    return fields, upload


def server(pipeline, port: int = 8765) -> ThreadingHTTPServer:
    review = Review(pipeline)

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def _local(self) -> bool:
            # a web page elsewhere must not reach this server through a rebound name
            port_now = self.server.server_address[1]
            return self.headers.get("Host") in (f"127.0.0.1:{port_now}", f"localhost:{port_now}")

        def _send(self, status, body: bytes, kind="text/html; charset=utf-8", extra=()):
            self.send_response(status)
            headers = [
                ("Content-Type", kind),
                ("Content-Length", str(len(body))),
                ("Content-Security-Policy", CSP),
                ("X-Content-Type-Options", "nosniff"),
                ("Referrer-Policy", "no-referrer"),
                ("Cache-Control", "no-store"),
                *extra,
            ]
            for k, v in headers:
                self.send_header(k, v)
            self.end_headers()
            self.wfile.write(body)

        def _page(self, content, status=200):
            self._send(
                status,
                (
                    "<!doctype html><meta charset='utf-8'><title>Score review</title>"
                    "<link rel='stylesheet' href='/style.css'>" + content
                ).encode("utf-8", "replace"),
            )

        def do_GET(self):
            if not self._local():
                return self._page("<p>Refused.</p>", 403)
            path = urlsplit(self.path).path.strip("/").split("/")
            try:
                with review.lock:
                    self._get(path)
            except (KeyError, ValueError, IndexError, FileNotFoundError):
                self._page("<p>Not found.</p>", 404)

        def _get(self, path):
            if path == [""]:
                return self._page(review.index())
            if len(path) in (2, 3) and path[0] == "queue":
                return self._page(review.index(max(0, int(path[1])), *path[2:]))
            if path == ["style.css"]:
                return self._send(200, STYLE, "text/css")
            if len(path) == 2 and path[0] == "unit":
                return self._page(review.unit(path[1]))
            if len(path) == 3 and path[0] == "page":
                return self._page(
                    f"<p><a href='/'>Queue</a></p><img alt='page' src='/img/{esc(path[1])}/"
                    f"{int(path[2])}.png'>"
                )
            if len(path) == 3 and path[0] == "img":
                data = review.image(path[1], int(path[2].removesuffix(".png")))
                if data:
                    return self._send(200, data, "image/png")
            if len(path) == 3 and path[0] == "svg" and path[1] in review.report["units"]:
                tk = review.toolkit(path[1])
                number = int(path[2].removesuffix(".svg"))
                if tk and 1 <= number <= tk.getPageCount():
                    return self._send(200, tk.renderToSVG(number).encode(), "image/svg+xml")
            if len(path) == 2 and path[0] == "reading":
                uid, _, ext = path[1].partition(".")
                if uid in review.report["units"] and ext in ("mid", "musicxml"):
                    data = review.pipeline.store.path("readings", path[1]).read_bytes()
                    return self._send(
                        200,
                        data,
                        "application/octet-stream",
                        [("Content-Disposition", f'attachment; filename="{uid}.{ext}"')],
                    )
            self._page("<p>Not found.</p>", 404)

        def do_POST(self):
            length = int(self.headers.get("Content-Length") or 0)
            if (
                not self._local()
                or urlsplit(self.path).path != "/decide"
                or not 0 < length <= MAX_UPLOAD
            ):
                return self._page("<p>Refused.</p>", 403)
            fields, upload = parse_form(
                self.headers.get("Content-Type", ""), self.rfile.read(length)
            )
            try:
                with review.lock:
                    target = review.decide(fields, upload)
            except (ValueError, KeyError, PermissionError) as e:
                return self._page(f"<p>Not recorded: {esc(e)}</p><p><a href='/'>Queue</a></p>", 400)
            self._send(303, b"", extra=[("Location", target)])

    http = ThreadingHTTPServer(("127.0.0.1", port), Handler)
    http.review = review
    return http
