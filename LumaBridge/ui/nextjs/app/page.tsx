"use client";
// SPDX-License-Identifier: MIT
import { useCallback, useEffect, useRef, useState } from "react";
import CompareSlider from "@/components/CompareSlider";
import JobList from "@/components/JobList";
import ScopesGrid from "@/components/ScopesGrid";
import SettingsPanel from "@/components/SettingsPanel";
import {
  getAnalytics, getJob, getSystem, jobFile, submitJob,
  type Analytics, type JobSummary, type PipelineSettingsDTO, type SystemInfo,
} from "@/lib/api";

const fmt = (v: number | undefined, d = 1) =>
  v == null ? "—" : Math.abs(v) >= 100 ? v.toFixed(0) : v.toFixed(d);

function Stat({ k, v, unit, hdr }: { k: string; v: string; unit?: string; hdr?: boolean }) {
  return (
    <div className={`stat ${hdr ? "hdr" : ""}`}>
      <div className="k">{k}</div>
      <div className="v">{v}{unit ? <small> {unit}</small> : null}</div>
    </div>
  );
}

export default function Workspace() {
  const [tab, setTab] = useState<"workspace" | "analytics" | "queue" | "system">("workspace");
  const [sys, setSys] = useState<SystemInfo | null>(null);
  const [file, setFile] = useState<File | null>(null);
  const [over, setOver] = useState(false);
  const [busy, setBusy] = useState(false);
  const [prog, setProg] = useState<{ p: number; text: string }>({ p: 0, text: "" });
  const [job, setJob] = useState<JobSummary | null>(null);
  const [analytics, setAnalytics] = useState<Analytics | null>(null);
  const pollRef = useRef<ReturnType<typeof setInterval> | null>(null);
  const [settings, setSettings] = useState<PipelineSettingsDTO>({
    name: "", nits: 1000, white: 203, gamut: "p3d65", scale: 4, transfer: "srgb",
    backend: "auto", denoise: 0.6, shadow: 0.2, sat: 1.1, hldesat: 0.35,
    deblock: true, aces: true, acescct: false,
  });

  useEffect(() => { getSystem().then(setSys).catch(() => setSys(null)); }, []);
  useEffect(() => () => { if (pollRef.current) clearInterval(pollRef.current); }, []);

  const loadJob = useCallback(async (id: string) => {
    const j = await getJob(id);
    setJob(j);
    if (j.status === "done") {
      try { setAnalytics(await getAnalytics(id)); } catch { setAnalytics(null); }
      setTab("workspace");
    }
  }, []);

  const start = async () => {
    if (!file) return;
    setBusy(true);
    setProg({ p: 0, text: "uploading…" });
    try {
      const id = await submitJob(file, { ...settings, name: file.name });
      pollRef.current = setInterval(async () => {
        const j = await getJob(id);
        setProg({ p: j.progress, text: j.status === "error" ? j.error || "error" : j.stage });
        if (j.status === "done" || j.status === "error") {
          if (pollRef.current) clearInterval(pollRef.current);
          setBusy(false);
          if (j.status === "done") await loadJob(id);
        }
      }, 700);
    } catch (e) {
      setProg({ p: 0, text: `error: ${(e as Error).message}` });
      setBusy(false);
    }
  };

  const isVideo = job?.kind === "video";
  const i = analytics?.input, o = analytics?.output;
  const q = i?.quality, l = i?.stats.luma, n = o?.stats.nits;

  return (
    <>
      <header className="top">
        <div className="logo">Luma<b>Bridge</b> <span>SDR → HDR engine</span></div>
        <div className="chips">
          {sys && (
            <>
              <span className="chip">engine <b>v{sys.version}</b></span>
              <span className="chip">backend <b>{sys.onnx_compiled ? "ONNX+classical" : "classical DSP"}</b></span>
              <span className="chip">ffmpeg <b>{sys.ffmpeg ? "yes" : "no"}</b></span>
              <span className="chip">threads <b>{sys.threads}</b></span>
            </>
          )}
        </div>
      </header>
      <nav className="tabs">
        {(["workspace", "analytics", "queue", "system"] as const).map((t) => (
          <button key={t} className={tab === t ? "on" : ""} onClick={() => setTab(t)}>{t}</button>
        ))}
      </nav>
      <main>
        {tab === "workspace" && (
          <section>
            <h1 className="pg">Transform low-fidelity SDR into scene-referred HDR</h1>
            <p className="sub">Artifact removal · upscaling to 4K · 8→16-bit depth ·
              dynamic-range &amp; gamut expansion · ACES2065-1 output for grading and VFX.</p>
            <div className="grid g2">
              <div className="card">
                <h3>1 · Source media</h3>
                <div
                  className={`drop ${over ? "over" : ""}`}
                  onClick={() => document.getElementById("hf-file")?.click()}
                  onDragOver={(e) => { e.preventDefault(); setOver(true); }}
                  onDragLeave={() => setOver(false)}
                  onDrop={(e) => {
                    e.preventDefault(); setOver(false);
                    const f = e.dataTransfer.files[0];
                    if (f) setFile(f);
                  }}
                >
                  <div style={{ fontSize: 26 }}>🎞️</div>
                  <div style={{ fontWeight: 700, margin: "8px 0 4px" }}>Drop an image or clip here</div>
                  <div style={{ color: "var(--dim)", fontSize: 13 }}>
                    JPEG · PNG · BMP · TGA — MP4 · MOV · MKV · WEBM (video needs ffmpeg)</div>
                  {file && (
                    <div style={{ marginTop: 8, color: "var(--accent2)" }}>
                      {file.name} — {(file.size / 1048576).toFixed(2)} MB</div>
                  )}
                </div>
                <input id="hf-file" type="file" accept="image/*,video/*" hidden
                  onChange={(e) => setFile(e.target.files?.[0] ?? null)} />
              </div>
              <div className="card">
                <h3>2 · HDR target <span className="tag">configurable</span></h3>
                <SettingsPanel value={settings} onChange={setSettings} />
                <div style={{ marginTop: 14, display: "flex", gap: 10, flexWrap: "wrap", alignItems: "center" }}>
                  <button className="btn" onClick={start} disabled={busy || !file}>Process → HDR</button>
                  {(busy || prog.text) && (
                    <div style={{ flex: 1, minWidth: 160 }}>
                      <div className="bar"><i style={{ width: `${prog.p * 100}%` }} /></div>
                      <div className="statline">{prog.text}</div>
                    </div>
                  )}
                </div>
              </div>
              <div className="card" style={{ gridColumn: "1 / -1" }}>
                <h3>4 · Result</h3>
                {!job ? (
                  <div className="empty">Processed output appears here —
                    drag the divider to compare against the source.</div>
                ) : job.status !== "done" ? (
                  <div className="empty">{job.status} — {job.error || job.stage}</div>
                ) : (
                  <>
                    {isVideo ? (
                      <video controls src={jobFile(job.id, "result.mp4")}
                        style={{ width: "100%", borderRadius: 10, background: "#000" }} />
                    ) : (
                      <CompareSlider before={jobFile(job.id, "preview.png")}
                        after={jobFile(job.id, "result.png")} />
                    )}
                    <div className="dl">
                      {!isVideo && <a href={jobFile(job.id, "result.png")} download>↓ 16-bit PQ PNG</a>}
                      {!isVideo && <a href={jobFile(job.id, "result.exr")} download>↓ ACES2065-1 EXR</a>}
                      {!isVideo && <a href={jobFile(job.id, "result_acescct.exr")} download>↓ ACEScct EXR</a>}
                      {isVideo && <a href={jobFile(job.id, "result.mp4")} download>↓ HDR10 MP4</a>}
                      <a href={jobFile(job.id, "analytics.json")} download>↓ analytics JSON</a>
                    </div>
                  </>
                )}
              </div>
            </div>
          </section>
        )}

        {tab === "analytics" && (
          <section>
            <h1 className="pg">Deep analytics — input vs output</h1>
            <p className="sub">Pro scopes computed in-engine on every run: histograms, waveform,
              RGB parade, vectorscope, CIE 1931 gamut map, luminance statistics and round-trip fidelity.</p>
            <p className="sub">
              {analytics?.clip ? `Video: scopes and per-frame tiles describe frame ${analytics.clip.sample_frame + 1} of ${analytics.clip.frames}; the "(clip)" tiles cover every frame. ` : ""}
              Noise and compression σ are in 8-bit code values. Round-trip ΔE compares the HDR result, mapped back
              to SDR, with the source: deliberate look changes raise it, so it is informational, not pass/fail.
            </p>
            {!analytics ? (
              <div className="empty card">No analytics yet — process something first.</div>
            ) : (
              <div className="grid g2">
                <div className="card">
                  <h3>Input <span className="tag">
                    {i!.width}×{i!.height} · {i!.bits}-bit · {i!.codec} · {i!.transfer}</span></h3>
                  <div className="stats">
                    <Stat k="mean luma" v={fmt(l!.mean * 100)} unit="%" />
                    <Stat k="median" v={fmt(l!.median * 100)} unit="%" />
                    <Stat k="p95" v={fmt(l!.p95 * 100)} unit="%" />
                    <Stat k="colourfulness" v={fmt(i!.stats.saturation_mean * 100)} unit="%" />
                    <Stat k="artifact score" v={q!.artifact_score.toFixed(0)} unit="/100" hdr={q!.artifact_score > 40} />
                    <Stat k="noise floor σ" v={(q!.noise_sigma * 255).toFixed(1)} unit="codes" />
                    <Stat k="compression σ" v={(q!.compression_sigma * 255).toFixed(1)} unit="codes" />
                    {q!.jpeg_quality != null && <Stat k="JPEG quality (file)" v={q!.jpeg_quality.toFixed(0)} />}
                    <Stat k="in sRGB" v={i!.gamut.in_srgb!.toFixed(1)} unit="%" />
                  </div>
                  <ScopesGrid a={analytics} side="input" />
                </div>
                <div className="card">
                  <h3>Output <span className="tag">
                    {o!.width}×{o!.height} · {o!.target.gamut} · {o!.target.peak_nits}-nit PQ
                    {analytics.clip ? ` · frame ${analytics.clip.sample_frame + 1} of ${analytics.clip.frames}` : ""}</span></h3>
                  <div className="stats">
                    {analytics.clip && <Stat k="MaxCLL (clip)" v={analytics.clip.max_cll.toFixed(0)} unit="nits" hdr />}
                    {analytics.clip && <Stat k="MaxFALL (clip)" v={analytics.clip.max_fall.toFixed(0)} unit="nits" hdr />}
                    <Stat k={analytics.clip ? "MaxCLL (frame)" : "MaxCLL"} v={o!.stats.maxcll.toFixed(0)} unit="nits" hdr={!analytics.clip} />
                    <Stat k={analytics.clip ? "MaxFALL (frame)" : "MaxFALL"} v={o!.stats.maxfall.toFixed(0)} unit="nits" hdr={!analytics.clip} />
                    <Stat k="p50" v={n!.p50.toFixed(0)} unit="nits" />
                    <Stat k="p95" v={n!.p95.toFixed(0)} unit="nits" />
                    <Stat k="p99" v={n!.p99.toFixed(0)} unit="nits" />
                    <Stat k="contrast max : p1" v={`1 : ${o!.stats.contrast_ratio.toFixed(0)}`} />
                    <Stat k="in target gamut" v={(o!.gamut.in_target ?? 0).toFixed(1)} unit="%" />
                    <Stat k="beyond BT.709" v={(o!.gamut.beyond_bt709 ?? 0).toFixed(1)} unit="%" />
                    <Stat k="round-trip ΔE00 mean" v={o!.fidelity.deltaE_mean.toFixed(1)} />
                    <Stat k="round-trip ΔE00 p95" v={o!.fidelity.deltaE_p95.toFixed(1)} />
                    <Stat k="upscale ×" v={analytics.process.upscale_factor.toFixed(2)} />
                    <Stat k="engine time" v={(analytics.process.total_ms / 1000).toFixed(1)} unit="s" />
                  </div>
                  <ScopesGrid a={analytics} side="output" />
                </div>
                <div className="card" style={{ gridColumn: "1 / -1" }}>
                  <h3>Pipeline trace</h3>
                  <div className="kv">
                    {analytics.process.stages.map((s) =>
                      `${s.name} ${s.ms.toFixed(0)} ms (${s.backend})`).join(" · ")}
                    <br />backend <b>{analytics.process.backend}</b> ·
                    total <b>{(analytics.process.total_ms / 1000).toFixed(1)} s</b>
                  </div>
                </div>
              </div>
            )}
          </section>
        )}

        {tab === "queue" && (
          <section>
            <h1 className="pg">Job queue</h1>
            <p className="sub">Everything processed by this engine instance.
              Click load to open a finished job in the workspace.</p>
            <JobList onLoad={loadJob} />
          </section>
        )}

        {tab === "system" && (
          <section>
            <h1 className="pg">System</h1>
            <div className="grid g2">
              <div className="card"><h3>Engine</h3>
                <div className="kv">
                  name <b>{sys?.name ?? "—"}</b> · version <b>{sys?.version ?? "—"}</b><br />
                  onnx runtime compiled <b>{sys?.onnx_compiled ? "yes" : "no (classical backend active)"}</b><br />
                  ffmpeg <b>{sys?.ffmpeg ? "available — video pipeline enabled" : "missing — video disabled"}</b><br />
                  cpu threads <b>{sys?.threads ?? "—"}</b> · data dir <b>{sys?.data_dir ?? "—"}</b>
                </div>
              </div>
              <div className="card"><h3>AI models (optional)</h3>
                <div className="kv">
                  Drop <b>denoiser.onnx</b> / <b>upscaler.onnx</b> into <b>models/</b> and build with
                  <b> -DLUMABRIDGE_WITH_ONNX=ON</b>. Without models the engine falls back to its built-in
                  classical DSP, so every feature works with zero downloads.
                </div>
              </div>
            </div>
          </section>
        )}
      </main>
      <footer>LumaBridge · MIT licensed · local engine, no cloud, no telemetry</footer>
    </>
  );
}
