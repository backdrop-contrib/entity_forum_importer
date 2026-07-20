# Changelog — Entity Forum Importer

Notable changes per release. The unreleased section accumulates change
summaries between pushes and doubles as the text for commit / release
descriptions.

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
