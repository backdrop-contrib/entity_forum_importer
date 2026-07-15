# entity_forum_importer — Module Notes

## Purpose

Imports existing forum content into Entity Forum entities. **Disposable by
design** — remove from sites once their migration is complete. Multi-source
by design: each source lives in its own include file.

Sources:
- **WordPress bbPress** (`entity_forum_importer.wpbb.inc`) — implemented. Registers on
  the Acuity WP Migration Centre dashboard, uses `acuity_wpmc_get_database()`
  and is table-prefix-aware (setting; `wp_` default, `wpoa_` for the future
  cb1100r migration).
- **forum / forum_ng converter** — planned second source (same-database
  node/taxonomy/comment conversion). See entity_forum/CLAUDE.md backlog for the
  mapping and the required "clean up source data" step.

## CURRENT STATE (2026-07-11)

Working and verified against `tr3test`:
- Full run ≈ 35 s: 4 forums, 1,569 topics, 5,790 replies, 920 threaded
  replies, statistics rebuilt for all topics. Zero errors.
- Idempotent: re-run produces identical counts (updates in place via
  entity_forum's `{entity_forum_migrate_map}`).
- Author attribution via acuity_wpuser's `field_wp_guid` (run User Migration
  first — the import form warns if it hasn't been). 819 tr3test topics have
  authors deleted from wp_users years ago; they fall back to the configured
  `default_author_uid`. Consider creating an "Archived member" account and
  pointing the fallback at it.
- Verified over https: forum order (menu_order → weight), private forums
  403 for anonymous (topics inherit), timestamps exact (post_date_gmt),
  sticky/closed/pending statuses carried over, reply counters all correct.

Import order (enforced by the batch): forums → topics → replies → reply
threading (`_bbp_reply_to` via map) → attachments → inline URL rewrite →
topic statistics. Spam/trash content is skipped; pending imports as
unpublished.

**Attachments (added 2026-07-11, verified):** bbPress attachments are WP
'attachment' posts parented to topics/replies with the file path in
`_wp_attached_file`. Files are copied from the configured local uploads
directory (`uploads_dir` setting; dev: C:/laragon/www/trident/wp-content/uploads)
to `public://forum-attachments/<Y/m>/<wpID>-<name>`, saved as managed File
entities (author/timestamp preserved) and linked to their topic/reply via
{file_usage} module 'entity_forum' — which is how entity_forum renders
them. Inline content URLs pointing at the old live site's uploads
(`old_base_url` setting; https://www.tr3oc.com — http/https and www
variants matched) are copied to
`public://forum-attachments/inline/<subpath>` and rewritten to
site-relative /files/ paths. Missing source files are left as live URLs
and reported. Verified: 755/755 attachment files copied, 138 inline files,
80 posts rewritten, 8 inline refs missing from source (left live);
idempotent re-run flat; thumbnails and downloads serve over https.

**Author attribution (2026-07-11):** imports fill the `author_name`
snapshot on every entity, and the importer seeds each migrated member's
forum posting name from their WP display name (field_display_name) —
one-time, never overwriting the member's own choice (266 seeded). This
keeps WP fidelity in the importer so entity_forum stays free of
WP-specific user fields. Fallback author uid default is 0: WP-orphaned
posts (819 topics, 2,239 replies here) render as "No longer a member".

Settings (`entity_forum_importer.settings`): table_prefix, batch_size,
default_author_uid, text_format, uploads_dir, old_base_url.

**Known limitation:** attachment files live in the public file system, so
files belonging to private-forum posts are fetchable by direct URL. Before
launch decide whether that matters (private:// scheme + access hook would
be the fix).

## PLANNED / NEXT

- forum/forum_ng converter source (entity_forum_importer.nodeforum.inc) with the
  post-import "clean up source data" step (left for later in the dev cycle).
- When a non-WordPress source is added, soften the hard `acuity_wpmc`
  dependency (module_exists() check per source instead).
- **DONE 2026-07-12: private file handling for attachments.** The
  attachment step now writes private-forum posts' files to `private://`
  (public-forum files stay `public://`), matching entity_forum's
  hook_file_download gate. Falls back to public:// if no private FS is
  configured. entity_forum's hook_update_1002 secured the already-imported
  files on this dev site.
- **DONE 2026-07-12: seed forum pictures from WordPress avatars.**
  Source uses the **Basic User Avatars** plugin (NOT Gravatar):
  {usermeta} key `basic_user_avatar` holds a serialized size => URL array,
  `full` = original. New batch step `..._batch_avatars` seeds each into
  entity_forum via `entity_forum_avatar_save()` — local uploads copy when
  present, else HTTP fetch from the old site (`..._fetch_file()`) for a
  live import. Migrated members only (field_wp_guid); never overwrites a
  member's own picture; idempotent/one-time via the migrate map
  (`user_avatar`). tr3test: 87/260 imported (rest un-migrated users).
  Gotcha confirmed: avatar files can be large originals (~780 KB) — HTTP
  fetch uses a 30s timeout; the avatar limit per batch step is kept low
  (25) because of fetch latency on live imports.
