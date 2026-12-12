// SPDX-License-Identifier: MIT
// LumaBridge engine API client + analytics JSON types (schema lumabridge.analytics/1).

export interface SystemInfo {
  name: string;
  version: string;
  onnx_compiled: boolean;
  ffmpeg: boolean;
  threads: number;
  data_dir: string;
  endpoints: string[];
}

export interface JobSummary {
  id: string;
  kind: "image" | "video";
  input: string;
  status: "queued" | "running" | "done" | "error" | "cancelled";
  qc?: "pass" | "warn" | "fail" | "n/a" | "";
  profile?: string;
  stage: string;
  progress: number;
  error?: string;
  created: string;
}

export interface LumaStats {
  min: number; max: number; mean: number; median: number; p95: number;
}
export interface QualityMetrics {
  noise_sigma: number;          // texture-robust noise floor, fraction of full scale
  blockiness_8x8: number;       // median excess step on the 8x8 grid, fraction of full scale
  compression_sigma: number;    // RMS compression error level, fraction of full scale
  compression_source: string;   // "jpeg quantization tables" | "measured 8x8 blockiness"
  sharpness_lapvar: number;
  artifact_score: number;       // 100 * min(1, sqrt(noise^2 + compression^2) / 0.04)
  jpeg_quality: number | null;  // from the file's tables; null unless the source is a JPEG
}
export interface ClipInfo {
  sample_frame: number; frames: number; fps: number; duration_sec: number;
  max_cll: number; max_fall: number; note: string;
}
export interface ScopeMeta {
  wf_x: number; wf_y: number; uv: number; cie_xy: number; samples: number;
}
export interface Scopes extends ScopeMeta {
  waveform: number[];
  parade_r: number[]; parade_g: number[]; parade_b: number[];
  vectorscope: number[];
  cie: number[];
}
export interface GamutCoverage {
  in_srgb?: number; in_p3: number; in_bt2020: number; in_target?: number;
  in_bt709?: number; beyond_bt709?: number;   // output only: measured gamut use
}
export interface InputAnalytics {
  width: number; height: number; bits: number; codec: string;
  transfer: string; colorimetry: string;
  stats: { luma: LumaStats; saturation_mean: number };
  quality: QualityMetrics;
  scopes: Scopes;
  histogram: { r: number[]; g: number[]; b: number[]; y: number[] };
  gamut: GamutCoverage;
}
export interface OutputAnalytics {
  width: number; height: number; bit_depth: string;
  target: { peak_nits: number; reference_white_nits: number; gamut: string; transfer: string };
  aces: { container: string; normalization: string; acescct_copy: boolean };
  stats: {
    nits: { p1: number; p50: number; p95: number; p99: number; max: number };
    maxcll: number; maxfall: number; contrast_ratio: number;
  };
  scopes: Scopes;
  histogram: {
    r: number[]; g: number[]; b: number[]; y: number[];
    nits_log: number[]; nits_log_min: number; nits_log_max: number;
  };
  gamut: GamutCoverage;
  fidelity: { metric: string; deltaE_mean: number; deltaE_p95: number; deltaE_max: number };
}
export interface Analytics {
  schema: string;
  input: InputAnalytics;
  output: OutputAnalytics;
  process: {
    backend: string;
    stages: { name: string; backend: string; ms: number }[];
    total_ms: number;
    upscale_factor: number;
  };
  clip?: ClipInfo;   // video only: the scopes describe clip.sample_frame
}

export interface PipelineSettingsDTO {
  name: string;
  nits: number;
  white: number;
  gamut: "p3d65" | "bt2020";
  scale: number;
  transfer: "srgb" | "bt709";
  backend: "auto" | "classical" | "onnx";
  denoise: number;
  shadow: number;
  sat: number;
  hldesat: number;
  deblock: boolean;
  aces: boolean;
  acescct: boolean;
}

const base = "";  // same-origin; next.config.mjs proxies /api/* to the engine

// Access token for servers started with --token (kept in localStorage).
export const getToken = (): string =>
  typeof window === "undefined" ? "" : window.localStorage.getItem("lumabridge.token") ?? "";
export const setToken = (t: string) => window.localStorage.setItem("lumabridge.token", t);

async function apiFetch(url: string, init: RequestInit = {}): Promise<Response> {
  const t = getToken();
  const headers = { ...(init.headers as Record<string, string> | undefined), ...(t ? { Authorization: `Bearer ${t}` } : {}) };
  return fetch(url, { ...init, headers });
}

export async function getSystem(): Promise<SystemInfo> {
  const r = await apiFetch(`${base}/api/system`);
  if (!r.ok) throw new Error(`engine offline (${r.status})`);
  return r.json();
}

export async function submitJob(file: File, s: PipelineSettingsDTO): Promise<string> {
  const q = new URLSearchParams({
    name: s.name, nits: String(s.nits), white: String(s.white), gamut: s.gamut,
    scale: String(s.scale), transfer: s.transfer, backend: s.backend,
    denoise: String(s.denoise), shadow: String(s.shadow), sat: String(s.sat),
    hldesat: String(s.hldesat),
    deblock: s.deblock ? "1" : "0", aces: s.aces ? "1" : "0", acescct: s.acescct ? "1" : "0",
  });
  const buf = await file.arrayBuffer();
  const r = await apiFetch(`${base}/api/process?${q}`, {
    method: "POST",
    headers: { "Content-Type": "application/octet-stream" },
    body: buf,
  });
  if (!r.ok) throw new Error(((await r.json()) as { error?: string }).error ?? `upload failed (${r.status})`);
  const { job_id } = (await r.json()) as { job_id: string };
  return job_id;
}

export async function getJob(id: string): Promise<JobSummary> {
  return (await apiFetch(`${base}/api/job/${id}`)).json();
}

export async function listJobs(): Promise<JobSummary[]> {
  return (await apiFetch(`${base}/api/jobs`)).json();
}

export async function deleteJob(id: string): Promise<void> {
  await apiFetch(`${base}/api/job/${id}`, { method: "DELETE" });
}

export async function getAnalytics(id: string): Promise<Analytics> {
  const r = await apiFetch(`${base}/api/job/${id}/analytics`);
  if (!r.ok) throw new Error("analytics not ready");
  return r.json();
}

export const jobFile = (id: string, name: string) =>
  `${base}/api/job/${id}/file/${name}${getToken() ? `?token=${encodeURIComponent(getToken())}` : ""}`;
