"use client";
// SPDX-License-Identifier: MIT
import { useEffect, useRef } from "react";
import type { Analytics } from "@/lib/api";
import {
  drawCie, drawHistogram, drawParade, drawPqHist, drawVectorscope, drawWaveform,
} from "@/lib/scopes";

function Scope({ title, note, render }: {
  title: string;
  note: string;
  render: (c: HTMLCanvasElement) => void;
}) {
  const ref = useRef<HTMLCanvasElement>(null);
  useEffect(() => { if (ref.current) render(ref.current); });
  return (
    <div style={{ marginTop: 12 }}>
      <div className="cap"><span>{title}</span><span>{note}</span></div>
      <canvas className="scope" ref={ref} />
    </div>
  );
}

export default function ScopesGrid({ a, side }: { a: Analytics; side: "input" | "output" }) {
  const s = a[side];
  if (side === "input") {
    return (
      <>
        <Scope title="HISTOGRAM — R · G · B · Y" note="8-bit code values"
          render={(c) => drawHistogram(c, a.input.histogram)} />
        <Scope title="LUMA WAVEFORM" note="signal level per column"
          render={(c) => drawWaveform(c, a.input.scopes, "sdr")} />
        <Scope title="RGB PARADE" note="channel levels"
          render={(c) => drawParade(c, a.input.scopes)} />
        <div className="grid" style={{ gridTemplateColumns: "1fr 1fr", gap: 10 }}>
          <div>
            <div className="cap" style={{ marginTop: 8 }}>VECTORSCOPE</div>
            <canvas className="scope" style={{ width: "100%" }} ref={(c) => { if (c) drawVectorscope(c, a.input.scopes.vectorscope, a.input.scopes.uv); }} />
          </div>
          <div>
            <div className="cap" style={{ marginTop: 8 }}>CIE 1931 CHROMATICITY</div>
            <canvas className="scope" style={{ width: "100%" }} ref={(c) => { if (c) drawCie(c, a.input.scopes, null); }} />
          </div>
        </div>
      </>
    );
  }
  const o = a.output;
  return (
    <>
      <Scope title="PQ LUMINANCE HISTOGRAM" note="log nits"
        render={(c) => drawPqHist(c, o.histogram.nits_log, o.histogram.nits_log_min, o.histogram.nits_log_max)} />
      <Scope title="HDR WAVEFORM (PQ, log nits)" note="per column"
        render={(c) => drawWaveform(c, o.scopes, "pq", o.histogram.nits_log_min, o.histogram.nits_log_max)} />
      <Scope title="RGB PARADE (code value)" note="channel levels"
        render={(c) => drawParade(c, o.scopes)} />
      <div className="grid" style={{ gridTemplateColumns: "1fr 1fr", gap: 10 }}>
        <div>
          <div className="cap" style={{ marginTop: 8 }}>VECTORSCOPE</div>
          <canvas className="scope" style={{ width: "100%" }} ref={(c) => { if (c) drawVectorscope(c, o.scopes.vectorscope, o.scopes.uv); }} />
        </div>
        <div>
          <div className="cap" style={{ marginTop: 8 }}>CIE 1931 + TARGET GAMUT</div>
          <canvas className="scope" style={{ width: "100%" }} ref={(c) => { if (c) drawCie(c, o.scopes, o.target.gamut); }} />
        </div>
      </div>
    </>
  );
}
