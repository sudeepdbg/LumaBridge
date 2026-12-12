// SPDX-License-Identifier: MIT
import type { Metadata } from "next";
import "./globals.css";

export const metadata: Metadata = {
  title: "LumaBridge — SDR → HDR workstation",
  description:
    "Transform low-fidelity compressed SDR media into production-grade, scene-referred HDR with ACES2065-1 output. Local C++/ONNX engine, MIT licensed.",
};

export default function RootLayout({ children }: { children: React.ReactNode }) {
  return (
    <html lang="en">
      <body>{children}</body>
    </html>
  );
}
