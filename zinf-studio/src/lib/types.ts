export interface DeviceInfo {
  path: string;
  version: number;
  ring_mode?: boolean;
}

export interface VolumeInfo {
  format_version: number;
  ring_mode: boolean;
  ring_wrapped: boolean;
  ring_wraps: number;
  tail_sector: number;
  first_committed_sector: number;
  last_sector: number;
  committed_sectors: number;
  usable_sectors: number;
  total_sectors: number;
  generation: number;
  boot_session: number;
  next_seq: number;
  active_slot: number;
  sector_size: number;
  metadata_sectors: number;
  mirror_count: number;
  mirror_offset: number;
  msg_write_pos: number;
  msg_capacity: number;
}

export interface SectorRow {
  seq: number;
  sector: number;
  index: number;
  boot_session: number | null;
  record_type: string;
  time_base: string;
  timestamp: string;
  values: string[];
}

export interface ExtractionResult {
  rows: SectorRow[];
  columns: string[];
  output_files: string[];
  format_version: number;
  legacy: boolean;
  gaps: [number, number][];
  volume: VolumeInfo;
  total_records: number;
}

export interface ScrubResult {
  checked: number;
  healthy: number;
  repaired: number;
  unrecoverable: number;
  repair_failed: number;
}

export interface ExtractProgress {
  current: number;
  total: number;
}

export type ExportFormat = "csv" | "jsonl" | "parquet";
export type ExportLayout = "combined" | "per_type";

export interface YamlField {
  name: string;
  type: string;
}

export interface YamlDataType {
  name: string;
  id?: number;
  fields: YamlField[];
}

export interface ZinfYamlConfig {
  sector_size: number;
  mirror_count: number;
  metadata_sectors: number;
  header_size: number;
  max_bad_sectors: number;
  data_types: YamlDataType[];
}

export function formatRowTimestamp(row: SectorRow): string {
  if (!row.timestamp) return "";
  if (row.time_base === "boot_ms") {
    return row.boot_session != null
      ? `S${row.boot_session} +${row.timestamp} ms`
      : `+${row.timestamp} ms`;
  }
  if (row.time_base === "boot_us") {
    return row.boot_session != null
      ? `S${row.boot_session} +${row.timestamp} us`
      : `+${row.timestamp} us`;
  }
  return row.timestamp;
}
