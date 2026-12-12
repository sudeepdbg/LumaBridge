"use client";
// SPDX-License-Identifier: MIT
import { useState } from "react";
import type { PipelineSettingsDTO } from "@/lib/api";

export interface SettingsProps {
  value: PipelineSettingsDTO;
  onChange: (s: PipelineSettingsDTO) => void;
}

const Slider = ({ label, v, min, max, step, fmt, onChange }: {
  label: string; v: number; min: number; max: number; step: number;
  fmt: (v: number) => string; onChange: (v: number) => void;
}) => (
  <div className="field">
    <label>{label} <b>{fmt(v)}</b></label>
    <input type="range" min={min} max={max} step={step} value={v}
      onChange={(e) => onChange(+e.target.value)} />
  </div>
);

export default function SettingsPanel({ value, onChange }: SettingsProps) {
  const [s, setS] = useState(value);
  const set = (patch: Partial<PipelineSettingsDTO>) => {
    const next = { ...s, ...patch };
    setS(next);
    onChange(next);
  };
  return (
    <div className="settings">
      <Slider label="Peak luminance" v={s.nits} min={480} max={4000} step={10}
        fmt={(v) => `${v} nits`} onChange={(v) => set({ nits: v })} />
      <Slider label="Reference white" v={s.white} min={100} max={400} step={1}
        fmt={(v) => `${v} nits`} onChange={(v) => set({ white: v })} />
      <div className="field">
        <label>Target gamut</label>
        <select value={s.gamut} onChange={(e) => set({ gamut: e.target.value as PipelineSettingsDTO["gamut"] })}>
          <option value="p3d65">P3-D65 (display / cinema)</option>
          <option value="bt2020">BT.2020 (UHD / widest)</option>
        </select>
      </div>
      <div className="field">
        <label>Upscale</label>
        <select value={s.scale} onChange={(e) => set({ scale: +e.target.value })}>
          <option value={4}>to 4K (×4)</option>
          <option value={2}>×2</option>
          <option value={1}>1:1 (no upscale)</option>
        </select>
      </div>
      <div className="field">
        <label>Source transfer</label>
        <select value={s.transfer} onChange={(e) => set({ transfer: e.target.value as PipelineSettingsDTO["transfer"] })}>
          <option value="srgb">sRGB (stills)</option>
          <option value="bt709">BT.709 (video frames)</option>
        </select>
      </div>
      <div className="field">
        <label>Backend</label>
        <select value={s.backend} onChange={(e) => set({ backend: e.target.value as PipelineSettingsDTO["backend"] })}>
          <option value="auto">auto (ONNX if available)</option>
          <option value="classical">classical DSP</option>
          <option value="onnx">ONNX only</option>
        </select>
      </div>
      <Slider label="Artifact removal" v={s.denoise} min={0} max={1} step={0.01}
        fmt={(v) => `${Math.round(v * 100)}%`} onChange={(v) => set({ denoise: v })} />
      <Slider label="Shadow lift" v={s.shadow} min={0} max={1} step={0.01}
        fmt={(v) => v.toFixed(2)} onChange={(v) => set({ shadow: v })} />
      <Slider label="Saturation expansion" v={s.sat} min={1} max={1.4} step={0.01}
        fmt={(v) => v.toFixed(2)} onChange={(v) => set({ sat: v })} />
      <Slider label="Highlight desaturation" v={s.hldesat} min={0} max={1} step={0.01}
        fmt={(v) => v.toFixed(2)} onChange={(v) => set({ hldesat: v })} />
      <span className="switch">
        <input type="checkbox" checked={s.deblock} onChange={(e) => set({ deblock: e.target.checked })} />
        deblock 8×8 grids
      </span>
      <span className="switch">
        <input type="checkbox" checked={s.aces} onChange={(e) => set({ aces: e.target.checked })} />
        ACES2065-1 EXR
      </span>
      <span className="switch">
        <input type="checkbox" checked={s.acescct} onChange={(e) => set({ acescct: e.target.checked })} />
        + ACEScct grading copy
      </span>
    </div>
  );
}
