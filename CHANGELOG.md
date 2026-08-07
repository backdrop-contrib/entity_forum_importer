# Changelog — Entity Forum Importer

Notable changes per release. The unreleased section accumulates change
summaries between pushes and doubles as the text for commit / release
descriptions.

## 1.0.0-beta4 (2026-08-07)

Hardened attachment re-import so a run after a partial reset no longer fails on
a duplicate file URI, and documented the incompatibility with modules that
rename or relocate managed files. Git tag: `1.x-1.0.0-beta4`.

- **README:** added a prominent Limitations warning to disable file
  rename/relocate modules (File (Field) Paths the common example) before
  importing. Such a module can push a private forum's imported files into the
  public path (leaking them) and can rename two attachments onto the same path,
  which aborts the attachment save so the file never lands on the post. Full
  rationale in Entity Forum's README.
- **Re-import hardening:** attachment saving now reuses an existing
  `{file_managed}` row at the destination URI instead of inserting a new one, so
  a re-import after a partial reset (migrate map cleared but the managed-file
  rows left behind) no longer fails with a duplicate-URI error. The importer
  saves permanent files, which are never garbage-collected, so those rows
  outlive a content wipe.
- **Cleaner logs:** the attachment step now sets `$entity->original` before
  saving, so core's file-usage bookkeeping no longer emits an "Undefined
  property …::$original" notice on each imported attachment.
- **CLAUDE.md:** documented the full three-part reset (migrate map +
  `{file_managed}`/usage rows + physical folders) needed for a truly clean
  re-import.

## 1.0.0-beta3 (2026-07-22)

Moved onto the Acuity Migration Centre, split into a generic parent + per-source
submodule, and added the asset scan/prune workflow with automatic
attachment-field routing. Git tag: `1.x-1.0.0-beta3`.

- **Parent + per-source submodule split.** `entity_forum_importer` is now a thin
  parent that owns only the shared migrate map and depends on nothing but
  `entity_forum`. The WordPress bbPress source moved into a new submodule,
  **`entity_forum_importer_wpbb`**, which carries the WordPress dependencies. A
  site enables only the converter it needs. **Upgrade step:** after pulling,
  enable the *Entity Forum Importer — WordPress bbPress* module — that adopts the
  old `entity_forum_importer.settings` into `entity_forum_importer_wpbb.settings`
  with no reconfiguration.
- **On the Acuity Migration Centre.** The bbPress importer is now a card in the
  hub's **WordPress** section at
  `admin/config/acuity-migration/wordpress/bbforum` (registration hook renamed to
  `hook_acuity_migration_group_info()`; depends on the new **acuity_migration**
  hub). Tabs are **Overview → Settings → Assets → Missing files**, Overview
  leading with a shared prerequisite checklist and the Run button.
- **Assets scan + prune tab.** Scans the source DB (read-only) for every
  referenced file and writes a downloadable manifest plus a planning report
  (extensions per topic/reply → the field that would receive each). Optionally
  copies just those files into a pruned folder, so a large migration uploads
  ~1,160 files instead of ~27,000. Incremental: files already present with a
  matching size are skipped.
- **Automatic attachment-field routing.** Attachments route into whichever
  image/file field accepts the extension — most specific field wins — with no
  configuration. The old `image_field`/`file_field` settings are retired.
- **Settings:** three distinct directories (Source for pruning, Prune
  destination, Import source) replace the single conflated Source field; update
  hooks migrate existing values.
- **Export helper:** declares its `export_tables` so the WordPress Migration
  Centre lists exactly which tables to export.

## 1.0.0-beta2 (2026-07-20)

Maintenance release covering the Migration Centre menu restructure. Git tag:
`1.x-1.0.0-beta2`.

- **Menu:** moved under the renamed Migration Centre root — the bbPress importer
  is now at `admin/config/acuity-wpmc/bbforum` (was
  `admin/config/acuity/wpmc/bbforum`), with its Import / Missing files / Settings
  tabs and the Missing-files report download at the new path. Cross-links to the
  User Importer and the Global DB Connection updated. Requires the matching
  acuity_wpmc / acuity_wpuser update (the Migration Centre root moved from
  `admin/config/acuity/wpmc` to `admin/config/acuity-wpmc`).
- **Docs:** README now explains that the bbPress source will later become its own
  sub-module, and that only that sub-module (not the importer itself) will
  require the WP Migration Centre.

## 1.0.0-beta1 (2026-07-19)

First public beta: a disposable importer that migrates existing forum content
into Entity Forum entities. WordPress bbPress is the implemented source, run
from the Acuity WP Migration Centre dashboard; the module is built multi-source
for the planned Backdrop Forum, Forum NG and comments converters.

- Full bbPress import in one batched run: forums (order and privacy preserved),
  topics, replies, and threaded reply relationships.
- Attachments import into the site's own image / file fields (routed by allowed
  extension, image field winning ties), so imported attachments arrive with a
  widget; private forums' files land in the private file system. Unroutable
  extensions are reported for action and skipped before any copy.
- Inline post images are copied local and their URLs rewritten to site-relative
  paths, kept distinct from field attachments.
- A persistent "Missing files" report tab (with text download) survives the
  one-shot batch results page and links each inline miss to its new post.
- Author attribution: accounts matched from a prior user migration, forum
  posting names seeded from WordPress display names, orphaned authors shown as
  "No longer a member".
- Member avatars imported from the Basic User Avatars plugin as Entity Forum
  forum pictures.
- Idempotent and re-runnable via Entity Forum's migrate map; `hook_uninstall`
  removes only the module's own settings and report state, keeping the map and
  imported content.
