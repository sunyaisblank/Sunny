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

**Page model (optional).** No model ships with this tool; without one, pages are judged by rule. To use one:

1. `uv sync --extra model` (adds ONNX Runtime; it runs on the CPU).
2. Put the model's ONNX file and its JSON card in one folder, outside the work folder. The card names the file, its
   SHA-256, the input size, the temperature and the thresholds.
3. Set `"page_model": "<path to the card>"` in the settings file.

A card or file that does not match stops the run. A changed card reads pages again.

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

## Part books

Give each part file the same `part_of`, its `part` name and its `order` in the sources file. The parts become one
score, cut into stretches at marks that every part shows at a barline: repeats, double and final bars, changes of
time or key, rehearsal marks and words. A mark that could be either of two in another part is not used.

**A joined stretch is a proposal which a person must check.** It has been measured wrong (see Limits).

A stretch is **joined** only if no part has an unread page in it, every part has the same number of bars there, no
two parts show the same mark a few bars apart, no part fits the harmony of the others better when moved by one
or two bars, and no part's line had to be rebuilt when its page was read (a staff read as two, or bar lines cut
again), because bars there may be split or missing however well the counts agree. From a scan, a stretch with a
sounding part in fewer than four comparable bars is not joined either.
Every other stretch is listed for a person with each part's pages and bars, the parts with fewer bars
are padded with empty bars, and the bars are marked `doubtful`. A rest written once is counted as the bars it
stands for and listed as inferred. Without any mark in common, the whole piece is one stretch. Joined means that
nothing was found against it, not that it is right: a person still reviews every scan.

**Held from the corpus.** No score with a bar holding neither a note nor a rest is accepted, whatever was recorded
before. A set with any stretch not joined is not accepted as read either. The usual way out is the review page:
correct the score against the parts and upload it (**Replace**). A file with the same notes as the reading is not a
correction. Where empty bars were put in, every silent bar of the corrected file must be a written rest and be
stated: the refusal gives the list to paste into **Bars that are rests**.

A stretch can be left unjoined although nothing in it is wrong. Where no bar was put in and every page of every
part was read, the review page lists the unjoined stretches, each with a box. Ticking every box and choosing
**State as checked** records who checked which stretches (`in_step` in the ledger), for exactly the score shown:
a changed score needs a new statement. The score can then be accepted in the usual way. Saving or uploading the
file again states nothing. Where bars were put in or a page was not read, no statement is offered or counted.
Joined stretches are not offered as excerpts of their own.

## Stages

1. **Admit**: hash, duplicates, damaged PDFs repaired where possible, encrypted, empty, wrong extension,
   multi-page TIFF.
2. **Classify** each page: printed, uncertain, handwritten, other notation, text, blank; vector or scan; resolution.
3. **Prepare**: turn upright (see below), split two facing pages, level (2.5° and over), cut scanner edges, stretch faint pages.
   Faintness is judged from ink against paper, the stretch never darkens paper, and a page with too little ink to
   judge is left as it is. Light-on-dark scans are not inverted.
   Each step is recorded so that a bar maps back to a place on the original page.
   With a page model, the turn comes from both the model and the rule (which weighs the staves). The rule's turn is
   taken unless the rule is in doubt and the model is sure. Without five-line staves only a sure model turns a page.
   The page is flagged when the two differ or when neither is sure.
4. **Group**: pages joined in order; a text page starts a new item, as does a movement start that the source record
   or a reviewer names. Separate parts are joined stretch by stretch (see Part books).
5. **Read**: at most 3 attempts per page, one engine at a time, success judged by the file written.
   A read lost to a passing fault (graphics memory) is tried again after a wait, a set number of times. Any other
   page that gave nothing is not; to read it afresh, turn it by 0° on the review page.
6. **Check** and repair: bar lengths, keys, range, clefs, bar counts. Keys are flagged, never changed. The engine's
   own output is kept beside the repaired one with a list of changes. A bar whose notes do not move is written back
   element by element; in a changed bar, directions, harmonies, clef changes and other elements stay with the note
   they stood before, or at their time, and anything that cannot is named in the list.
   A whole-bar rest is set to the bar's length without being listed: it means the whole bar whatever its duration
   says. A voice holding notes that sound together gets no rhythm change; its bar is `doubtful`.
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

**With a trained page model** (optional; see Set up; none ships with this tool). One scoring of a sealed set of
documents not used in training or choosing, by the rules above and by one model:

| | rules | model |
|---|---|---|
| balanced error over printed, handwritten or old, text, blank | .332 | .053 |
| handwritten or old notation read without a warning | 22 of 122 | 0 of 122 |
| printed pages left unread | 19 of 269 | 1 of 269 |
| wrong turns not flagged | 100 of 391 | 1 of 391 |

The difference in balanced error was .278 (95% .235 to .321), and .274 (.230 to .318) without documents whose title
also occurs in training. The model **warns on about 40% of printed pages** as unsure (46 of 119 and 43 of 111 on two
other sets), far more than the rules. Zero in 122 does not show a rate under 2%. The rules' figures in this table come
from that set, not from the one in the table above.

**Orientation**, measured on 2 January 2027 on **development** pages: the 164 pages of the five part sets below, each
turned in software. These five editions of one publisher are not a sample of scans in general.

| page arrives turned | rule alone | page model alone | both, as now decided | flagged |
|---|---|---|---|---|
| not at all | 164 | 89 | 164 | 75 |
| 90° | 164 | 143 | 164 | 24 |
| 180° | 139 | 122 | 139 | 64 |
| 270° | 164 | 94 | 164 | 70 |

Every wrong page was flagged. The model adds nothing to the rule on these pages and causes most of the flags. An
earlier decision, which took an unsure "upright" from the model without asking the rule, righted 113 of the turned-over
pages. The "wrong turns" in the table of sealed figures above are the model's alone, not this decision's.

**Movements are not split automatically.** A score is split only where the source record names movements or a
reviewer records a start. A fitted score over the page layout lists places that may be one. On 19 printed works not
used to build it (26 movement starts, about the first 18 pages of music each), 24 of 28 suggestions were right (86%,
95% by work 76–96%) and 24 of 26 starts were found (92%, 80–100%). One reader labelled the starts and also made the
second count of seven of the works. Those figures are for pages measured as scanned. The package prepares a page
first; on the 46 works the score was fitted on, that changed one of 98 suggestions. Automatic splitting returns only if a sealed test shows at least 90% precision at the lower 95% limit.

**Systems.** Staves are grouped into systems by the lines and braces between them. On 82 printed pages not used to
build the rule, 321 of 356 systems had the right number of staves (90%, 95% 83–96%) and 70 pages were right
throughout. One rater counted the systems; a second count of 54 pages by the same rater changed one system. Most errors are pages where a line down the margin joins every system, and large orchestral scores.

**Parts.** A joined stretch is a proposal which a person must check. Agreement of marks is evidence that bars line
up, not proof.

- **Unseen sets** (3 January 2027; five quartet part sets chosen by a written rule, run once with the code of that
  day): 364 of 3,099 reference bars were correctly joined, and 1 of 23 joined stretches was wrong (one part a bar
  off for two bars; exact one-sided 95% upper limit 19% per stretch). The target of no wrong join was missed.
- **Since then** a stretch holding a line that had to be rebuilt is refused. The rule was written knowing that
  error, so no figure below can confirm it. All ten sets are now development material: on the five that chose the
  settings (Beethoven Op. 18 Nos. 2-6) 1,449 of 4,094 bars are correctly joined, on the other five 364 of 3,099.
  The automatic comparison flags five joined stretches; on the scans each showed the same bar of the music in all
  parts.
- **Why so little is joined.** One part gains or loses bars at 227 places in the ten sets, and one such place
  refuses its whole stretch. 6,544 of 7,193 bars were read as one bar in every part; no method tried can say
  reliably which of them stand together near an error. Aligning the parts bar by bar on their content joined bars
  wrongly at every strictness on the development sets.
- **Cancelling errors are mostly missed.** In pairs put into the reference parts of the ten works (a bar split or
  repeated, another merged or lost, in the same part), the join refused 79 of 240 when 1 bar apart, 33 when 2,
  51 when 5, 110 when 10, 174 when 20 and 199 when 30. These made-up errors carry no reading doubts, so the
  rebuilt-line rule cannot act on them.

**Queue size.** 10,000 ready-made files with 1,000 decisions, on a desktop PC: first run 385 s, `status` with nothing
changed 16 s, review page start 12 s, one decision 0.5 s.

**Not done.** Stain and bleed-through removal, staff-size scaling and hairline deskew (under 2.5°) are not used.
On 20 stained scans, with no references, only bars that add up could be counted: flattening the paper took them from
71% to 76%, mostly on one page (without it, 1.6 points); scaling and deskew showed no clear change. That does not
show better notes. No profile refresh after ingestion. A turned or split page is re-rendered, not rotated
losslessly.

**Ingestion.** Tried against a real `sunny-mcp` with eleven engraved MusicXML scores and one MIDI file: ten stored, two
refused by Sunny with a reason (parts that differ in key or time signature), and a second run stored nothing new.
One two-page song scan has gone the whole way (read, corrected, accepted and ingested into a scratch workspace),
with an automated test as the recorded reviewer: no person checked it. Against an independent transcription it had
575 of 576 notes right before correction. The missing note was hidden by such a gap; a bar with a voice silent for part of it and no rest written is `doubtful`; this marks 122 of about 1,300 development
bars. A work over 4 MiB as one request line cannot be sent.

## Tests

    uv run pytest

All fixtures are generated; no third-party scores are in the tree.
