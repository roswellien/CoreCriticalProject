-- For the server list's own database (binding SERVER_LIST_DB), not the crash report one.
-- One row per machine: each minute it writes its row again, and every written row and every
-- index entry counts towards the free plan's daily limit. So there is no second index.
CREATE TABLE IF NOT EXISTS server_hosts (
  host_key TEXT PRIMARY KEY NOT NULL,
  address TEXT NOT NULL,
  heard_ms INTEGER NOT NULL CHECK (heard_ms >= 0),
  quick_day INTEGER NOT NULL,
  quick_count INTEGER NOT NULL,
  delay_ms INTEGER,
  latitude REAL,
  longitude REAL,
  servers TEXT NOT NULL
) WITHOUT ROWID;
