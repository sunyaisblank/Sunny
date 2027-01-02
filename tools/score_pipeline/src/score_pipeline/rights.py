"""Source records and the rights gate. Unknown means not ingested."""

from __future__ import annotations


def check(record: dict | None, cfg) -> tuple[str, str]:
    """('ok' | 'unknown' | 'refused', reason).

    A record is {"composer": {"name", "died" or "died_by", "basis"},
                 "edition": {"description", "rights", "basis"}, ...}.
    `died_by` is a year the composer is shown to have died by, where the exact year is not known.
    """
    record = record or {}
    composer = record.get("composer") or {}
    edition = record.get("edition") or {}
    missing = []
    year = composer.get("died", composer.get("died_by"))
    if not _text(composer.get("name")):
        missing.append("composer name")
    if not isinstance(year, int) or isinstance(year, bool) or not 0 < year < 3000:
        missing.append("composer's year of death")
    if not _text(composer.get("basis")):
        missing.append("basis for the composer's dates")
    status = str(edition.get("rights") or "").strip().lower()
    if not _text(edition.get("description")):
        missing.append("edition or file description")
    if status in ("", "unknown"):
        missing.append("edition or file rights")
    if not _text(edition.get("basis")):
        missing.append("basis for the edition or file rights")
    # A known bar refuses even when other facts are missing.
    cutoff = cfg["composer_cutoff_year"]
    if isinstance(composer.get("died"), int) and composer["died"] > cutoff:
        return "refused", f"composer died {composer['died']}, after the cut-off of {cutoff}"
    if status not in ("", "unknown") and status not in cfg["rights_allowed"]:
        return "refused", f"edition or file rights '{status[:40]}' do not permit use"
    if year is not None and isinstance(year, int) and year > cutoff:
        missing.append(f"proof that the composer died in or before {cutoff}")
    if missing:
        return "unknown", "rights not established: " + ", ".join(missing)
    return "ok", ""


def _text(value) -> bool:
    return isinstance(value, str) and bool(value.strip())


def merge(*records) -> dict:
    """Later records add to and override earlier ones, one level deep."""
    out: dict = {}
    for r in records:
        for k, v in (r or {}).items():
            if isinstance(v, dict) and isinstance(out.get(k), dict):
                out[k] = {**out[k], **v}
            else:
                out[k] = v
    return out


def source_description(record: dict, content_sha: str, confidence: str) -> str:
    composer, edition = record.get("composer", {}), record.get("edition", {})
    when = composer.get("died") or f"by {composer.get('died_by')}"
    parts = [
        edition.get("description", ""),
        f"rights: {edition.get('rights')} ({edition.get('basis')})",
        f"composer died {when} ({composer.get('basis')})",
        f"obtained: {record.get('source')}" if record.get("source") else "",
        f"sha256: {content_sha}",
        f"confidence: {confidence}",
    ]
    return "; ".join(p for p in parts if p)
