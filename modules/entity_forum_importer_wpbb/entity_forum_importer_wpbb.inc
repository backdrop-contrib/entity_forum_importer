<?php
/**
 * @file
 * WordPress bbPress source for the Entity Forum Importer.
 *
 * bbPress stores forums, topics and replies as {prefix}posts rows with
 * post_type forum/topic/reply. Topics point to their forum and replies to
 * their topic via post_parent; reply-to-reply threading lives in the
 * _bbp_reply_to postmeta. Sticky topic IDs are serialized into the
 * _bbp_sticky_topics meta on forum posts (plus the _bbp_super_sticky_topics
 * site option).
 */

/**
 * Counts importable source rows per Entity Forum entity type.
 *
 * Uses the same post_status filters as the import queries, so the batch
 * progress totals and the UI summary match what actually gets imported.
 *
 * @param DatabaseConnection $connection
 *   Connection to the WordPress database.
 *
 * @return array
 *   Counts keyed by entity_forum entity type.
 */
function entity_forum_importer_wpbb_source_counts($connection) {
  $p = entity_forum_importer_wpbb_prefix();
  return array(
    'entity_forum_forum' => (int) $connection->query("SELECT COUNT(ID) FROM {$p}posts WHERE post_type = 'forum' AND post_status IN ('publish', 'private')")->fetchField(),
    'entity_forum_topic' => (int) $connection->query("SELECT COUNT(ID) FROM {$p}posts WHERE post_type = 'topic' AND post_status IN ('publish', 'closed', 'pending')")->fetchField(),
    'entity_forum_reply' => (int) $connection->query("SELECT COUNT(ID) FROM {$p}posts WHERE post_type = 'reply' AND post_status IN ('publish', 'pending')")->fetchField(),
    'file' => (int) $connection->query("SELECT COUNT(a.ID) FROM {$p}posts a INNER JOIN {$p}posts par ON par.ID = a.post_parent WHERE a.post_type = 'attachment' AND par.post_type IN ('topic', 'reply')")->fetchField(),
  );
}

/**
 * Batch operation: import forums (single pass, forums are few).
 *
 * Creates/updates all forum entities first, then resolves parent forum
 * references in a second pass so parents do not need to be imported before
 * children.
 */
function entity_forum_importer_wpbb_batch_forums(&$context) {
  $wp = acuity_wpmc_get_database();
  if (!$wp) {
    $context['results']['errors'][] = 'Forums: WordPress database connection lost.';
    return;
  }
  $p = entity_forum_importer_wpbb_prefix();
  $format = config('entity_forum_importer_wpbb.settings')->get('text_format');

  $rows = $wp->query("SELECT ID, post_title, post_content, post_parent, post_status, menu_order, post_author, post_date, post_date_gmt, post_modified, post_modified_gmt FROM {$p}posts WHERE post_type = 'forum' AND post_status IN ('publish', 'private') ORDER BY ID ASC")->fetchAll();

  foreach ($rows as $row) {
    $existing_id = entity_forum_importer_map_get('entity_forum_forum', $row->ID);
    $forum = $existing_id ? entity_load('entity_forum_forum', $existing_id) : NULL;
    if (!$forum) {
      $forum = entity_create('entity_forum_forum', array());
    }

    $forum->title = $row->post_title !== '' ? $row->post_title : 'Forum ' . $row->ID;
    $forum->description = trim(strip_tags($row->post_content));
    $forum->status = 1;
    $forum->visibility = $row->post_status === 'private' ? 'private' : 'public';
    $forum->weight = (int) $row->menu_order;
    $forum->author_uid = entity_forum_importer_wpbb_uid_from_wp($row->post_author);
    $forum->author_name = entity_forum_importer_wpbb_author_name_for_uid($forum->author_uid);
    $forum->created = entity_forum_importer_wpbb_timestamp($row->post_date_gmt, $row->post_date);
    $forum->changed = entity_forum_importer_wpbb_timestamp($row->post_modified_gmt, $row->post_modified);
    // Parent is resolved in the second pass below.
    $forum->save();

    entity_forum_importer_map_set('entity_forum_forum', $row->ID, $forum->id());
    $context['results']['forums'] = (isset($context['results']['forums']) ? $context['results']['forums'] : 0) + 1;
  }

  // Second pass: resolve forum hierarchy now that every forum is mapped.
  foreach ($rows as $row) {
    if ($row->post_parent) {
      $child_id = entity_forum_importer_map_get('entity_forum_forum', $row->ID);
      $parent_id = entity_forum_importer_map_get('entity_forum_forum', $row->post_parent);
      if ($child_id && $parent_id) {
        db_update('entity_forum_forum')
          ->fields(array('parent_id' => $parent_id))
          ->condition('forum_id', $child_id)
          ->execute();
      }
      elseif ($child_id) {
        $context['results']['errors'][] = "Forum {$row->ID}: parent forum {$row->post_parent} not importable; imported as top-level.";
      }
    }
  }
  entity_get_controller('entity_forum_forum')->resetCache();

  $context['message'] = t('Imported forums.');
}

/**
 * Batch operation: import topics in ID order, chunked by batch size.
 *
 * @param int $total
 *   Total importable topics (for progress calculation).
 * @param int $limit
 *   Topics per batch step.
 */
function entity_forum_importer_wpbb_batch_topics($total, $limit, &$context) {
  $wp = acuity_wpmc_get_database();
  if (!$wp) {
    $context['results']['errors'][] = 'Topics: WordPress database connection lost.';
    $context['finished'] = 1;
    return;
  }
  $p = entity_forum_importer_wpbb_prefix();

  if (empty($context['sandbox'])) {
    $context['sandbox']['progress'] = 0;
    $context['sandbox']['max'] = max(1, $total);
    $context['sandbox']['last_id'] = 0;
    $context['sandbox']['sticky_ids'] = entity_forum_importer_wpbb_sticky_topic_ids($wp);
  }

  $format = config('entity_forum_importer_wpbb.settings')->get('text_format');
  if (empty($format)) {
    $format = filter_default_format();
  }

  $rows = $wp->query("SELECT ID, post_title, post_content, post_parent, post_status, post_author, post_date, post_date_gmt, post_modified, post_modified_gmt FROM {$p}posts WHERE post_type = 'topic' AND post_status IN ('publish', 'closed', 'pending') AND ID > :last ORDER BY ID ASC LIMIT " . (int) $limit, array(
    ':last' => $context['sandbox']['last_id'],
  ))->fetchAll();

  if (!$rows) {
    $context['finished'] = 1;
    return;
  }

  foreach ($rows as $row) {
    $context['sandbox']['progress']++;
    $context['sandbox']['last_id'] = $row->ID;

    // Resolve the parent forum; fall back to the _bbp_forum_id meta.
    $forum_id = entity_forum_importer_map_get('entity_forum_forum', $row->post_parent);
    if (!$forum_id) {
      $meta_forum = $wp->query("SELECT meta_value FROM {$p}postmeta WHERE post_id = :id AND meta_key = '_bbp_forum_id'", array(':id' => $row->ID))->fetchField();
      $forum_id = $meta_forum ? entity_forum_importer_map_get('entity_forum_forum', $meta_forum) : FALSE;
    }
    if (!$forum_id) {
      $context['results']['errors'][] = "Topic {$row->ID} (\"{$row->post_title}\"): forum not found; skipped.";
      continue;
    }

    $existing_id = entity_forum_importer_map_get('entity_forum_topic', $row->ID);
    $topic = $existing_id ? entity_load('entity_forum_topic', $existing_id) : NULL;
    if (!$topic) {
      $topic = entity_create('entity_forum_topic', array());
    }

    $topic->title = $row->post_title !== '' ? $row->post_title : 'Topic ' . $row->ID;
    // The body is the entity_forum_body field now, not a column. Imported
    // topics are the default type, which carries the body instance.
    $topic->entity_forum_body[LANGUAGE_NONE][0] = array(
      'value' => $row->post_content,
      'format' => $format,
    );
    $topic->forum_id = (int) $forum_id;
    $topic->status = $row->post_status === 'pending' ? 0 : 1;
    $topic->closed = $row->post_status === 'closed' ? 1 : 0;
    $topic->sticky = in_array((int) $row->ID, $context['sandbox']['sticky_ids']) ? 1 : 0;
    $topic->author_uid = entity_forum_importer_wpbb_uid_from_wp($row->post_author);
    $topic->author_name = entity_forum_importer_wpbb_author_name_for_uid($topic->author_uid);
    $topic->created = entity_forum_importer_wpbb_timestamp($row->post_date_gmt, $row->post_date);
    $topic->changed = entity_forum_importer_wpbb_timestamp($row->post_modified_gmt, $row->post_modified);
    $topic->save();

    entity_forum_importer_map_set('entity_forum_topic', $row->ID, $topic->id());
    $context['results']['topics'] = (isset($context['results']['topics']) ? $context['results']['topics'] : 0) + 1;
  }

  $context['message'] = t('Imported @count of @total topics...', array(
    '@count' => $context['sandbox']['progress'],
    '@total' => $context['sandbox']['max'],
  ));
  $context['finished'] = min(1, $context['sandbox']['progress'] / $context['sandbox']['max']);
}

/**
 * Batch operation: import replies in ID order, chunked by batch size.
 *
 * Threading (reply_to_id) is deliberately left at 0 here and resolved by
 * entity_forum_importer_wpbb_batch_threading() once every reply is in the map —
 * a reply's parent reply is not guaranteed to be imported before it.
 *
 * @param int $total
 *   Total importable replies (for progress calculation).
 * @param int $limit
 *   Replies per batch step.
 */
function entity_forum_importer_wpbb_batch_replies($total, $limit, &$context) {
  $wp = acuity_wpmc_get_database();
  if (!$wp) {
    $context['results']['errors'][] = 'Replies: WordPress database connection lost.';
    $context['finished'] = 1;
    return;
  }
  $p = entity_forum_importer_wpbb_prefix();

  if (empty($context['sandbox'])) {
    $context['sandbox']['progress'] = 0;
    $context['sandbox']['max'] = max(1, $total);
    $context['sandbox']['last_id'] = 0;
  }

  $format = config('entity_forum_importer_wpbb.settings')->get('text_format');
  if (empty($format)) {
    $format = filter_default_format();
  }

  $rows = $wp->query("SELECT ID, post_content, post_parent, post_status, post_author, post_date, post_date_gmt, post_modified, post_modified_gmt FROM {$p}posts WHERE post_type = 'reply' AND post_status IN ('publish', 'pending') AND ID > :last ORDER BY ID ASC LIMIT " . (int) $limit, array(
    ':last' => $context['sandbox']['last_id'],
  ))->fetchAll();

  if (!$rows) {
    $context['finished'] = 1;
    return;
  }

  foreach ($rows as $row) {
    $context['sandbox']['progress']++;
    $context['sandbox']['last_id'] = $row->ID;

    $topic_id = entity_forum_importer_map_get('entity_forum_topic', $row->post_parent);
    if (!$topic_id) {
      $context['results']['errors'][] = "Reply {$row->ID}: topic {$row->post_parent} not found; skipped.";
      continue;
    }
    $forum_id = db_query('SELECT forum_id FROM {entity_forum_topic} WHERE topic_id = :id', array(':id' => $topic_id))->fetchField();

    $existing_id = entity_forum_importer_map_get('entity_forum_reply', $row->ID);
    $reply = $existing_id ? entity_load('entity_forum_reply', $existing_id) : NULL;
    if (!$reply) {
      $reply = entity_create('entity_forum_reply', array());
    }

    // The body is the entity_forum_body field now. A reply's bundle is its
    // topic's type (default here), which carries the body instance.
    $reply->entity_forum_body[LANGUAGE_NONE][0] = array(
      'value' => $row->post_content,
      'format' => $format,
    );
    $reply->topic_id = (int) $topic_id;
    $reply->forum_id = (int) $forum_id;
    $reply->status = $row->post_status === 'pending' ? 0 : 1;
    $reply->author_uid = entity_forum_importer_wpbb_uid_from_wp($row->post_author);
    $reply->author_name = entity_forum_importer_wpbb_author_name_for_uid($reply->author_uid);
    $reply->created = entity_forum_importer_wpbb_timestamp($row->post_date_gmt, $row->post_date);
    $reply->changed = entity_forum_importer_wpbb_timestamp($row->post_modified_gmt, $row->post_modified);
    $reply->save();

    entity_forum_importer_map_set('entity_forum_reply', $row->ID, $reply->id());
    $context['results']['replies'] = (isset($context['results']['replies']) ? $context['results']['replies'] : 0) + 1;
  }

  $context['message'] = t('Imported @count of @total replies...', array(
    '@count' => $context['sandbox']['progress'],
    '@total' => $context['sandbox']['max'],
  ));
  $context['finished'] = min(1, $context['sandbox']['progress'] / $context['sandbox']['max']);
}

/**
 * Batch operation: resolve reply-to-reply threading (single pass).
 *
 * Translates each _bbp_reply_to postmeta through the migrate map and sets
 * reply_to_id directly (no entity save needed, no other field changes).
 */
function entity_forum_importer_wpbb_batch_threading(&$context) {
  $wp = acuity_wpmc_get_database();
  if (!$wp) {
    $context['results']['errors'][] = 'Threading: WordPress database connection lost.';
    return;
  }
  $p = entity_forum_importer_wpbb_prefix();

  $metas = $wp->query("SELECT pm.post_id, pm.meta_value FROM {$p}postmeta pm INNER JOIN {$p}posts po ON po.ID = pm.post_id WHERE pm.meta_key = '_bbp_reply_to' AND po.post_type = 'reply'")->fetchAllKeyed();

  $threaded = 0;
  foreach ($metas as $wp_reply_id => $wp_parent_id) {
    if (!$wp_parent_id) {
      continue;
    }
    $child = entity_forum_importer_map_get('entity_forum_reply', $wp_reply_id);
    $parent = entity_forum_importer_map_get('entity_forum_reply', $wp_parent_id);
    if ($child && $parent) {
      db_update('entity_forum_reply')
        ->fields(array('reply_to_id' => $parent))
        ->condition('reply_id', $child)
        ->execute();
      $threaded++;
    }
  }
  entity_get_controller('entity_forum_reply')->resetCache();

  $context['results']['threaded'] = $threaded;
  $context['message'] = t('Resolved reply threading.');
}

/**
 * Batch operation: import attachment files, chunked.
 *
 * bbPress attachments are WP 'attachment' posts parented to a topic or
 * reply, with the file path (relative to wp-content/uploads) in the
 * _wp_attached_file meta. Files are copied from the configured local uploads
 * directory into forum-attachments/, saved as managed File entities, and
 * appended to the post's configured image or file FIELD.
 *
 * They go into a field, not a bare {file_usage} row, for two reasons: an
 * imported attachment stays editable afterwards (a bare usage row has no
 * widget, so whatever the import wrote was frozen onto the post forever), and
 * entity_forum keeps no attachment mechanism of its own, the site decides
 * what an attachment is, and this module fills in what the site already
 * declared. Which field each file lands in follows the fields' own allowed
 * extensions; see entity_forum_importer_wpbb_attachment_field().
 *
 * Idempotent via the migrate map (entity_type 'file', keyed by the WP
 * attachment post ID) plus a duplicate check on the field itself.
 *
 * @param int $limit
 *   Attachments per batch step.
 */
function entity_forum_importer_wpbb_batch_attachments($limit, &$context) {
  $config = config('entity_forum_importer_wpbb.settings');
  $uploads_dir = rtrim((string) $config->get('import_source_dir'), '/\\');
  if ($uploads_dir === '' || !is_dir($uploads_dir)) {
    $context['results']['errors'][] = 'Attachments: import source directory not configured or not found - step skipped.';
    return;
  }

  $wp = acuity_wpmc_get_database();
  if (!$wp) {
    $context['results']['errors'][] = 'Attachments: WordPress database connection lost.';
    return;
  }
  $p = entity_forum_importer_wpbb_prefix();

  if (empty($context['sandbox'])) {
    $context['sandbox']['progress'] = 0;
    $context['sandbox']['last_id'] = 0;
    $context['sandbox']['max'] = max(1, (int) $wp->query("SELECT COUNT(a.ID) FROM {$p}posts a INNER JOIN {$p}posts par ON par.ID = a.post_parent WHERE a.post_type = 'attachment' AND par.post_type IN ('topic', 'reply')")->fetchField());
  }

  $rows = $wp->query("SELECT a.ID, a.post_parent, a.post_mime_type, a.post_author, a.post_date, a.post_date_gmt, par.post_type AS parent_type, (SELECT meta_value FROM {$p}postmeta WHERE post_id = a.ID AND meta_key = '_wp_attached_file' LIMIT 1) AS attached_file FROM {$p}posts a INNER JOIN {$p}posts par ON par.ID = a.post_parent WHERE a.post_type = 'attachment' AND par.post_type IN ('topic', 'reply') AND a.ID > :last ORDER BY a.ID ASC LIMIT " . (int) $limit, array(
    ':last' => $context['sandbox']['last_id'],
  ))->fetchAll();

  if (!$rows) {
    $context['finished'] = 1;
    return;
  }

  foreach ($rows as $row) {
    $context['sandbox']['progress']++;
    $context['sandbox']['last_id'] = $row->ID;

    // Resolve the imported parent entity; skipped parents (spam) skip
    // their attachments too.
    $parent_entity_type = $row->parent_type === 'topic' ? 'entity_forum_topic' : 'entity_forum_reply';
    $parent_id = entity_forum_importer_map_get($parent_entity_type, $row->post_parent);
    if (!$parent_id) {
      continue;
    }

    if (empty($row->attached_file)) {
      $context['results']['errors'][] = "Attachment {$row->ID}: no _wp_attached_file meta; skipped.";
      continue;
    }

    $source = $uploads_dir . '/' . $row->attached_file;
    if (!file_exists($source)) {
      $context['results']['attachments_missing'] = (isset($context['results']['attachments_missing']) ? $context['results']['attachments_missing'] : 0) + 1;
      $context['results']['errors'][] = "Attachment {$row->ID}: source file {$row->attached_file} not found; skipped.";
      entity_forum_importer_wpbb_note_missing($context, "Attachment  {$parent_entity_type} #{$parent_id} (wp attachment {$row->ID}):  {$row->attached_file}");
      continue;
    }

    // Track the largest source file so the finish message can tell the owner
    // to allow at least this size on their fields (and in PHP). Recorded before
    // routing, so a file skipped now for a missing extension still counts once
    // that extension is added and it imports on the re-run.
    $size = (int) @filesize($source);
    if ($size > (isset($context['results']['attachment_max_bytes']) ? $context['results']['attachment_max_bytes'] : 0)) {
      $context['results']['attachment_max_bytes'] = $size;
      $context['results']['attachment_max_name'] = basename($row->attached_file);
    }

    // Which field takes this file is the site's decision, made by its fields'
    // allowed extensions, resolve it BEFORE copying anything, so a file with
    // nowhere to go is reported rather than left orphaned on disk.
    $bundle = entity_forum_importer_wpbb_post_bundle($parent_entity_type, $parent_id);
    $field_name = entity_forum_importer_wpbb_attachment_field($row->attached_file, $parent_entity_type, $bundle);
    if (!$field_name) {
      // Aggregate the skipped file's extension so the finish message can tell
      // the site owner exactly which extensions to add, and to WHICH field.
      // Bucket by mime: image/* belongs on the image field, everything else on
      // the file field, EXCEPT HEIC/HEIF, which are image mimes Backdrop's
      // default (GD) toolkit cannot decode, so they go on the file field where
      // they at least import and download. The import is idempotent, so after
      // widening the field they re-run and only the missed files are copied.
      $ext = backdrop_strtolower(pathinfo($row->attached_file, PATHINFO_EXTENSION));
      $non_native_image = array('heic', 'heif');
      $kind = (strpos((string) $row->post_mime_type, 'image/') === 0 && !in_array($ext, $non_native_image, TRUE)) ? 'image' : 'file';
      $context['results']['attachments_unroutable'] = (isset($context['results']['attachments_unroutable']) ? $context['results']['attachments_unroutable'] : 0) + 1;
      $context['results']['unrouted_ext'][$kind][$ext] = (isset($context['results']['unrouted_ext'][$kind][$ext]) ? $context['results']['unrouted_ext'][$kind][$ext] : 0) + 1;
      $context['results']['errors'][] = "Attachment {$row->ID}: no configured field on {$parent_entity_type}/{$bundle} accepts .{$ext} ({$row->post_mime_type}); skipped.";
      continue;
    }

    // Deterministic, collision-free destination: keep the Y/m structure,
    // prefix the basename with the WP attachment ID. Private-forum posts get
    // private:// so entity_forum_file_download() gates the file; everything
    // else stays public:// (served directly). Chosen up front rather than
    // left to the post-save re-scheme, which would otherwise copy every
    // private forum's file into public:// and immediately move it again.
    $subdir = dirname($row->attached_file);
    $forum_id = entity_forum_post_forum_id($parent_entity_type, $parent_id);
    $scheme = ($forum_id && file_stream_wrapper_valid_scheme('private')
      && db_query('SELECT visibility FROM {entity_forum_forum} WHERE forum_id = :id', array(':id' => $forum_id))->fetchField() === 'private')
      ? 'private' : 'public';
    $destination = $scheme . '://forum-attachments/' . ($subdir !== '.' ? $subdir . '/' : '') . $row->ID . '-' . basename($row->attached_file);

    $existing_fid = entity_forum_importer_map_get('file', $row->ID);
    $file = $existing_fid ? file_load($existing_fid) : FALSE;
    if (!$file) {
      $file = entity_forum_importer_wpbb_save_file($source, $destination, array(
        'filename' => basename($row->attached_file),
        'filemime' => $row->post_mime_type,
        'uid' => entity_forum_importer_wpbb_uid_from_wp($row->post_author),
        'timestamp' => entity_forum_importer_wpbb_timestamp($row->post_date_gmt, $row->post_date),
      ));
      if (!$file) {
        $context['results']['errors'][] = "Attachment {$row->ID}: copy to {$destination} failed; skipped.";
        continue;
      }
      entity_forum_importer_map_set('file', $row->ID, $file->fid);
    }

    if (!entity_forum_importer_wpbb_attach_file($file, $parent_entity_type, $parent_id, $field_name)) {
      $context['results']['errors'][] = "Attachment {$row->ID}: parent {$parent_entity_type} {$parent_id} could not be loaded; skipped.";
      continue;
    }
    $context['results']['attachments'] = (isset($context['results']['attachments']) ? $context['results']['attachments'] : 0) + 1;
  }

  $context['message'] = t('Imported @count of @total attachments...', array(
    '@count' => $context['sandbox']['progress'],
    '@total' => $context['sandbox']['max'],
  ));
  $context['finished'] = min(1, $context['sandbox']['progress'] / $context['sandbox']['max']);
}

/**
 * Batch operation: import member forum pictures (Basic User Avatars).
 *
 * The source site's "Basic User Avatars" plugin stores each member's
 * avatar in {usermeta} key 'basic_user_avatar' as a serialized array of
 * size => URL, with 'full' the original. This step seeds that image as
 * the member's entity_forum forum picture: the local uploads copy is used
 * when present, otherwise the file is fetched over HTTP from the old site
 * (needed for a live import, where the uploads directory is not local).
 *
 * Policy: only migrated members (field_wp_guid) get one; a member's own
 * uploaded picture is never overwritten; and re-runs skip already-imported
 * avatars via the migrate map ('user_avatar' key), so it stays a one-time
 * seed even if a member later changes or removes their picture.
 *
 * @param int $limit
 *   Members processed per batch step (kept modest, HTTP fetches are slow).
 */
function entity_forum_importer_wpbb_batch_avatars($limit, &$context) {
  $importer_config = config('entity_forum_importer_wpbb.settings');
  $uploads_dir = rtrim((string) $importer_config->get('import_source_dir'), '/\\');

  $wp = acuity_wpmc_get_database();
  if (!$wp) {
    $context['results']['errors'][] = 'Avatars: WordPress database connection lost.';
    return;
  }
  $p = entity_forum_importer_wpbb_prefix();

  if (empty($context['sandbox'])) {
    $context['sandbox']['progress'] = 0;
    $context['sandbox']['last_uid'] = 0;
    $context['sandbox']['max'] = max(1, (int) $wp->query("SELECT COUNT(*) FROM {$p}usermeta WHERE meta_key = 'basic_user_avatar' AND meta_value <> ''")->fetchField());
  }

  $rows = $wp->query("SELECT user_id, meta_value FROM {$p}usermeta WHERE meta_key = 'basic_user_avatar' AND meta_value <> '' AND user_id > :last ORDER BY user_id ASC LIMIT " . (int) $limit, array(
    ':last' => $context['sandbox']['last_uid'],
  ))->fetchAll();

  if (!$rows) {
    $context['finished'] = 1;
    return;
  }

  foreach ($rows as $row) {
    $context['sandbox']['progress']++;
    $context['sandbox']['last_uid'] = $row->user_id;

    // Already imported this member's avatar? Re-runs skip it.
    if (entity_forum_importer_map_get('user_avatar', $row->user_id)) {
      continue;
    }

    // Map the WordPress user to a migrated Backdrop account; skip members
    // who were not migrated (no field_wp_guid), they cannot own a picture.
    $uid = db_table_exists('field_data_field_wp_guid')
      ? (int) db_query("SELECT entity_id FROM {field_data_field_wp_guid} WHERE entity_type = 'user' AND field_wp_guid_value = :guid", array(':guid' => $row->user_id))->fetchField()
      : 0;
    if ($uid <= 0 || !($account = user_load($uid))) {
      continue;
    }

    // Never overwrite a member's own uploaded picture.
    if (entity_forum_user_avatar_fid($account)) {
      continue;
    }

    $val = @unserialize($row->meta_value);
    $url = (is_array($val) && !empty($val['full'])) ? $val['full'] : '';
    if ($url === '') {
      $context['results']['errors'][] = "Avatar (wp user {$row->user_id}): no 'full' image URL; skipped.";
      continue;
    }

    $relative = preg_replace('#^.*/wp-content/uploads/#', '', $url);
    $destination = 'public://entity_forum/avatars/wp-' . (int) $row->user_id . '-' . basename(rawurldecode($relative));

    // Prefer the local uploads copy; fall back to fetching over HTTP.
    $file = FALSE;
    $local = ($uploads_dir !== '' && $relative !== $url) ? $uploads_dir . '/' . rawurldecode($relative) : '';
    if ($local !== '' && is_file($local)) {
      $file = entity_forum_importer_wpbb_save_file($local, $destination, array('uid' => $account->uid));
    }
    else {
      $file = entity_forum_importer_wpbb_fetch_file($url, $destination, array('uid' => $account->uid));
    }
    if (!$file) {
      $context['results']['avatars_missing'] = (isset($context['results']['avatars_missing']) ? $context['results']['avatars_missing'] : 0) + 1;
      $context['results']['errors'][] = "Avatar (wp user {$row->user_id}): could not copy or fetch {$url}; skipped.";
      continue;
    }

    // Seed as the member's forum picture (file_usage + account data).
    entity_forum_avatar_save($account, $file->fid);
    entity_forum_importer_map_set('user_avatar', $row->user_id, $file->fid);
    $context['results']['avatars'] = (isset($context['results']['avatars']) ? $context['results']['avatars'] : 0) + 1;
  }

  $context['message'] = t('Imported @count of @total forum pictures...', array(
    '@count' => $context['sandbox']['progress'],
    '@total' => $context['sandbox']['max'],
  ));
  $context['finished'] = min(1, $context['sandbox']['progress'] / $context['sandbox']['max']);
}

/**
 * Batch operation: rewrite old-site upload URLs inside imported content.
 *
 * Finds absolute URLs in topic/reply bodies that point at the old live
 * site's wp-content/uploads (e.g. inline images), copies each referenced
 * file from the local uploads directory into
 * public://forum-attachments/inline/ (preserving its subpath), and
 * rewrites the URL to the local site-relative path. Files that cannot be
 * found locally are left untouched (the live URL keeps working) and
 * reported.
 */
function entity_forum_importer_wpbb_batch_rewrite(&$context) {
  $config = config('entity_forum_importer_wpbb.settings');
  $uploads_dir = rtrim((string) $config->get('import_source_dir'), '/\\');
  $old_base_url = trim((string) $config->get('old_base_url'));
  if ($uploads_dir === '' || !is_dir($uploads_dir) || $old_base_url === '') {
    $context['results']['errors'][] = 'URL rewrite: import source directory or old site base URL not configured - step skipped.';
    return;
  }
  $host = parse_url($old_base_url, PHP_URL_HOST);
  if (!$host) {
    $context['results']['errors'][] = 'URL rewrite: old site base URL is invalid - step skipped.';
    return;
  }

  // Match http/https and www/non-www variants of the configured host.
  $bare_host = preg_replace('/^www\./i', '', $host);
  $pattern = '#https?://(?:www\.)?' . preg_quote($bare_host, '#') . '/wp-content/uploads/([^\s"\'<>?\#]+)#i';

  $rewritten_entities = 0;
  foreach (array('entity_forum_topic', 'entity_forum_reply') as $entity_type) {
    // The body is the entity_forum_body field now. Find posts whose stored
    // body references the old uploads path (querying the field storage table
    // directly, as this step already does for {file_managed}), then rewrite in
    // place with field_attach_update(), no full entity save, so timestamps
    // and the private-forum re-scheme are left untouched, exactly as the old
    // surgical db_update() on the content column did.
    $ids = db_query("SELECT entity_id FROM {field_data_entity_forum_body} WHERE entity_type = :et AND deleted = 0 AND entity_forum_body_value LIKE :like", array(
      ':et' => $entity_type,
      ':like' => '%wp-content/uploads/%',
    ))->fetchCol();
    if (!$ids) {
      continue;
    }

    foreach (entity_load($entity_type, $ids) as $entity) {
      $items = field_get_items($entity_type, $entity, 'entity_forum_body');
      if (empty($items[0]['value'])) {
        continue;
      }
      $content = $items[0]['value'];
      $changed = FALSE;
      $new_content = preg_replace_callback($pattern, function ($matches) use ($uploads_dir, $entity_type, $entity, &$changed, &$context) {
        $relative = rawurldecode($matches[1]);
        $source = $uploads_dir . '/' . $relative;
        if (!file_exists($source)) {
          // Log WHICH url is missing, not just a count, otherwise the finish
          // message's "see warnings" points at nothing. Left as a live URL to
          // the old site (its file is content, baked into the body text).
          $context['results']['rewrite_missing'] = (isset($context['results']['rewrite_missing']) ? $context['results']['rewrite_missing'] : 0) + 1;
          $context['results']['errors'][] = "Inline file not found for {$entity_type} {$entity->id()}: {$matches[0]} (looked in {$source}); left as a live URL to the old site.";
          // Include the new post's URL: it makes the post findable on the new
          // site and hints where the file should have ended up. Absolute, from
          // the entity's own uri() (topic/N, or topic/N#reply-M for a reply).
          $uri = $entity->uri();
          $post_url = url($uri['path'], (isset($uri['options']) ? $uri['options'] : array()) + array('absolute' => TRUE));
          entity_forum_importer_wpbb_note_missing($context, "Inline  {$entity_type} #{$entity->id()}  post: {$post_url}  missing: {$matches[0]}");
          return $matches[0];
        }

        $destination = 'public://forum-attachments/inline/' . $relative;
        // Deterministic URI: reuse the managed file if a previous run (or
        // another post referencing the same file) already created it.
        $fid = db_query('SELECT fid FROM {file_managed} WHERE uri = :uri', array(':uri' => $destination))->fetchField();
        $file = $fid ? file_load($fid) : FALSE;
        if (!$file) {
          $file = entity_forum_importer_wpbb_save_file($source, $destination, array(
            'filename' => basename($relative),
          ));
          if (!$file) {
            return $matches[0];
          }
        }

        entity_forum_importer_wpbb_add_usage($file, $entity_type, $entity->id());
        $changed = TRUE;
        // Site-relative URL so the content survives domain changes.
        return parse_url(file_create_url($file->uri), PHP_URL_PATH);
      }, $content);

      if ($changed && $new_content !== $content) {
        $entity->entity_forum_body[LANGUAGE_NONE][0]['value'] = $new_content;
        field_attach_update($entity_type, $entity);
        $rewritten_entities++;
      }
    }
    entity_get_controller($entity_type)->resetCache();
  }

  $context['results']['rewritten'] = $rewritten_entities;
  $context['message'] = t('Rewrote old-site upload URLs.');
}

/**
 * Copies a source file into the files directory as a managed, permanent
 * File entity.
 *
 * @param string $source
 *   Absolute local path of the source file.
 * @param string $destination
 *   Destination stream URI (public://...). Existing files are replaced,
 *   keeping the URI deterministic for idempotent re-runs.
 * @param array $values
 *   Optional File entity values: filename, filemime, uid, timestamp.
 *
 * @return File|false
 *   The saved managed file, or FALSE on copy failure.
 */
function entity_forum_importer_wpbb_save_file($source, $destination, array $values = array()) {
  $directory = backdrop_dirname($destination);
  if (!file_prepare_directory($directory, FILE_CREATE_DIRECTORY)) {
    return FALSE;
  }
  $uri = file_unmanaged_copy($source, $destination, FILE_EXISTS_REPLACE);
  if (!$uri) {
    return FALSE;
  }

  // A managed-file row for this exact URI may already exist — e.g. a re-import
  // after the migrate map was cleared but {file_managed} was not (the importer
  // saves permanent files, which file_cron never garbage-collects). The URI
  // carries the source ID, so a row at this URI IS this same attachment; reuse
  // it instead of INSERTing and hitting the uri unique key (1062). The copy
  // above has already refreshed the bytes on disk.
  $existing = file_load_multiple(array(), array('uri' => $uri));
  if ($existing) {
    return reset($existing);
  }

  $values += array(
    'filename' => basename($uri),
    'filemime' => file_get_mimetype($uri),
    'uid' => 1,
    'timestamp' => REQUEST_TIME,
  );
  $file = entity_create('file', array(
    'uri' => $uri,
    'filename' => $values['filename'],
    'filemime' => $values['filemime'],
    'filesize' => filesize($source),
    'uid' => $values['uid'],
    'timestamp' => $values['timestamp'],
    'status' => FILE_STATUS_PERMANENT,
  ));
  file_save($file);
  return $file;
}

/**
 * Fetches a remote file over HTTP into a managed, permanent File entity.
 *
 * Used when the source file is not in the local uploads directory, most
 * importantly a live import, where the uploads folder is not mounted
 * locally and the file must be pulled from the old site over the network.
 *
 * @param string $url
 *   Absolute http/https URL of the source file.
 * @param string $destination
 *   Destination stream URI (public://...). Deterministic for idempotency.
 * @param array $values
 *   Optional File entity values: filename, filemime, uid, timestamp.
 *
 * @return File|false
 *   The saved managed file, or FALSE on any failure (non-200, empty body,
 *   directory or write error).
 */
function entity_forum_importer_wpbb_fetch_file($url, $destination, array $values = array()) {
  $response = backdrop_http_request($url, array('timeout' => 30));
  if (empty($response->code) || $response->code != 200 || empty($response->data)) {
    return FALSE;
  }
  $directory = backdrop_dirname($destination);
  if (!file_prepare_directory($directory, FILE_CREATE_DIRECTORY)) {
    return FALSE;
  }
  $uri = file_unmanaged_save_data($response->data, $destination, FILE_EXISTS_REPLACE);
  if (!$uri) {
    return FALSE;
  }
  $values += array(
    'filename' => basename($uri),
    'filemime' => file_get_mimetype($uri),
    'uid' => 1,
    'timestamp' => REQUEST_TIME,
  );
  $file = entity_create('file', array(
    'uri' => $uri,
    'filename' => $values['filename'],
    'filemime' => $values['filemime'],
    'filesize' => strlen($response->data),
    'uid' => $values['uid'],
    'timestamp' => $values['timestamp'],
    'status' => FILE_STATUS_PERMANENT,
  ));
  file_save($file);
  return $file;
}

/**
 * Registers a file usage for a file referenced from inside post content.
 *
 * Inline images are NOT attachments and deliberately do not go in a field:
 * their URL is baked into the post body as text, so the body is the reference.
 * This row exists only to mark the file as in use, so nothing garbage-collects
 * a file a post is displaying.
 *
 * It is written under this module's own name, never 'file', and that matters:
 * entity_forum re-schemes 'file' usages when a forum's privacy changes, which
 * is safe for a field (the formatter resolves the URI at render time) and
 * ruinous for an inline image (the URL is already written into the text and
 * would then point at nothing). Keeping these rows out of that set is what
 * stops a privacy change from silently breaking every inline image in the
 * forum.
 *
 * file_usage_add() increments a counter on every call, so idempotent re-runs
 * must check for an existing row first.
 *
 * @param File $file
 *   The managed file.
 * @param string $entity_type
 *   entity_forum_topic or entity_forum_reply.
 * @param int $entity_id
 *   The entity ID whose content references the file.
 */
function entity_forum_importer_wpbb_add_usage($file, $entity_type, $entity_id) {
  $exists = db_query('SELECT 1 FROM {file_usage} WHERE fid = :fid AND module = :module AND type = :type AND id = :id', array(
    ':fid' => $file->fid,
    ':module' => 'entity_forum',
    ':type' => $entity_type,
    ':id' => $entity_id,
  ))->fetchField();
  if (!$exists) {
    file_usage_add($file, 'entity_forum', $entity_type, $entity_id);
  }
}

/**
 * Returns a forum post's bundle (its topic type).
 *
 * The bundle decides which field instances exist on the post, so attachment
 * routing needs it. Read from the row rather than the loaded entity: this runs
 * once per attachment and the entity is loaded again to save it anyway.
 *
 * @param string $entity_type
 *   entity_forum_topic or entity_forum_reply.
 * @param int $id
 *   The post's entity ID.
 *
 * @return string
 *   The bundle name, or '' if the post is gone.
 */
function entity_forum_importer_wpbb_post_bundle($entity_type, $id) {
  $table = $entity_type === 'entity_forum_topic' ? 'entity_forum_topic' : 'entity_forum_reply';
  $key = $entity_type === 'entity_forum_topic' ? 'topic_id' : 'reply_id';
  return (string) db_query("SELECT type FROM {" . $table . "} WHERE {$key} = :id", array(':id' => $id))->fetchField();
}

/**
 * Lists the attachment-capable fields on one post bundle, with their extensions.
 *
 * Every image or file field instanced on the given entity type and bundle is a
 * candidate destination for an attachment; which one a given file lands in is
 * decided from these by entity_forum_importer_wpbb_attachment_field(). Also used
 * by the asset scan to map each referenced extension to the field that would
 * receive it, so the two never disagree.
 *
 * @param string $entity_type
 *   entity_forum_topic or entity_forum_reply.
 * @param string $bundle
 *   The post's bundle (a topic type).
 *
 * @return array
 *   field_name => array('type' => 'image'|'file', 'exts' => array of lower-case
 *   extensions, 'label' => instance label). Fields with no allowed extensions
 *   are omitted; empty when the bundle has no image/file field at all.
 */
function entity_forum_importer_wpbb_bundle_attachment_fields($entity_type, $bundle) {
  $fields = array();
  foreach (field_info_instances($entity_type, $bundle) as $field_name => $instance) {
    $field = field_info_field($field_name);
    if (!$field || !in_array($field['type'], array('image', 'file'), TRUE)) {
      continue;
    }
    $exts = isset($instance['settings']['file_extensions'])
      ? preg_split('/\s+/', backdrop_strtolower(trim($instance['settings']['file_extensions'])), -1, PREG_SPLIT_NO_EMPTY)
      : array();
    if (!$exts) {
      continue;
    }
    $fields[$field_name] = array(
      'type' => $field['type'],
      'exts' => $exts,
      'label' => $instance['label'],
    );
  }
  return $fields;
}

/**
 * Chooses the field an attachment belongs in, by the site's own field config.
 *
 * **Routing is decided entirely by each field's allowed extensions** - the site
 * owns its fields and this module keeps no mime list. Every image or file field
 * on the post's bundle is a candidate; the winner is the MOST SPECIFIC field
 * that accepts the extension, so a dedicated field claims its kind ahead of a
 * catch-all one: a "Documents" field allowing only "pdf" beats a "Files" field
 * allowing twenty extensions, and a "Videos" field allowing "mp4 mov" beats it
 * for videos (letting the owner give those files a playable formatter). For an
 * extension that image and file fields share, an image-type field is preferred,
 * since only it carries image styles. Ties break on the field name, so routing
 * is deterministic.
 *
 * A file no field accepts returns FALSE and is reported (not copied), so the
 * owner adds a field allowing that extension and re-runs; the import is
 * idempotent, so only the previously-missed files are then copied. HEIC needs
 * no special case here: it lands wherever the owner listed "heic".
 *
 * @param string $filename
 *   The source filename, for its extension.
 * @param string $entity_type
 *   entity_forum_topic or entity_forum_reply.
 * @param string $bundle
 *   The post's bundle (a topic type).
 *
 * @return string|false
 *   The field name to import into, or FALSE when no field on the bundle accepts
 *   this extension.
 */
function entity_forum_importer_wpbb_attachment_field($filename, $entity_type, $bundle) {
  $extension = backdrop_strtolower(pathinfo($filename, PATHINFO_EXTENSION));
  if ($extension === '') {
    return FALSE;
  }

  $candidates = array();
  foreach (entity_forum_importer_wpbb_bundle_attachment_fields($entity_type, $bundle) as $field_name => $info) {
    if (in_array($extension, $info['exts'], TRUE)) {
      $candidates[$field_name] = $info;
    }
  }
  if (!$candidates) {
    return FALSE;
  }

  // Prefer image-type fields (they carry image styles) whenever any accepts it.
  $image_only = array_filter($candidates, function ($info) {
    return $info['type'] === 'image';
  });
  if ($image_only) {
    $candidates = $image_only;
  }

  // Most specific wins: fewest allowed extensions, field name breaking ties.
  uksort($candidates, function ($a, $b) use ($candidates) {
    $diff = count($candidates[$a]['exts']) - count($candidates[$b]['exts']);
    return $diff !== 0 ? $diff : strcmp($a, $b);
  });
  return key($candidates);
}

/**
 * Appends an imported file to a post's attachment field, exactly once.
 *
 * Writes the file as an ordinary field value rather than a bare {file_usage}
 * row, so an imported attachment is editable afterwards, the widget shows it,
 * the member can remove or replace it, and core keeps file_usage in step. The
 * old bare-usage import had no UI at all: whatever it wrote was frozen onto
 * the post forever.
 *
 * Saving the post is also what puts the file in the right scheme, the private
 * forums' files are moved by entity_forum_rescheme_post_files() on save.
 *
 * @param File $file
 *   The managed file.
 * @param string $entity_type
 *   entity_forum_topic or entity_forum_reply.
 * @param int $entity_id
 *   The post's entity ID.
 * @param string $field_name
 *   The field to append to.
 *
 * @return bool
 *   TRUE when attached (or already present), FALSE when the post vanished.
 */
function entity_forum_importer_wpbb_attach_file($file, $entity_type, $entity_id, $field_name) {
  $entity = entity_load($entity_type, $entity_id);
  if (!$entity) {
    return FALSE;
  }
  $items = isset($entity->{$field_name}[LANGUAGE_NONE]) ? $entity->{$field_name}[LANGUAGE_NONE] : array();

  // Idempotent: a re-run must not stack a second copy on the post.
  foreach ($items as $item) {
    if (isset($item['fid']) && (int) $item['fid'] === (int) $file->fid) {
      return TRUE;
    }
  }

  $field = field_info_field($field_name);
  $value = array('fid' => $file->fid, 'display' => 1, 'description' => '');
  if ($field['type'] === 'image') {
    // Alt text is required by some formatters and absent from the source;
    // the filename is the only thing bbPress knew about the picture.
    $value += array('alt' => $file->filename, 'title' => '');
  }
  // file_field_update() (invoked on save) reads $entity->original to diff file
  // usage; a programmatic save leaves it unset, tripping an "Undefined property
  // ...::$original" notice and skipping the diff. We only ever append here, so
  // the entity as loaded (pre-append) is the correct original. Clone before
  // mutating the field so the diff sees the real prior file set.
  if (!isset($entity->original)) {
    $entity->original = clone $entity;
  }
  $items[] = $value;
  $entity->{$field_name}[LANGUAGE_NONE] = $items;
  $entity->save();
  return TRUE;
}

/**
 * Batch operation: rebuild denormalized topic statistics, chunked.
 *
 * Recomputes reply_count / last_reply_id / last_active_time for every
 * topic from the imported data (the source's own counters are not trusted).
 *
 * @param int $limit
 *   Topics per batch step.
 */
function entity_forum_importer_wpbb_batch_stats($limit, &$context) {
  if (empty($context['sandbox'])) {
    $context['sandbox']['last_id'] = 0;
    $context['sandbox']['max'] = max(1, (int) db_query('SELECT COUNT(topic_id) FROM {entity_forum_topic}')->fetchField());
    $context['sandbox']['progress'] = 0;
  }

  $topic_ids = db_query_range('SELECT topic_id FROM {entity_forum_topic} WHERE topic_id > :last ORDER BY topic_id ASC', 0, $limit, array(
    ':last' => $context['sandbox']['last_id'],
  ))->fetchCol();

  if (!$topic_ids) {
    $context['finished'] = 1;
    return;
  }

  foreach ($topic_ids as $topic_id) {
    entity_forum_topic_recalculate_stats((int) $topic_id);
    $context['sandbox']['progress']++;
    $context['sandbox']['last_id'] = $topic_id;
  }

  $context['results']['stats'] = $context['sandbox']['progress'];
  $context['message'] = t('Rebuilt statistics for @count of @total topics...', array(
    '@count' => $context['sandbox']['progress'],
    '@total' => $context['sandbox']['max'],
  ));
  $context['finished'] = min(1, $context['sandbox']['progress'] / $context['sandbox']['max']);
}

/**
 * Collects sticky topic IDs from the source.
 *
 * bbPress stores per-forum stickies as a serialized array in the
 * _bbp_sticky_topics meta on each forum post, and site-wide "super
 * stickies" in the _bbp_super_sticky_topics option.
 *
 * @param DatabaseConnection $wp
 *   Connection to the WordPress database.
 *
 * @return array
 *   WordPress topic IDs that are sticky.
 */
function entity_forum_importer_wpbb_sticky_topic_ids($wp) {
  $p = entity_forum_importer_wpbb_prefix();
  $sticky = array();

  $metas = $wp->query("SELECT meta_value FROM {$p}postmeta WHERE meta_key = '_bbp_sticky_topics'")->fetchCol();
  foreach ($metas as $meta) {
    $ids = @unserialize($meta);
    if (is_array($ids)) {
      $sticky = array_merge($sticky, array_map('intval', $ids));
    }
  }

  $option = $wp->query("SELECT option_value FROM {$p}options WHERE option_name = '_bbp_super_sticky_topics'")->fetchField();
  if ($option) {
    $ids = @unserialize($option);
    if (is_array($ids)) {
      $sticky = array_merge($sticky, array_map('intval', $ids));
    }
  }

  return array_unique($sticky);
}

/**
 * Batch finished callback: reports what was imported.
 */
function entity_forum_importer_wpbb_batch_finished($success, $results, $operations) {
  if ($success) {
    backdrop_set_message(t('BBForum migration finished: @forums forums, @topics topics, @replies replies imported; @threaded replies threaded; @attachments attachments copied; @rewritten posts had upload URLs rewritten; statistics rebuilt for @stats topics.', array(
      '@forums' => isset($results['forums']) ? $results['forums'] : 0,
      '@topics' => isset($results['topics']) ? $results['topics'] : 0,
      '@replies' => isset($results['replies']) ? $results['replies'] : 0,
      '@threaded' => isset($results['threaded']) ? $results['threaded'] : 0,
      '@attachments' => isset($results['attachments']) ? $results['attachments'] : 0,
      '@rewritten' => isset($results['rewritten']) ? $results['rewritten'] : 0,
      '@stats' => isset($results['stats']) ? $results['stats'] : 0,
    )));
    if (!empty($results['attachments_missing']) || !empty($results['rewrite_missing'])) {
      backdrop_set_message(t('@a attachment file(s) and @r inline file(s) were not found in the source uploads directory. !link', array(
        '@a' => isset($results['attachments_missing']) ? $results['attachments_missing'] : 0,
        '@r' => isset($results['rewrite_missing']) ? $results['rewrite_missing'] : 0,
        '!link' => l(t('See the Missing files report'), 'admin/config/acuity-migration/wordpress/bbforum/report'),
      )), 'warning');
    }
  }
  else {
    backdrop_set_message(t('BBForum migration finished with an error.'), 'error');
  }

  // Persist the missing-files list so it outlives this one-shot results page:
  // stored in state (recreated each run, never appended) and shown under the
  // "Missing files" tab with a downloadable text file. A run that finds nothing
  // missing clears any previous report.
  if (!empty($results['missing_files'])) {
    state_set('entity_forum_importer_missing_files', array(
      'time' => REQUEST_TIME,
      'lines' => $results['missing_files'],
    ));
  }
  else {
    state_del('entity_forum_importer_missing_files');
  }

  // Link to the forum fields admin, opened in a new tab so acting on the
  // extension/size notes below does not lose this results page. Imports land on
  // the default topic type, so this is its Manage fields screen; its Replies
  // tab sits alongside.
  $fields_link = l(t('Manage the forum fields (opens in a new tab)'),
    'admin/structure/entity-forum/topic-types/' . str_replace('_', '-', ENTITY_FORUM_TOPIC_TYPE_DEFAULT) . '/fields',
    array('attributes' => array('target' => '_blank', 'rel' => 'noopener')));

  // Actionable: which extensions were skipped for want of a field that accepts
  // them, printed as one plain space-separated list - exactly the format a
  // field's "Allowed file extensions" setting wants, so it copy-pastes straight
  // in. Routing is now by any field's extensions, so there is no fixed image/
  // file split to report: the owner adds a field (image for pictures, file for
  // the rest) allowing these on the topic type AND its replies. Shown whether or
  // not the run fully succeeded; the re-run only copies what was missed.
  if (!empty($results['unrouted_ext'])) {
    ksort($results['unrouted_ext']);
    $total = array_sum($results['unrouted_ext']);
    $exts = array_keys($results['unrouted_ext']);
    $message = t('@count attachment(s) were skipped because no field on the topic type or its replies accepts their extension. Add a field allowing the extension(s) <code>@exts</code> to the topic type AND its replies - an image field for pictures (so they get thumbnails), a file field for the rest - then re-run the import; files already imported are skipped, so only the missed ones are copied.', array(
      '@count' => $total,
      '@exts' => implode(' ', $exts),
    ));
    if (array_intersect(array('heic', 'heif'), $exts)) {
      $message .= ' ' . t('Note: HEIC/HEIF are iPhone photo formats Backdrop\'s default image toolkit cannot make thumbnails from, so put them on a FILE field unless the server has an ImageMagick/HEIF toolkit.');
    }
    backdrop_set_message($message . '<p>' . $fields_link . '</p>', 'warning');
  }

  // Size heads-up: the importer attaches via the API, which bypasses the field's
  // max upload size, so oversized files import fine here, but a member editing
  // the post later would be blocked from re-saving unless the field (and PHP)
  // allow the size. Report the largest so the owner can set the limits.
  if (!empty($results['attachment_max_bytes'])) {
    backdrop_set_message(t('The largest attachment in this import is @size (@name). Make sure your image and file fields\' <em>Maximum upload size</em> - and PHP\'s <code>upload_max_filesize</code> / <code>post_max_size</code> - allow at least this, or members will be blocked from re-saving these posts.', array(
      '@size' => format_size($results['attachment_max_bytes']),
      '@name' => $results['attachment_max_name'],
    )) . ' ' . $fields_link, 'status');
  }

  if (!empty($results['errors'])) {
    $shown = array_slice($results['errors'], 0, 10);
    foreach ($shown as $error) {
      backdrop_set_message(check_plain($error), 'warning');
    }
    if (count($results['errors']) > 10) {
      backdrop_set_message(t('...and @count more warnings (see watchdog).', array('@count' => count($results['errors']) - 10)), 'warning');
    }
    foreach ($results['errors'] as $error) {
      watchdog('entity_forum_importer', '@error', array('@error' => $error), WATCHDOG_WARNING);
    }
  }
}

/**
 * Records one missing-file line for the report, capped to bound memory.
 *
 * The detailed list is a convenience: the authoritative counts
 * (attachments_missing / rewrite_missing) and the full per-file watchdog log
 * are unaffected, so a pathological all-missing run (e.g. a wrong uploads_dir)
 * cannot bloat the batch context or the {state} row, it stops recording detail
 * past the cap and notes the overflow instead.
 *
 * @param array $context
 *   The batch context, by reference.
 * @param string $line
 *   The report line to record.
 */
function entity_forum_importer_wpbb_note_missing(&$context, $line) {
  $context['results'] += array('missing_files' => array());
  $count = count($context['results']['missing_files']);
  if ($count < ENTITY_FORUM_IMPORTER_WPBB_MISSING_REPORT_CAP) {
    $context['results']['missing_files'][] = $line;
  }
  elseif ($count == ENTITY_FORUM_IMPORTER_WPBB_MISSING_REPORT_CAP) {
    $context['results']['missing_files'][] = '... (list capped at ' . ENTITY_FORUM_IMPORTER_WPBB_MISSING_REPORT_CAP . '; see the counts above and watchdog for the rest)';
  }
}

/**
 * Page callback: the "Missing files" report tab.
 *
 * Shows the source files the last import referenced but could not find (missing
 * attachments and inline images), from the state written by the finish handler,
 * with a link to download the list as plain text. The list is recreated on
 * every run, so it always reflects the latest import.
 *
 * @return array
 *   A render array.
 */
function entity_forum_importer_wpbb_missing_report() {
  $report = state_get('entity_forum_importer_missing_files');
  if (empty($report['lines'])) {
    return array('#markup' => '<p>' . t('The last import reported no missing files (or no import has run yet).') . '</p>');
  }
  return array(
    'intro' => array(
      '#markup' => '<p>' . t('@count file(s) referenced by imported content were not found in the source, from the import on @time. Each is left as-is (attachments skipped, inline images kept as live URLs to the old site).', array(
        '@count' => count($report['lines']),
        '@time' => format_date($report['time'], 'short'),
      )) . ' ' . l(t('Download as text'), 'admin/config/acuity-migration/wordpress/bbforum/report/download') . '</p>',
    ),
    'list' => array(
      '#markup' => '<pre style="white-space:pre-wrap">' . check_plain(implode("\n", $report['lines'])) . '</pre>',
    ),
  );
}

/**
 * Page callback: download the missing-files report as a text file.
 *
 * Streams the stored list with attachment headers so it saves as a .txt. Access
 * is gated by the menu item, so no separate file-download hook is needed.
 */
function entity_forum_importer_wpbb_missing_report_download() {
  $report = state_get('entity_forum_importer_missing_files');
  $lines = !empty($report['lines']) ? $report['lines'] : array();
  $generated = !empty($report['time']) ? format_date($report['time'], 'custom', 'Y-m-d H:i') : t('never');
  $text = 'Entity Forum importer - missing source files' . "\n"
    . 'Generated: ' . $generated . "\n"
    . str_repeat('=', 60) . "\n\n"
    . implode("\n", $lines) . "\n";

  backdrop_add_http_header('Content-Type', 'text/plain; charset=utf-8');
  backdrop_add_http_header('Content-Disposition', 'attachment; filename="entity-forum-missing-files.txt"');
  print $text;
  backdrop_exit();
}

/**
 * Returns the URI of the asset-scan manifest file.
 *
 * @return string
 *   The public:// URI of the JSON manifest the scan writes and the prune reads.
 */
function entity_forum_importer_wpbb_manifest_uri() {
  return 'public://entity_forum_importer/asset-manifest.json';
}

/**
 * Scans the source WordPress database for every file the forum references.
 *
 * Read-only: touches no filesystem and imports nothing. It resolves the same
 * three classes of file the import itself copies, so the manifest it produces is
 * exactly the set the importer will look for -
 *   - attachments: WP 'attachment' posts parented to a topic/reply, path in
 *     _wp_attached_file;
 *   - inline: absolute old-site upload URLs inside topic/reply post_content
 *     (the same pattern the URL rewrite uses), which may be SIZED variants a
 *     post displays and so must be kept;
 *   - avatars: the 'full' image in each member's basic_user_avatar usermeta.
 * Sizes are best-effort from _wp_attachment_metadata where WordPress stored one
 * (absent on older sites and for inline images); the exact figure comes from the
 * prune step, which sees the files on disk.
 *
 * Deliberately records what the DB references, NOT what is present on any disk:
 * the scan can run against a live database while the files live elsewhere, so
 * "present or missing" is the prune step's job, against a real Source directory.
 *
 * @param object $connection
 *   The source WordPress database connection (acuity_wpmc_get_database()).
 *
 * @return array
 *   Scan structure: 'files' (deduped list of {path, ext, classes, size_est}),
 *   'by_type_ext' (per class/context extension tallies for the report),
 *   'counts', 'size_max', 'inline_scanned', 'old_base_url', 'generated'.
 */
function entity_forum_importer_wpbb_scan_assets($connection) {
  $p = entity_forum_importer_wpbb_prefix();
  $old_base_url = trim((string) config('entity_forum_importer_wpbb.settings')->get('old_base_url'));

  $files = array();
  $by_type_ext = array(
    'attachment' => array('topic' => array(), 'reply' => array()),
    'inline' => array('topic' => array(), 'reply' => array()),
    'avatar' => array('avatar' => array()),
  );
  $counts = array('attachment' => 0, 'inline' => 0, 'avatar' => 0);
  $size_max = array('bytes' => 0, 'name' => '');

  // Records one referenced file into the deduped set and the per-type tally. A
  // file referenced more than one way (an inline image that is also an
  // attachment, say) is one entry carrying every class it was seen in.
  $record = function ($relpath, $class, $context_kind, $size_est) use (&$files, &$by_type_ext, &$counts, &$size_max) {
    $relpath = ltrim((string) $relpath, '/');
    if ($relpath === '') {
      return;
    }
    $ext = backdrop_strtolower(pathinfo($relpath, PATHINFO_EXTENSION));
    if (!isset($files[$relpath])) {
      $files[$relpath] = array('path' => $relpath, 'ext' => $ext, 'classes' => array(), 'size_est' => 0);
    }
    $files[$relpath]['classes'][$class] = TRUE;
    if ($size_est > $files[$relpath]['size_est']) {
      $files[$relpath]['size_est'] = (int) $size_est;
    }
    $counts[$class]++;
    if (isset($by_type_ext[$class][$context_kind])) {
      $by_type_ext[$class][$context_kind][$ext] = (isset($by_type_ext[$class][$context_kind][$ext]) ? $by_type_ext[$class][$context_kind][$ext] : 0) + 1;
    }
    if ($size_est > $size_max['bytes']) {
      $size_max = array('bytes' => (int) $size_est, 'name' => basename($relpath));
    }
  };

  // 1. Attachments parented to a topic/reply; size from attachment metadata.
  $rows = $connection->query("SELECT par.post_type AS parent_type, a.ID,
      (SELECT meta_value FROM {$p}postmeta WHERE post_id = a.ID AND meta_key = '_wp_attached_file' LIMIT 1) AS attached_file,
      (SELECT meta_value FROM {$p}postmeta WHERE post_id = a.ID AND meta_key = '_wp_attachment_metadata' LIMIT 1) AS meta
    FROM {$p}posts a INNER JOIN {$p}posts par ON par.ID = a.post_parent
    WHERE a.post_type = 'attachment' AND par.post_type IN ('topic', 'reply')");
  foreach ($rows as $row) {
    if (empty($row->attached_file)) {
      continue;
    }
    $size = 0;
    if (!empty($row->meta)) {
      $meta = @unserialize($row->meta);
      if (is_array($meta) && !empty($meta['filesize'])) {
        $size = (int) $meta['filesize'];
      }
    }
    $record($row->attached_file, 'attachment', $row->parent_type, $size);
  }

  // 2. Inline upload URLs in bodies; needs the old base URL to know the host,
  //    matched exactly as the URL rewrite matches it.
  $inline_scanned = FALSE;
  $host = $old_base_url !== '' ? parse_url($old_base_url, PHP_URL_HOST) : '';
  if ($host) {
    $inline_scanned = TRUE;
    $bare_host = preg_replace('/^www\./i', '', $host);
    $pattern = '#https?://(?:www\.)?' . preg_quote($bare_host, '#') . '/wp-content/uploads/([^\s"\'<>?\#]+)#i';
    $rows = $connection->query("SELECT post_type, post_content FROM {$p}posts WHERE post_type IN ('topic', 'reply') AND post_content LIKE '%wp-content/uploads/%'");
    foreach ($rows as $row) {
      if (preg_match_all($pattern, $row->post_content, $m)) {
        foreach ($m[1] as $raw) {
          $record(rawurldecode($raw), 'inline', $row->post_type, 0);
        }
      }
    }
  }

  // 3. Avatars: the 'full' image of each member's Basic User Avatars entry.
  $rows = $connection->query("SELECT meta_value FROM {$p}usermeta WHERE meta_key = 'basic_user_avatar' AND meta_value <> ''");
  foreach ($rows as $row) {
    $val = @unserialize($row->meta_value);
    $url = (is_array($val) && !empty($val['full'])) ? $val['full'] : '';
    if ($url === '') {
      continue;
    }
    $relative = preg_replace('#^.*/wp-content/uploads/#', '', $url);
    if ($relative === $url) {
      // Not under wp-content/uploads; fall back to the URL path (best effort).
      $relative = ltrim((string) parse_url($url, PHP_URL_PATH), '/');
    }
    $record(rawurldecode($relative), 'avatar', 'avatar', 0);
  }

  ksort($files);
  return array(
    'generated' => REQUEST_TIME,
    'old_base_url' => $old_base_url,
    'inline_scanned' => $inline_scanned,
    'files' => array_values($files),
    'by_type_ext' => $by_type_ext,
    'counts' => $counts + array('files' => count($files)),
    'size_max' => $size_max,
  );
}

/**
 * Writes the manifest JSON from a scan, creating its directory.
 *
 * @param array $scan
 *   The structure from entity_forum_importer_wpbb_scan_assets().
 *
 * @return string|false
 *   The manifest URI on success, FALSE if the directory or write failed.
 */
function entity_forum_importer_wpbb_write_manifest($scan) {
  $uri = entity_forum_importer_wpbb_manifest_uri();
  $dir = backdrop_dirname($uri);
  if (!file_prepare_directory($dir, FILE_CREATE_DIRECTORY | FILE_MODIFY_PERMISSIONS)) {
    return FALSE;
  }
  $json = json_encode(array(
    'generated' => $scan['generated'],
    'old_base_url' => $scan['old_base_url'],
    'inline_scanned' => $scan['inline_scanned'],
    'total' => $scan['counts']['files'],
    'files' => $scan['files'],
  ), JSON_PRETTY_PRINT | JSON_UNESCAPED_SLASHES);
  return file_unmanaged_save_data($json, $uri, FILE_EXISTS_REPLACE) ? $uri : FALSE;
}

/**
 * Reads the manifest JSON back.
 *
 * @return array|false
 *   The decoded manifest (with a 'files' array), or FALSE if none/unreadable.
 */
function entity_forum_importer_wpbb_read_manifest() {
  $uri = entity_forum_importer_wpbb_manifest_uri();
  if (!is_file($uri)) {
    return FALSE;
  }
  $data = @json_decode(file_get_contents($uri), TRUE);
  return (is_array($data) && isset($data['files'])) ? $data : FALSE;
}

/**
 * Builds the planning report render array from a scan (or its stored summary).
 *
 * The headline value of the scan: before any field is built or file uploaded,
 * it shows which extensions appear on topics vs replies and maps each to the
 * field that WOULD receive it (via the same routing the import uses), flagging
 * any with no home so the owner can add a field first. Inline images and avatars
 * are listed separately because they never go into a field.
 *
 * @param array $scan
 *   A scan structure, or the lighter summary stored in state (same keys minus
 *   'files').
 *
 * @return array
 *   A render array.
 */
function entity_forum_importer_wpbb_scan_report($scan) {
  $build = array();
  $c = $scan['counts'];
  $build['summary'] = array(
    '#markup' => '<p>' . t('Last scan (@time) found <strong>@files</strong> distinct file(s) referenced by the forum: @a attachment reference(s), @i inline image reference(s), @v avatar(s).', array(
      '@files' => $c['files'],
      '@a' => $c['attachment'],
      '@i' => $c['inline'],
      '@v' => $c['avatar'],
      '@time' => format_date($scan['generated'], 'short'),
    )) . '</p>',
  );
  if (empty($scan['inline_scanned'])) {
    $build['inline_note'] = array(
      '#markup' => '<div class="messages warning">' . t('Inline images were NOT scanned: no <em>Old site base URL</em> is set. Set it on the Settings tab and re-scan to include images embedded in post bodies.') . '</div>',
    );
  }

  // Attachment routing preview against the default topic type and its replies.
  $bundle = ENTITY_FORUM_TOPIC_TYPE_DEFAULT;
  $topic_ext = $scan['by_type_ext']['attachment']['topic'];
  $reply_ext = $scan['by_type_ext']['attachment']['reply'];
  $all_ext = array_unique(array_merge(array_keys($topic_ext), array_keys($reply_ext)));
  sort($all_ext);
  // Column classes: 'ef-col-topic' tints the two topic columns so the three areas
  // of the table (extension, its topic mapping, its reply mapping) read as
  // distinct groups; 'ef-col-num' right-aligns the count columns. The "In topics"
  // cell is both. Headers are centred table-wide via the CSS below, which uses a
  // translucent wash for the tint so the row zebra-striping still shows through.
  $topic_col = array('class' => array('ef-col-topic'));
  $topic_num_col = array('class' => array('ef-col-topic', 'ef-col-num'));
  $num_col = array('class' => array('ef-col-num'));
  $rows = array();
  $unrouted = array();
  foreach ($all_ext as $ext) {
    $t_target = entity_forum_importer_wpbb_attachment_field('x.' . $ext, 'entity_forum_topic', $bundle);
    $r_target = entity_forum_importer_wpbb_attachment_field('x.' . $ext, 'entity_forum_reply', $bundle);
    $rows[] = array(
      $ext,
      array('data' => isset($topic_ext[$ext]) ? $topic_ext[$ext] : 0) + $topic_num_col,
      array('data' => $t_target ? $t_target : t('— none —')) + $topic_col,
      array('data' => isset($reply_ext[$ext]) ? $reply_ext[$ext] : 0) + $num_col,
      $r_target ? $r_target : t('— none —'),
    );
    if (!$t_target || !$r_target) {
      $unrouted[$ext] = TRUE;
    }
  }
  if ($rows) {
    $css = '.ef-scan-report th { text-align: center; }'
      . '.ef-scan-report td.ef-col-num { text-align: right; }'
      . '.ef-scan-report th.ef-col-topic, .ef-scan-report td.ef-col-topic { background-color: rgba(0, 0, 0, 0.05); }';
    $build['attach_head'] = array('#markup' => '<h3>' . t('Attachment files → fields') . '</h3>');
    $build['attach'] = array(
      '#theme' => 'table',
      '#header' => array(
        t('Extension'),
        array('data' => t('In topics')) + $topic_col,
        array('data' => t('Topic field')) + $topic_col,
        t('In replies'),
        t('Reply field'),
      ),
      '#rows' => $rows,
      '#attributes' => array('class' => array('ef-scan-report')),
      '#attached' => array(
        'css' => array($css => array('type' => 'inline')),
      ),
    );
    if ($unrouted) {
      ksort($unrouted);
      $build['attach_action'] = array(
        '#markup' => '<div class="messages warning">' . t('These extensions have no field yet on the topic type and/or its replies: <code>@exts</code>. Add a field (image for pictures, file for the rest) allowing them to the topic type AND its replies; they then import on the next run.', array(
          '@exts' => implode(' ', array_keys($unrouted)),
        )) . '</div>',
      );
    }
  }

  // Inline images stay in the body; no field needed, just the files on disk.
  $inline_ext = array();
  foreach (array('topic', 'reply') as $k) {
    foreach ($scan['by_type_ext']['inline'][$k] as $ext => $n) {
      $inline_ext[$ext] = (isset($inline_ext[$ext]) ? $inline_ext[$ext] : 0) + $n;
    }
  }
  if ($inline_ext) {
    ksort($inline_ext);
    $parts = array();
    foreach ($inline_ext as $ext => $n) {
      $parts[] = $ext . ' (' . $n . ')';
    }
    $build['inline'] = array(
      '#markup' => '<h3>' . t('Inline images') . '</h3><p>' . t('Kept in post bodies (copied into files/, never into a field): @list.', array('@list' => implode(', ', $parts))) . '</p>',
    );
  }

  // Size heads-up (best effort here; exact at prune).
  if (!empty($scan['size_max']['bytes'])) {
    $build['size'] = array(
      '#markup' => '<p>' . t('Largest referenced file (estimate from WordPress metadata): <strong>@size</strong> (@name). Set your fields\' <em>Maximum upload size</em> and PHP\'s upload limits to at least this; the prune step reports the exact figure from disk.', array(
        '@size' => format_size($scan['size_max']['bytes']),
        '@name' => $scan['size_max']['name'],
      )) . '</p>',
    );
  }
  else {
    $build['size'] = array(
      '#markup' => '<p>' . t('WordPress stored no file sizes, so no estimate is shown here; the prune step reports exact sizes from disk.') . '</p>',
    );
  }

  return $build;
}

/**
 * Batch operation: copy the manifest's files from Source to the Prune dir.
 *
 * A pure local filesystem copy - it neither reads the database nor knows how the
 * Source directory came to hold files (a dev download or a staging upload), so
 * the exact same step prunes a dev box or a server. Only files listed in the
 * manifest are copied, preserving their Y/m subpath, turning a full uploads tree
 * of tens of thousands of files into just the forum's referenced set.
 *
 * Reports the exact largest file and total bytes from disk (the authoritative
 * size figure the scan could only estimate), and buckets anything missing from
 * Source into "expected dead" (hm_bbpui staging/temp paths, which never had
 * permanent storage) versus real gaps worth chasing.
 *
 * @param int $limit
 *   Files to copy per batch step.
 * @param array $context
 *   The batch context, by reference.
 */
function entity_forum_importer_wpbb_batch_prune($limit, &$context) {
  // Batch core seeds this, but guard so the accumulator '+=' below is always on
  // an array (also keeps the step callable directly, e.g. from a test driver).
  $context += array('results' => array());
  $config = config('entity_forum_importer_wpbb.settings');
  $source = rtrim((string) $config->get('uploads_dir'), '/\\');
  $dest = rtrim((string) $config->get('prune_dest_dir'), '/\\');

  if ($source === '' || !is_dir($source)) {
    $context['results']['prune_error'] = 'Source directory not configured or not found.';
    $context['finished'] = 1;
    return;
  }
  if ($dest === '') {
    $context['results']['prune_error'] = 'Prune destination directory not configured.';
    $context['finished'] = 1;
    return;
  }

  if (empty($context['sandbox'])) {
    $manifest = entity_forum_importer_wpbb_read_manifest();
    if (!$manifest || empty($manifest['files'])) {
      $context['results']['prune_error'] = 'No manifest found. Run "Scan for assets" first.';
      $context['finished'] = 1;
      return;
    }
    $paths = array();
    foreach ($manifest['files'] as $entry) {
      if (!empty($entry['path'])) {
        $paths[] = $entry['path'];
      }
    }
    $context['sandbox']['paths'] = $paths;
    $context['sandbox']['index'] = 0;
    $context['sandbox']['total'] = count($paths);
    $context['results'] += array(
      'prune_copied' => 0,
      'prune_skipped' => 0,
      'prune_bytes' => 0,
      'prune_max_bytes' => 0,
      'prune_max_name' => '',
      'prune_missing_dead' => 0,
      'prune_missing_real' => 0,
      'prune_missing_list' => array(),
      'prune_errors' => 0,
      'prune_dest' => $dest,
    );
  }

  $total = $context['sandbox']['total'];
  if ($total == 0) {
    $context['finished'] = 1;
    return;
  }

  $end = min($context['sandbox']['index'] + $limit, $total);
  for ($i = $context['sandbox']['index']; $i < $end; $i++) {
    $relpath = $context['sandbox']['paths'][$i];
    $src_file = $source . '/' . $relpath;
    if (!is_file($src_file)) {
      // hm_bbpui staging/temp paths are ephemeral previews that never had
      // permanent storage - already dead on the live site too, not worth
      // chasing. Everything else is a real gap (e.g. a file newer than a stale
      // download): copy up once found and re-run the prune.
      if (stripos($relpath, 'hm_bbpui') !== FALSE) {
        $context['results']['prune_missing_dead']++;
      }
      else {
        $context['results']['prune_missing_real']++;
        if (count($context['results']['prune_missing_list']) < ENTITY_FORUM_IMPORTER_WPBB_MISSING_REPORT_CAP) {
          $context['results']['prune_missing_list'][] = $relpath;
        }
      }
      continue;
    }

    $dst_file = $dest . '/' . $relpath;
    $size = (int) @filesize($src_file);

    // Already present with a matching size: skip the byte-copy but still count it
    // toward the set below, so a re-run (e.g. after uploading a few late files)
    // recopies only what changed instead of the whole ~600 MB set. Size is the
    // pragmatic identity check for immutable WordPress uploads; a hash would be
    // correct-er but pointless for a one-way copy. To force a fresh copy of a
    // file, delete it from the Prune destination and re-run.
    if (is_file($dst_file) && (int) @filesize($dst_file) === $size) {
      $context['results']['prune_skipped']++;
    }
    else {
      $dst_dir = backdrop_dirname($dst_file);
      if (!is_dir($dst_dir) && !@mkdir($dst_dir, 0775, TRUE) && !is_dir($dst_dir)) {
        $context['results']['prune_errors']++;
        continue;
      }
      if (@copy($src_file, $dst_file)) {
        $context['results']['prune_copied']++;
      }
      else {
        $context['results']['prune_errors']++;
        continue;
      }
    }

    // Present in the destination now (copied this run or already there): fold into
    // the totals so the size / largest-file report reflects the WHOLE pruned set,
    // not just this run's new files - the largest upload figure must stay true
    // even when the big file was skipped.
    $context['results']['prune_bytes'] += $size;
    if ($size > $context['results']['prune_max_bytes']) {
      $context['results']['prune_max_bytes'] = $size;
      $context['results']['prune_max_name'] = $relpath;
    }
  }

  $context['sandbox']['index'] = $end;
  $context['message'] = t('Copied @done of @total files...', array(
    '@done' => $end,
    '@total' => $total,
  ));
  $context['finished'] = $end / $total;
}

/**
 * Batch 'finished' callback for the prune copy: summarises the result.
 *
 * @param bool $success
 *   Whether the batch completed without a fatal error.
 * @param array $results
 *   The accumulated $context['results'].
 * @param array $operations
 *   Any unprocessed operations (unused).
 */
function entity_forum_importer_wpbb_prune_finished($success, $results, $operations) {
  if (!empty($results['prune_error'])) {
    backdrop_set_message(check_plain($results['prune_error']), 'error');
    return;
  }
  if (!$success) {
    backdrop_set_message(t('Prune copy finished with an error.'), 'error');
    return;
  }

  $copied = isset($results['prune_copied']) ? $results['prune_copied'] : 0;
  $skipped = isset($results['prune_skipped']) ? $results['prune_skipped'] : 0;
  $message = t('Pruned copy complete: @total file(s) in the pruned set, @size (@copied newly copied, @skipped already present), written to <code>@dest</code>. Upload this folder into the server\'s Source directory (preserving its structure), then run the import.', array(
    '@total' => $copied + $skipped,
    '@size' => format_size(isset($results['prune_bytes']) ? $results['prune_bytes'] : 0),
    '@copied' => $copied,
    '@skipped' => $skipped,
    '@dest' => isset($results['prune_dest']) ? $results['prune_dest'] : '',
  ));
  if ($skipped > 0) {
    $message .= ' ' . t('Files already present were left untouched; delete them from the destination to force a fresh copy.');
  }
  backdrop_set_message($message);

  if (!empty($results['prune_max_bytes'])) {
    backdrop_set_message(t('Largest file copied: <strong>@size</strong> (@name). This is the exact figure to allow on your fields\' <em>Maximum upload size</em> and PHP\'s <code>upload_max_filesize</code> / <code>post_max_size</code>.', array(
      '@size' => format_size($results['prune_max_bytes']),
      '@name' => $results['prune_max_name'],
    )), 'status');
  }

  if (!empty($results['prune_missing_real']) || !empty($results['prune_missing_dead'])) {
    $message = t('@real file(s) referenced by the forum were not found in the Source directory and were not copied.', array(
      '@real' => isset($results['prune_missing_real']) ? $results['prune_missing_real'] : 0,
    ));
    if (!empty($results['prune_missing_dead'])) {
      $message .= ' ' . t('A further @dead were hm_bbpui staging/temp paths - ephemeral previews that never had permanent storage (dead on the live site too), so ignore those.', array(
        '@dead' => $results['prune_missing_dead'],
      ));
    }
    if (!empty($results['prune_missing_list'])) {
      // Escape each path on its own, THEN join with the real <code> separators -
      // running check_plain() over the whole imploded string would escape the
      // separators too and leak literal </code> tags into the message.
      $safe = array_map('check_plain', $results['prune_missing_list']);
      $message .= '<br />' . t('Real gaps (first @n): ', array('@n' => count($results['prune_missing_list'])))
        . '<code>' . implode('</code>, <code>', $safe) . '</code>';
    }
    backdrop_set_message($message, 'warning');
  }

  if (!empty($results['prune_errors'])) {
    backdrop_set_message(t('@count file(s) could not be copied (permission or disk error); see the server log.', array(
      '@count' => $results['prune_errors'],
    )), 'warning');
  }
}

/**
 * Page callback: download the current asset manifest as JSON.
 *
 * Streams the manifest file with attachment headers. Access is gated by the
 * menu item, so no separate file-download hook is needed.
 */
function entity_forum_importer_wpbb_manifest_download() {
  $uri = entity_forum_importer_wpbb_manifest_uri();
  if (!is_file($uri)) {
    backdrop_set_message(t('No manifest yet. Run "Scan for assets" first.'), 'warning');
    backdrop_goto('admin/config/acuity-migration/wordpress/bbforum/assets');
  }
  backdrop_add_http_header('Content-Type', 'application/json; charset=utf-8');
  backdrop_add_http_header('Content-Disposition', 'attachment; filename="entity-forum-asset-manifest.json"');
  print file_get_contents($uri);
  backdrop_exit();
}
