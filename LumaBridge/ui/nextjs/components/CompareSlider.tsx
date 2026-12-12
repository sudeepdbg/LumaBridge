"use client";
// SPDX-License-Identifier: MIT
import { useRef, useState } from "react";

export default function CompareSlider({
  before, after,
}: { before: string; after: string }) {
  const ref = useRef<HTMLDivElement>(null);
  const [cut, setCut] = useState(50);
  const [dragging, setDragging] = useState(false);

  const set = (clientX: number) => {
    const r = ref.current?.getBoundingClientRect();
    if (!r) return;
    setCut(Math.min(100, Math.max(0, ((clientX - r.left) / r.width) * 100)));
  };

  return (
    <div
      ref={ref}
      className="compare"
      style={{ cursor: "ew-resize" }}
      onPointerDown={(e) => {
        setDragging(true);
        (e.target as HTMLElement).setPointerCapture?.(e.pointerId);
        set(e.clientX);
      }}
      onPointerMove={(e) => dragging && set(e.clientX)}
      onPointerUp={() => setDragging(false)}
    >
      {/* eslint-disable-next-line @next/next/no-img-element */}
      <img src={before} alt="SDR source" />
      <div className="after" style={{ width: `${cut}%` }}>
        {/* eslint-disable-next-line @next/next/no-img-element */}
        <img src={after} alt="HDR result (PQ)" style={{ width: `${(100 / cut) * 100}%`, maxWidth: "none" }} />
      </div>
      <div className="handle" style={{ left: `${cut}%` }} />
      <span className="lbl l">SDR SOURCE</span>
      <span className="lbl r">HDR · PQ</span>
    </div>
  );
}
