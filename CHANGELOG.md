# Changelog — Entity Forum Importer

Notable changes per release. The unreleased section accumulates change
summaries between pushes and doubles as the text for commit / release
descriptions.

## (unreleased)

Moved onto the Acuity Migration Centre, split into a generic parent + per-source
submodule, plus the asset scan / prune workflow and automatic attachment-field
routing.

- **Docs (2026-07-21):** README rewritten for the current shape — parent +
  bbPress submodule, automatic (unnamed) attachment-field routing, the Assets
  scan/prune tab, the three file directories, and the retired
  `image_field`/`file_field` settings. Added `hook_help` for the bbPress
  submodule covering the tabs, routing and directories.

- **Acuity Migration Centre (2026-07-21).** The bbPress submodule is now a card in
  the Migration Centre's **WordPress** section, relocated from
  `admin/config/acuity-wpmc/bbforum` to
  `admin/config/acuity-migration/wordpress/bbforum`. Registration hook renamed
  `hook_acuity_wpmc_group_info()` → `hook_acuity_migration_group_info()` with a
  `category` key; the submodule now also depends on the new **acuity_migration**
  hub. Canonical tabs are now **Overview → Settings → Assets → Missing files**:
  the old Import tab folded into the default **Overview**, which leads with a
  shared prerequisite checklist (connection set? users migrated? content
  imported?) via `acuity_migration_checklist()`, followed by the source-vs-imported
  summary and the Run button. All connection links point at the WordPress
  Migration Centre page.

- **Parent + per-source submodule split.** `entity_forum_importer` is now a
  thin, source-agnostic parent that owns only the shared migrate-map API and
  depends on nothing but `entity_forum`. The WordPress bbPress source moves into
  a new submodule, **`entity_forum_importer_wpbb`** (*Entity Forum Importer —
  WordPress bbPress*, under `modules/`), which carries the `acuity_wpmc`
  dependency. A site now enables only the converter it needs, and no WordPress
  dependency leaks up into the parent — clearing the way for the planned Backdrop
  Forum / Forum NG / comments sources. All bbForum paths, forms and behaviour are
  unchanged; the dashboard still registers at
  `admin/config/acuity-wpmc/bbforum`.
  - **Settings config renamed** `entity_forum_importer.settings` →
    `entity_forum_importer_wpbb.settings`. The submodule's `hook_install` adopts
    the pre-split config once on enable (all values preserved) and deletes the
    old row, so an in-flight migration keeps its prefix, directories and author
    fallback with no reconfiguration.
  - **Upgrade step:** after pulling, enable the **Entity Forum Importer —
    WordPress bbPress** module. That single action performs the config adoption.
  - WordPress-specific helpers (author uid mapping, display-name snapshot, date
    conversion) and the missing-report cap moved into the submodule; the
    migrate-map helpers stayed in the parent. No function behaviour changed.

Asset scan / prune workflow and automatic attachment-field routing.

- **Tabs ordered by workflow.** The bbForum tabs now read as a to-do list in the
  order a migrator performs them — **Settings → Assets → Import → Missing files** —
  and the tool opens on **Settings** (the first step) instead of Import. Missing
  files sits last because it is a post-import report, not a prerequisite.
- **Scan for assets → manifest.** A new **Assets** tab reads the source database
  (read-only; can be the live site) for every file the forum references —
  attachments, inline post images and avatars — and writes a JSON manifest
  (downloadable). The scan produces a **planning report**: which extensions
  appear on topics vs replies, each mapped to the field that would receive it,
  any with no home flagged for action, plus a best-effort largest-file size from
  WordPress metadata. Lets fields and upload limits be set up *before* importing.
- **Prune copy.** A batched, pure local filesystem copy of just the manifest's
  files from the **Source for pruning** directory into the **Prune** directory,
  preserving the `Y/m` structure — so a large migration uploads only its
  referenced files (e.g. ~1,160 instead of ~27,000) rather than the whole uploads
  tree. Reports the exact largest file and total from disk, and buckets anything
  missing from Source into "expected dead" (hm_bbpui staging/temp) vs real gaps.
  Location-agnostic: identical whether run on a dev box or a staging server.
  **Incremental:** files already present in the destination with a matching size
  are skipped, so a re-run (e.g. after uploading a few late files) recopies only
  what changed instead of the whole set; skipped files still count toward the
  size/largest-file report, and the finish message shows newly-copied vs
  already-present. Delete a file from the destination to force a fresh copy.
- **Automatic attachment-field routing.** Attachments now route into whichever
  image/file field the site declared for that extension, discovered from the
  topic type and its replies — the **most specific** field wins (a `pdf`-only
  Documents field beats a catch-all Files field; a `mp4 mov` Videos field claims
  videos), image-type fields preferred for the extensions they share so images
  keep their styles. The old two named-field settings (`image_field` /
  `file_field`) are retired; an update hook removes them and adds
  `prune_dest_dir`. HEIC needs no special case — it lands wherever `heic` is
  listed. Files no field accepts are still reported and skipped before any copy.
- **Settings:** the attachments fieldset now has three distinct directories —
  **Source for pruning** (`uploads_dir`, the full uploads tree the Assets prune
  reads from), **Prune destination** (`prune_dest_dir`), and a new **Import
  source** (`import_source_dir`, the directory the import steps actually read
  files from — typically the prune destination once pruned) — plus the old base
  URL. This splits apart the two jobs the single Source field used to conflate.
  An update hook seeds Import source from the old Source value so an in-flight
  migration keeps importing from the same place.
- `hook_uninstall` also removes the manifest, its directory and the stored scan
  summary, keeping the disposable-module-leaves-nothing promise.
- **Migration Centre export helper:** declares its `export_tables` (`posts`,
  `postmeta`, `usermeta`, `options`) via `hook_acuity_wpmc_group_info()`, so the
  dashboard's new "Database export helper" tells a migrator exactly which
  WordPress tables to export (instead of the whole database) for a source →
  destination move.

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
