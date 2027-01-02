# Sunny Workspace Format

## 1. Envelope and identities

The `sunny-workspace` file version 3 persists the authored workspace. It holds the version-2
document described here, with one change: the corpus works stand in records of their own (§1.1).
Versions 1 and 2 are single documents; they still open, and the next save writes version 3.
Required fields of the document are `format`, `version`, `scores`, `timbre_profiles`, `mix_graphs`, `preset_library`, `corpus`,
`projects`, `namespace_history`, `counters`, and `native_realization`. Unknown envelope fields and
duplicate JSON fields are refused. Version 1 migrates through the same strict authored-state
reader and receives a fresh native workspace namespace. All versions require the complete
namespace history; it is not inferred from absent active documents.

The three document-store arrays contain `{id, document}` records. A positive wrapper ID equals
the embedded root ID; store IDs are unique within their store. Nested documents use the canonical
Score, Timbre, Mix, and Corpus codecs and their declared schema versions. Supported legacy child
versions migrate through those readers. The envelope does not duplicate musical algorithms or
freeze child schema constants. Saving verifies the actual textual codec round trip before I/O.

`preset_library` stores the shared preset codec. Preset identities are positive and unique,
descriptors satisfy the Timbre domain, and parameter-state values are finite. A preset's paths
are checked against the destination profile when loading that preset. Presets embedded in a
profile retain their local scope.

Each `projects` record stores `score_id`, `mix_graph_id`, `timbre_profile_ids`, `revision`,
`history_capacity`, and sorted unique positive `reserved_channel_ids`. The owning Score identity
also identifies the project. Membership is exclusive and exact cross-document Part correspondence,
typed references, and the shared-preset morph closure must validate. Channel reservations cover
represented channels and retain retired identities. Score's own schema persists reservations for
Events, Parts, Sections, Tuplets, and BeamGroups. Reservations admit unused holes below high
imported identities rather than reserving every smaller integer.

`namespace_history` has three arrays sorted by positive namespace identity: `scores`,
`mix_graphs`, and `projects`. Each Score record stores `score_id`, a positive `version_floor`,
and an `identities` object containing sorted unique positive `events`, `parts`, `sections`,
`tuplets`, and `beams` arrays. Each graph record stores `mix_graph_id` and sorted unique positive
`channel_ids`; each project record stores `score_id` and a positive `revision_floor`. An active
Score's version equals its floor, and its represented and retired typed identities equal its
history reservations. An active project's revision equals its floor and its Channel reservations
equal the graph history. Explicit outer reservations also survive migration of a legacy child
schema which cannot represent those reservations itself.

Inactive namespaces retain their histories without active documents or native object pointers.
An empty authored workspace can therefore retain every identity and publication floor already
exposed. Local typed reservations may contain `UINT64_MAX` while preserving unused smaller
holes. A maximum version or revision floor prevents a later activation which would require an
increment.

`counters` stores all existing document, preset, effect, bus, reference, composer, work, and
deployment-plan allocator high-water values. Global counters are positive and exceed represented
allocated identities, including inactive Score and graph namespace keys; an exhausted global
domain is reported without wrapping. Local effect,
Part, and bus identity duplication across different documents is permitted. Corpus structural
admission uses `blocks_corpus_load`; evidence-quality diagnostics alone do not prevent reload.

### 1.1 Version 3 file

The file is one JSON object with its records on their own lines:

```
{"format":"sunny-workspace","version":3,
<every other field except the works>,
"works":[
["1","<sha256 of the record>",<record>],
["7","<sha256 of the record>",<record>]
],
"digest":"<sha256>"}
```

The second line holds `scores`, `timbre_profiles`, `mix_graphs`, `preset_library`, `corpus`,
`projects`, `namespace_history`, `counters` and `native_realization`; `corpus` holds only
`schema_version` and `composers`. A record is one work in the compact Corpus codec, in ascending
ID order. Each thematic occurrence is an array of ten places: `bar`, beat numerator, beat
denominator, end bar, end beat numerator, end beat denominator (all three null without an end),
`part_id`, `voice_index` (or null), `transformation` and `key`. `thematic_material` is left out of
a record only when it is the same as `thematic_units`; otherwise it is stored as it is.

Every SHA-256 is lowercase hexadecimal. `digest` is the SHA-256 of these lines, each ended by a
newline: the SHA-256 of the second line's content as an object (with its braces), then
`<id> <sha256>` for each record in order. A reader refuses the file unless the fixed lines match
byte for byte, each record matches its hash and names the ID in front of it, IDs ascend, the
digest matches and nothing follows it. Duplicate fields and non-finite numbers are refused in the
second line and in every record, and unknown fields in the envelope. Sunny writes no unknown field;
one added inside a document or record with every hash made afresh is ignored. The second line takes at most 1 GiB and a record at
most 256 MiB. The hashes detect damage and incomplete edits; they are not a signature.

Records are hashed and decoded on several threads, at most one for each hardware thread. The error
reported is that of the first failing record. The restored corpus is then validated once as a whole.

## 2. Publication and import

Opening parses and validates a private owning candidate before replacing the authored stores.
The existing session `shared_ptr` objects remain stable, so handlers registered before open
continue to resolve the restored documents. Publication occurs under the server's serial request
boundary and uses nonthrowing swaps. A rejected input leaves documents, bindings, counters,
history, and deployment plans unchanged.

Open explicitly replaces authored workspace state. Import merges complete valid snapshots and
refuses store, composer, work, or shared-preset identity collisions; it never invents remapped
identities. Importing owned analysed works changes the comparison baseline for existing composers.
The import clears their signature patterns and does the equivalent for incoming composers when
the current workspace adds owned analyses. Run `detect_signature_patterns` again against the
combined corpus. Both operations preserve the current session's allocator high-water values. Saving,
opening, and importing collect active reservations and publication floors and merge them with
retained namespace history in a private candidate. Opening an older same-ID Score retains all
observed typed identities even if another workspace removed the Score in between. Reopening the
same Mix graph also retains observed Channel reservations, including when its owning Score changes.
Saving an empty active workspace persists inactive histories, so a later restart cannot erase
those reservations. The history maps publish in the same nonthrowing swap as the document stores.
Runtime undo/redo snapshots and deployment
plans are ephemeral and are cleared after successful open/import. Plan IDs never rewind, and Live
object identities and transport state are not deserialized.

Replacing or recovering an already encountered Score namespace publishes a version greater than
both the saved version and retained floor. A same-ID project likewise advances beyond both
revisions. A namespace restored only as inactive history counts as encountered for later activation.
Exhaustion rejects the private candidate before publication. A fresh process restores active saved
versions as represented. Import advances an existing Score's version whenever incoming inactive
history adds typed reservations or establishes a higher floor. A changed owned Score or additional
Channel reservations also advances its owning project revision. Unchanged unrelated documents and
projects preserve their versions. All required increments are checked before any publication. Thus
an in-process open cannot reuse an observed version for older content, while restart retains the
persisted document identity and configuration.

## 3. Durable replacement and recovery

An existing file is replaced only if it holds an earlier state of the current stores: the file last
opened or recovered, and those saved since. `overwrite: true` lifts this for one call; a valid file
is still kept as `.bak`. The refusal happens before anything is written, native history included.

`workspace_save` first validates the live state and encodes what it will write. A record is kept
with the unchanged work value that it encodes, so an unchanged work is not encoded again; each
corpus change makes a new value. A supported, valid previous main file is preserved as `.bak`; a
corrupt or unsupported previous main never overwrites the last valid backup. The previous main is
copied without being decoded only when its hashes and digest hold and it is the file that this
process last opened or wrote; any other previous main is decoded and validated in full.
A version-1 previous main is backed up as a canonical version-2 envelope
with its old authored content and the current native namespace and history location. This prevents
backup recovery from inventing another namespace and losing existing dispatch fences. Each replacement creates an exclusive temporary file in the same directory,
checks complete writes, synchronizes the file, atomically renames it over the destination, and
synchronizes the directory. Temporary files are removed after pre-replacement
failures. The platform contract follows the [POSIX filesystem synchronization rationale](https://pubs.opengroup.org/onlinepubs/9799919799/xrat/V4_xbd_chap01.html).

Save reports `committed` separately from `durability_confirmed`. Failure before replacement
preserves the old main bytes. Failure after replacement reports the new visible file as committed
and durability as unconfirmed. The Windows implementation uses checked Win32 writes,
`FlushFileBuffers`, and write-through replacement, then flushes the containing directory. It
reports durability as confirmed only on a fixed local NTFS drive.

Workspace, backup, lock and history files are created for their owner alone: mode 0600 on POSIX,
and on Windows a protected access list that admits the user, SYSTEM and Administrators and
inherits nothing from the folder. Replacement keeps the new file's access.

`workspace_recover_backup` explicitly validates `.bak` and previews it by default. `apply=true`
loads that supported snapshot transactionally without changing the main file. A corrupt main is
never silently replaced by fallback state. A subsequent explicit `workspace_save` repairs the
main path. External sample and preset paths are preserved as authored references; this format
does not collect the referenced assets.

## 4. Native realization history

`native_realization` contains exactly `workspace_namespace`, a 32-character lowercase hexadecimal
identity, and `history_base_directory`, either null or a nonempty filesystem path. Native history
is operational state outside authored project undo and backup snapshots. An initial public
`workspace_save` creates its namespace directory beside the saved workspace and publishes the
history location only after saving the authored envelope. Native mutation admission requires a
durably saved workspace namespace and the existing, writable history store. A migrated version-1
workspace must be saved before native authoring. Missing or corrupt existing history is refused;
opening a workspace never silently initializes replacement history.

The history directory is `history_base_directory/workspace_namespace`, with `ledger.json` and a
lifetime single-writer lock. The ledger retains immutable desired projections, stable Score attack
addresses, prepared requests, dispatch order, may-have-sent fences, actual receipts and observed
bindings. Its checked temporary-write, file-sync, rename and directory-sync sequence completes
before a one-use dispatch permit is issued. Reloading the ledger never recreates a dispatch permit.
A crash after native mutation but before receipt persistence therefore leaves a query-only attempt.
Uncertain or partial outcomes block another mutation of that binding until reconciliation;
proven pre-mutation declines retain evidence without permanently preventing later explicit edits.

### Ledger file

`ledger.json` is compact UTF-8 JSON. Schema 5 has exactly these members, written in this order:

| Member | Value |
|---|---|
| `format` | `sunny-realization-ledger` |
| `schema_version` | `5` |
| `workspace_namespace` | The namespace of the directory |
| `content` | List of `[digest, value]` entries |
| `attempts` | Managed records |
| `ordinary_attempts` | Ordinary Clip records |
| `legacy_workflows` | Legacy workflow records with their commands |

A value inside a record whose compact text takes 512 bytes or more is stored once in `content`. The
record holds the reference `{"@": digest}` in its place. The digest is the lowercase SHA-256 of the
compact text of the stored value. A stored value can hold references too. An ordinary object with one
key that consists only of `@` characters gains one more `@`, so data never looks like a reference.
Records, and their lists of evidence, bindings and commands, always stand in their own place.

A reader refuses the file unless every rule holds:

- each entry matches its digest, takes at least 512 bytes and occurs once;
- each reference names an earlier entry, so references cannot form a cycle;
- each entry is used;
- no value of 512 bytes or more stands where a reference belongs;
- one record expands to at most 256 MiB, 2^26 values and 32 levels;
- all records together expand to at most 4 GiB and 2^28 values.

The records are then checked in their expanded form. Integers and floating-point numbers stay
distinct. Schemas 1 to 3 hold complete records without `content`. They open unchanged, and the next
publication writes schema 5. Schema 4 has the same form as schema 5 but cannot hold the release of a
Part (`sunny_managed_release_binding`); the new number makes an older reader refuse such a file.

One publication validates each new or changed record in full, including the stored form that it
writes. Other records were validated when the store opened, and the comparison with the bytes last
read guards them.

The file takes at most 128 MiB, 4,096 operations and 4,096 legacy workflows. Managed records,
ordinary records and the fenced commands of legacy workflows each count as operations. Before a
fence is published, the store checks the count. It also checks that the file could still take the
largest reply of the native transport as evidence. A refused fence changes nothing in the file and
sends nothing to Live. Evidence that still cannot be saved is reported, and the attempt stays
query-only.

Opening an older snapshot of the same namespace preserves the live store handle and operational
history location. A conflicting saved location is refused before authored publication. Import
merges authored documents into the current native namespace. Saving a copy retains the original
history dependency; copy the referenced history directory as well when moving a workspace. The
normal Docker volume retains both. Authored backup recovery and project undo never roll back the
ledger. Native pointers are neither serialized nor restored, and saved receipts alone cannot
prove ownership in a new Live bridge epoch.

On open or applied backup recovery, POSIX native admission synchronizes the actual workspace
file and its containing directory, as well as the history location. The held regular-file descriptor
must retain the parsed native metadata and match the named inode before authorization. Failure
leaves authored state usable but native writes unavailable; a committed save with uncertain
durability cannot become authorized merely by reopening history in another directory.

The history store checks its held directory and writer-lock identities against the named paths
before and after reads and publication. Replacing either path revokes the stale handle's authority.

### Windows history

Windows gives the same guarantees on a fixed local NTFS drive. Windows
[always caches file-system metadata](https://learn.microsoft.com/en-us/windows/win32/fileio/file-caching)
until the file is flushed, so a rename alone is not durable. One publication therefore:

1. creates a private temporary that Windows deletes if the process dies;
2. writes it and calls `FlushFileBuffers`;
3. checks that the current ledger is still the file and the bytes this writer last read;
4. renames the held temporary over the ledger with
   [`FILE_RENAME_POSIX_SEMANTICS`](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/ns-ntifs-_file_rename_information),
   so a backup, search or antivirus reader does not block it;
5. flushes the renamed file and then its directory, and only then issues the permit.

A sharing refusal in steps 3 and 4 is retried for one second; nothing is published before the
rename succeeds. Every directory from the drive root to the namespace is held open without delete
sharing, so none can be renamed or replaced while the writer lives. The lock file is open for
writing without write sharing; its handle is not inheritable and Windows closes it when the
process ends.

Native history is refused, and the authored save still succeeds, on network, removable or non-NTFS
drives, in a drive root, where a recorded path or file is a junction, symbolic link or hardlink,
and in a folder that a Cloud Files provider such as OneDrive synchronizes. Synchronization can
restore an older ledger while Sunny is stopped, which would silently remove a dispatch fence. A
synchronizer that does not register with Windows cannot be detected. Because a refused location never issued a permit, a later
save to a supported folder in the same session establishes the history.

An interrupted publication on POSIX, or a power failure on Windows, can leave a `.ledger-tmp-*`
file. It was never published and no permit depended on it, but opening the history refuses writes
until an operator moves it aside.
