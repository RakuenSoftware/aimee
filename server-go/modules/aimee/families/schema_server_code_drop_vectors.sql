-- Code vectors are not kept in aimee: semantic code search belongs to aims-db.
-- The brute-force vector search over these columns never finished on a live
-- instance, and every delegate waited out its 60-second limit for it. Drop the
-- vector columns, the index that served vector reuse, and the view's copies.
-- Dropping a column does not fire the history guard's row triggers.
DROP VIEW server_code_files_current;
DROP INDEX IF EXISTS server_code_file_versions_fingerprint;
ALTER TABLE server_code_file_versions DROP COLUMN embedding, DROP COLUMN embedding_serving;
CREATE VIEW server_code_files_current AS
 SELECT v.project,v.path,v.content,v.fingerprint,
 COALESCE(v.data->>'module_identity','') AS module_identity,
 v.data->'definitions' AS definitions,v.data->'calls' AS calls,v.data->'imports' AS imports
 FROM server_code_file_versions v JOIN server_code_projects_current p
 ON p.name=v.project AND p.current_scan=v.scan_id;
