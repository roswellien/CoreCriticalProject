CREATE TABLE IF NOT EXISTS player_reports (
  report_id TEXT PRIMARY KEY NOT NULL,
  created_utc TEXT NOT NULL,
  install_hash TEXT NOT NULL,
  category TEXT NOT NULL,
  title TEXT NOT NULL,
  status TEXT NOT NULL DEFAULT 'pending' CHECK (status IN ('pending', 'filed', 'failed')),
  issue_number INTEGER,
  issue_url TEXT,
  overflow INTEGER NOT NULL DEFAULT 0 CHECK (overflow IN (0, 1)),
  discord TEXT,
  screenshot_count INTEGER NOT NULL DEFAULT 0 CHECK (screenshot_count >= 0),
  board_error TEXT
);

CREATE INDEX IF NOT EXISTS player_reports_created_utc
  ON player_reports (created_utc DESC);

CREATE TABLE IF NOT EXISTS player_report_daily_limits (
  utc_day TEXT NOT NULL,
  scope TEXT NOT NULL,
  report_count INTEGER NOT NULL CHECK (report_count >= 0),
  PRIMARY KEY (utc_day, scope)
);

CREATE TABLE IF NOT EXISTS player_report_last_submission (
  scope TEXT PRIMARY KEY NOT NULL,
  last_utc_ms INTEGER NOT NULL CHECK (last_utc_ms >= 0)
);
