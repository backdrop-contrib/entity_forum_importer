# Changelog — entity_forum_importer

## (unreleased)

### Changed (private-forum attachments, 2026-07-12)
- The attachment import step now writes each file to the correct storage
  scheme by forum visibility: private-forum posts' files go to `private://`
  (gated by entity_forum's hook_file_download), public-forum files stay
  `public://`. Previously everything went to `public://`. Falls back to
  public:// when no private file system is configured.

### Added (member forum pictures, 2026-07-12)
- New batch step `entity_forum_importer_wpbb_batch_avatars`: imports member
  avatars from the source site's **Basic User Avatars** plugin
  (`{usermeta}` key `basic_user_avatar`, a serialized size => URL array;
  the `full` original is used). Each image becomes the member's
  entity_forum forum picture via `entity_forum_avatar_save()`.
  - Sourcing: the local `uploads_dir` copy is used when present, otherwise
    the file is **fetched over HTTP** from the old site
    (`entity_forum_importer_wpbb_fetch_file()`) — required for a live
    import where the uploads folder is not mounted locally.
  - Policy: only migrated members (field_wp_guid) receive one; a member's
    own uploaded picture is never overwritten; idempotent + one-time via
    the migrate map (`user_avatar` key), so re-runs and later member
    changes are respected.
  - tr3test result: 87 of 260 source avatars imported (the other 173
    belong to un-migrated WordPress users); all files local, 0 failures.
    HTTP-fetch path verified against the live site.

### Added
- Initial module: imports WordPress bbPress content into Entity Forum
  entities. Naming history: started as `acuity_wpbb`, became `bb_importer`
  (multi-source design), finalized as `entity_forum_importer` alongside the
  bb_forum → entity_forum rename. A forum/forum_ng converter source is
  planned alongside the bbPress source.
- Registers on the Acuity WP Migration Centre dashboard; uses its shared
  WordPress database connection.
- Table-prefix-aware (setting) for reuse against other WordPress databases
  (e.g. the cb1100r site with prefix `wpoa_`).
- Batch import in dependency order: forums → topics → replies → reply
  threading → topic statistics. Idempotent via entity_forum's
  `{entity_forum_migrate_map}` (re-runs update in place, no duplicates).
- Mapping: menu_order → forum weight, private forums → visibility,
  closed/pending statuses, per-forum and super sticky topics,
  `_bbp_reply_to` threading, GMT timestamps, authors via acuity_wpuser's
  `field_wp_guid` with configurable fallback uid.
- Settings: source table prefix, batch size, fallback author, text format
  for imported content.

### Added (attachments)
- Attachment migration: WP attachment posts under topics/replies are copied
  from a configurable local uploads directory into
  public://forum-attachments/ as managed File entities (author and
  timestamp preserved) and linked to their post via file_usage.
- Inline URL rewriting: post content URLs pointing at the old live site's
  wp-content/uploads (configurable base URL; scheme and www variants
  matched) are copied locally and rewritten to site-relative /files/
  paths; files missing from the source stay as live URLs and are reported.
- New settings: uploads_dir, old_base_url (both optional — the attachment
  steps skip themselves with a warning when unset). Import form summary
  now includes an Attachments row.

### Changed (author attribution)
- The importer now seeds each migrated member's forum posting name from
  their WP display name (field_display_name) during author resolution —
  one-time, never overwriting a member's own choice. This keeps WP
  display-name fidelity in the importer, so entity_forum itself stays
  free of WordPress-specific user fields.
- Imports now fill the author_name snapshot on every forum/topic/reply
  from the migrated user's display name (posting name → WP display name →
  login name chain).
- Fallback author uid default changed from 1 to 0: posts whose WP author
  was already deleted from the source render as "No longer a member"
  instead of being attributed to the site admin. Setting now allows 0.

### Verified (dev site, 2026-07-11)
- tr3test import: 4 forums / 1,569 topics / 5,790 replies / 920 threaded in
  ≈ 35 s, zero errors; re-run idempotent; reply counters 100% consistent;
  private-forum access control and forum ordering confirmed over https.
