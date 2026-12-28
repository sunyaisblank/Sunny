# Sunny score pipeline

One queue that takes a file or folder (PDF, page images, MusicXML, `.mxl`, MIDI) to one of: accepted and ready to
ingest, waiting for review, or a recorded refusal. Nothing is dropped silently: every file gets exactly one outcome,
every page a class and a place, and the run stops with an error if the counts do not match.

**No scan is accepted automatically.** A machine reading of a printed page is often wrong, including bars that
look consistent.

## Set up

    uv sync

The reading engines are separate programs that you install yourself. Both are AGPL-3.0: this project runs them by
command and contains none of their code.

- [homr](https://github.com/liebharc/homr) reads every printed page. It needs a GPU to be quick.
- [Audiveris](https://github.com/Audiveris/audiveris) is an optional second reader, used on piano pages only.

Name them in a settings file (`--config`). `{input}` is a private copy of one page, `{outdir}` an empty folder.

```json
{
  "engines": {
    "homr": {"command": ["<path to homr>", "{input}"], "timeout": 900},
    "audiveris": {"command": ["<path to Audiveris>", "-batch", "-transcribe", "-export", "-output", "{outdir}", "--", "{input}"]}
  },
  "sunny": {"command": ["<path to sunny-mcp>"], "workspace": "<path to a workspace file>"}
}
```

## Source and rights records

Put `sources.json` beside the files (or pass `--sources`). `files` is keyed by path relative to the folder;
`defaults` applies to all.

```json
{"files": {"sonata.pdf": {
  "composer": {"name": "…", "born": 1750, "died": 1820, "basis": "where the dates come from"},
  "edition": {"description": "publisher and year, or the file's origin", "rights": "public_domain",
              "basis": "why"},
  "work": {"title": "…", "opus": "…", "instrumentation": "Piano", "year_composed": 1790},
  "source": "where the file was obtained"
}}}
```

- A composer must have died in or before 1955 (`died`, or `died_by` where only an upper bound is known).
- Rights that may be used: `public_domain`, `cc0`, `cc_by`, `cc_by_sa`, `cc_by_nc`, `cc_by_nc_sa`, `own_work`,
  `permission`. Anything unknown is not ingested. A known bar is refused.
- Other fields: `password`; `notation` (`handwritten` or `other`, so that it is not read); `movements`
  (`[{"title": "Allegro", "pages": [1, 4]}]`); `part_of`, `part`, `order` (join separate parts into one score).

The work folder holds private copies of the inputs, decrypted where a password was given. Passwords are not stored.

## Commands

    sunny-scores --work W --config C run FOLDER    queue and process; safe to repeat or interrupt
    sunny-scores --work W status                   every file, its pages and outcome
    sunny-scores --work W review                   review page on http://127.0.0.1:8765/
    sunny-scores --work W --config C ingest        send accepted items to sunny-mcp (--dry-run writes the batches)

The review page shows the original page beside the rendered reading, doubtful bars first. There you can download
or replace the MusicXML, accept or reject, record rights, correct a page's class or turn a page (then `run`
again). A decision records who, when and the hash of the score. Changing the score withdraws the acceptance.

## Stages

1. **Admit**: hash, duplicates, damaged PDFs repaired where possible, encrypted, empty, wrong extension,
   multi-page TIFF.
2. **Classify** each page: printed, uncertain, handwritten, other notation, text, blank; vector or scan; resolution.
3. **Prepare**: turn upright, split two facing pages, level (2.5° and over), cut scanner edges, stretch faint pages.
   Each step is recorded so that a bar maps back to a place on the original page.
4. **Group**: pages joined in order; a text page starts a new item; parts joined where bar counts agree.
5. **Read**: at most 3 attempts per page, one engine at a time, success judged by the file written.
   A page that gave nothing is not tried again by itself; to read it afresh, turn it by 0° on the review page.
6. **Check** and repair: bar lengths, keys, range, clefs, bar counts. Keys are flagged, never changed. The engine's
   own output is kept beside the repaired one with a list of changes.
7. **Decide**. 8. **Ingest** in `ingest_batch` requests under 4 MiB; a tag `sp:<hash>` stops repeats.

Outcomes: `ACCEPTED`, `REVIEW`, `UNREADABLE`, `REFUSED`, `DUPLICATE`. Bar states `consistent`, `repaired` and
`doubtful` only order the review; none means correct. Results are keyed by the input's hash, the tool version and
the settings; changing settings reads again and leaves earlier decisions behind.

## Limits, as measured

Measured on 28 December 2026 with homr 1.0.0 and Audiveris 5.11.0.

**Reading.** Through the finished command: 13 excerpt pages, exact bars 171 of 535 as read and 179 repaired
(note recall .665, .698); 24 other pages, 355 of 725 as read and 365 repaired (.802, .824). The earlier figures
without the pipeline were 169 and 177, and 352 and 364. All 37 pages have now been used for tuning, so these
show that the pipeline loses nothing, not how it will do on new music. One of the 13 was first classed handwritten
and left unread; its figure is with a reviewer's correction of the class. No page had every bar right in the
earlier held-out run.

**Page classes** (held-out: 204 pages from documents not used to set thresholds):

| true class | printed | uncertain | handwritten | other notation | text or blank |
|---|---|---|---|---|---|
| printed (132) | 119 | 11 | 2 | 0 | 0 |
| text, cover (32) | 0 | 0 | 0 | 1 | 31 |
| blank (7) | 0 | 0 | 0 | 0 | 7 |
| handwritten (18) | 6 | 6 | 2 | 2 | 2 |
| old notation: mensural, tablature (7) | 3 | 1 | 2 | 1 | 0 |

- **Handwriting cannot be told from print reliably.** Of 18 held-out handwritten pages, 6 were read with no
  warning, 6 read with "may be handwritten", and only 6 left unread. Some printed pages are wrongly left unread.
  Declare `notation` in the source record when you know it, and correct the class on the review page.
- Mensural notation is mostly not recognised. Neumes without staff lines and faint photographs of open books can
  be classed as text: check the "set aside" pages.
- Labels were made by one reader from thumbnails.

**Orientation** (upright printed pages turned by us): 130 of 132 held-out pages kept upright; found again after a
turn of 90° 124, 180° 109, 270° 125 of 132. Of 528 trials, 13 were wrong without an "uncertain" flag. The held-out figures were seen once while this rule was being set, so they are not strictly blind.

**Grouping.** Movements are not detected inside a run of music pages: name them in the source record. An item is
only split at a text page. Separate parts are joined by equal bar counts, which does not prove the bars line up.

**Not done.** No removal of stains or bleed-through, no staff-size scaling, no hairline deskew (under 2.5°), no
profile refresh after ingestion. A turned or split page is re-rendered, not rotated losslessly.

**Ingestion.** Tried against a real `sunny-mcp` with eleven engraved MusicXML scores and one MIDI file: ten stored, two
refused by Sunny with a reason (parts that differ in key or time signature), and a second run stored nothing new.
No reviewed scan has been sent yet. A work over 4 MiB as one request line cannot be sent.

## Tests

    uv run pytest

All fixtures are generated; no third-party scores are in the tree.
