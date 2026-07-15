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
  $p = entity_forum_importer_prefix();
  return array(
    'entity_forum_forum' => (int) $connection->query("SELECT COUNT(ID) FROM {$p}posts WHERE post_type = 'forum' AND post_status IN ('publish', 'private')")->fetchField(),
    'entity_forum_topic' => (int) $connection->query("SELECT COUNT(ID) FROM {$p}posts WHERE post_type = 'topic' AND post_status IN ('publish', 'closed', 'pending')")->fetchField(),
    'entity_forum_reply' => (int) $connection->query("SELECT COUNT(ID) FROM {$p}posts WHERE post_type = 'reply' AND post_status IN ('publish', 'pending')")->fetchField(),
    'file' => (int) $connection->query("SELECT COUNT(a.ID) FROM {$p}posts a INNER JOIN {$p}posts par ON par.ID = a.post_parent WHERE a.post_type = 'attachment' AND par.post_type IN ('topic', 'reply')")->fetchField(),
  );
}

/**
 * Batch operation: import forums (single pass — forums are few).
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
  $p = entity_forum_importer_prefix();
  $format = config('entity_forum_importer.settings')->get('text_format');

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
    $forum->author_uid = entity_forum_importer_uid_from_wp($row->post_author);
    $forum->author_name = entity_forum_importer_author_name_for_uid($forum->author_uid);
    $forum->created = entity_forum_importer_timestamp($row->post_date_gmt, $row->post_date);
    $forum->changed = entity_forum_importer_timestamp($row->post_modified_gmt, $row->post_modified);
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
  $p = entity_forum_importer_prefix();

  if (empty($context['sandbox'])) {
    $context['sandbox']['progress'] = 0;
    $context['sandbox']['max'] = max(1, $total);
    $context['sandbox']['last_id'] = 0;
    $context['sandbox']['sticky_ids'] = entity_forum_importer_wpbb_sticky_topic_ids($wp);
  }

  $format = config('entity_forum_importer.settings')->get('text_format');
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
    $topic->content = $row->post_content;
    $topic->format = $format;
    $topic->forum_id = (int) $forum_id;
    $topic->status = $row->post_status === 'pending' ? 0 : 1;
    $topic->closed = $row->post_status === 'closed' ? 1 : 0;
    $topic->sticky = in_array((int) $row->ID, $context['sandbox']['sticky_ids']) ? 1 : 0;
    $topic->author_uid = entity_forum_importer_uid_from_wp($row->post_author);
    $topic->author_name = entity_forum_importer_author_name_for_uid($topic->author_uid);
    $topic->created = entity_forum_importer_timestamp($row->post_date_gmt, $row->post_date);
    $topic->changed = entity_forum_importer_timestamp($row->post_modified_gmt, $row->post_modified);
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
  $p = entity_forum_importer_prefix();

  if (empty($context['sandbox'])) {
    $context['sandbox']['progress'] = 0;
    $context['sandbox']['max'] = max(1, $total);
    $context['sandbox']['last_id'] = 0;
  }

  $format = config('entity_forum_importer.settings')->get('text_format');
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

    $reply->content = $row->post_content;
    $reply->format = $format;
    $reply->topic_id = (int) $topic_id;
    $reply->forum_id = (int) $forum_id;
    $reply->status = $row->post_status === 'pending' ? 0 : 1;
    $reply->author_uid = entity_forum_importer_uid_from_wp($row->post_author);
    $reply->author_name = entity_forum_importer_author_name_for_uid($reply->author_uid);
    $reply->created = entity_forum_importer_timestamp($row->post_date_gmt, $row->post_date);
    $reply->changed = entity_forum_importer_timestamp($row->post_modified_gmt, $row->post_modified);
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
 * reply_to_id directly (no entity save needed — no other field changes).
 */
function entity_forum_importer_wpbb_batch_threading(&$context) {
  $wp = acuity_wpmc_get_database();
  if (!$wp) {
    $context['results']['errors'][] = 'Threading: WordPress database connection lost.';
    return;
  }
  $p = entity_forum_importer_prefix();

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
 * _wp_attached_file meta. Files are copied from the configured local
 * uploads directory into public://forum-attachments/, saved as managed
 * File entities, and linked to their topic/reply via file_usage (which is
 * how entity_forum renders them). Idempotent via the migrate map
 * (entity_type 'file', keyed by the WP attachment post ID).
 *
 * @param int $limit
 *   Attachments per batch step.
 */
function entity_forum_importer_wpbb_batch_attachments($limit, &$context) {
  $config = config('entity_forum_importer.settings');
  $uploads_dir = rtrim((string) $config->get('uploads_dir'), '/\\');
  if ($uploads_dir === '' || !is_dir($uploads_dir)) {
    $context['results']['errors'][] = 'Attachments: source uploads directory not configured or not found — step skipped.';
    return;
  }

  $wp = acuity_wpmc_get_database();
  if (!$wp) {
    $context['results']['errors'][] = 'Attachments: WordPress database connection lost.';
    return;
  }
  $p = entity_forum_importer_prefix();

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
      continue;
    }

    // Deterministic, collision-free destination: keep the Y/m structure,
    // prefix the basename with the WP attachment ID. Private-forum posts
    // get private:// so entity_forum_file_download() gates the file;
    // everything else stays public:// (served directly).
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
        'uid' => entity_forum_importer_uid_from_wp($row->post_author),
        'timestamp' => entity_forum_importer_timestamp($row->post_date_gmt, $row->post_date),
      ));
      if (!$file) {
        $context['results']['errors'][] = "Attachment {$row->ID}: copy to {$destination} failed; skipped.";
        continue;
      }
      entity_forum_importer_map_set('file', $row->ID, $file->fid);
    }

    entity_forum_importer_wpbb_add_usage($file, $parent_entity_type, $parent_id);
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
 * avatars via the migrate map ('user_avatar' key) — so it stays a one-time
 * seed even if a member later changes or removes their picture.
 *
 * @param int $limit
 *   Members processed per batch step (kept modest — HTTP fetches are slow).
 */
function entity_forum_importer_wpbb_batch_avatars($limit, &$context) {
  $importer_config = config('entity_forum_importer.settings');
  $uploads_dir = rtrim((string) $importer_config->get('uploads_dir'), '/\\');

  $wp = acuity_wpmc_get_database();
  if (!$wp) {
    $context['results']['errors'][] = 'Avatars: WordPress database connection lost.';
    return;
  }
  $p = entity_forum_importer_prefix();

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
    // who were not migrated (no field_wp_guid) — they cannot own a picture.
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
  $config = config('entity_forum_importer.settings');
  $uploads_dir = rtrim((string) $config->get('uploads_dir'), '/\\');
  $old_base_url = trim((string) $config->get('old_base_url'));
  if ($uploads_dir === '' || !is_dir($uploads_dir) || $old_base_url === '') {
    $context['results']['errors'][] = 'URL rewrite: uploads directory or old site base URL not configured — step skipped.';
    return;
  }
  $host = parse_url($old_base_url, PHP_URL_HOST);
  if (!$host) {
    $context['results']['errors'][] = 'URL rewrite: old site base URL is invalid — step skipped.';
    return;
  }

  // Match http/https and www/non-www variants of the configured host.
  $bare_host = preg_replace('/^www\./i', '', $host);
  $pattern = '#https?://(?:www\.)?' . preg_quote($bare_host, '#') . '/wp-content/uploads/([^\s"\'<>?\#]+)#i';

  $rewritten_entities = 0;
  foreach (array('entity_forum_topic' => 'topic_id', 'entity_forum_reply' => 'reply_id') as $table => $id_column) {
    $rows = db_query("SELECT $id_column AS id, content FROM {" . $table . "} WHERE content LIKE :like", array(
      ':like' => '%wp-content/uploads/%',
    ))->fetchAll();

    foreach ($rows as $row) {
      $changed = FALSE;
      $new_content = preg_replace_callback($pattern, function ($matches) use ($uploads_dir, $table, $row, &$changed, &$context) {
        $relative = rawurldecode($matches[1]);
        $source = $uploads_dir . '/' . $relative;
        if (!file_exists($source)) {
          $context['results']['rewrite_missing'] = (isset($context['results']['rewrite_missing']) ? $context['results']['rewrite_missing'] : 0) + 1;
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

        entity_forum_importer_wpbb_add_usage($file, $table, $row->id);
        $changed = TRUE;
        // Site-relative URL so the content survives domain changes.
        return parse_url(file_create_url($file->uri), PHP_URL_PATH);
      }, $row->content);

      if ($changed && $new_content !== $row->content) {
        db_update($table)
          ->fields(array('content' => $new_content))
          ->condition($id_column, $row->id)
          ->execute();
        $rewritten_entities++;
      }
    }
    entity_get_controller($table)->resetCache();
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
 * Used when the source file is not in the local uploads directory — most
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
 * Registers a file usage against a forum entity, exactly once.
 *
 * file_usage_add() increments a counter on every call, so idempotent
 * re-runs must check for an existing usage row first.
 *
 * @param File $file
 *   The managed file.
 * @param string $entity_type
 *   entity_forum_topic or entity_forum_reply.
 * @param int $entity_id
 *   The entity ID the file belongs to.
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
  $p = entity_forum_importer_prefix();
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
      backdrop_set_message(t('@a attachment file(s) and @r inline file(s) were not found in the source uploads directory (see warnings).', array(
        '@a' => isset($results['attachments_missing']) ? $results['attachments_missing'] : 0,
        '@r' => isset($results['rewrite_missing']) ? $results['rewrite_missing'] : 0,
      )), 'warning');
    }
  }
  else {
    backdrop_set_message(t('BBForum migration finished with an error.'), 'error');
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
