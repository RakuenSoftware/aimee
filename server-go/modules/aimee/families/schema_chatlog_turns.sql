-- Append-only migration 58: durable chatlog turns stored in PostgreSQL so
-- conversation logs are preserved even while the memory module is offline,
-- and mined into long-term memories once the memory module is available.
CREATE TABLE IF NOT EXISTS chatlog_turns (
  id             BIGSERIAL PRIMARY KEY,
  session_id     TEXT NOT NULL,
  project        TEXT NOT NULL DEFAULT '',
  account        TEXT NOT NULL DEFAULT '',
  principal      TEXT NOT NULL DEFAULT '',
  user_text      TEXT NOT NULL,
  assistant_text TEXT NOT NULL DEFAULT '',
  created_at     TIMESTAMPTZ NOT NULL DEFAULT now()
);

CREATE INDEX IF NOT EXISTS idx_chatlog_turns_session
  ON chatlog_turns (session_id, id);

CREATE INDEX IF NOT EXISTS idx_chatlog_turns_created
  ON chatlog_turns (created_at);
