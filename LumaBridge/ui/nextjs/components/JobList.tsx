"use client";
// SPDX-License-Identifier: MIT
import { useCallback, useEffect, useState } from "react";
import { deleteJob, jobFile, listJobs, type JobSummary } from "@/lib/api";

export default function JobList({ onLoad }: { onLoad: (id: string) => void }) {
  const [jobs, setJobs] = useState<JobSummary[]>([]);
  const [busy, setBusy] = useState(false);

  const refresh = useCallback(async () => {
    try { setJobs(await listJobs()); } catch { /* engine offline */ }
  }, []);

  useEffect(() => { refresh(); }, [refresh]);
  useEffect(() => {
    const t = setInterval(refresh, 2000);
    return () => clearInterval(t);
  }, [refresh]);

  return (
    <div className="card">
      <h3>Job queue <span className="tag">{jobs.length}</span></h3>
      <div className="scrollx">
        <table className="jobs">
          <thead>
            <tr><th>ID</th><th>Type</th><th>Input</th><th>Status</th><th>Stage</th><th /></tr>
          </thead>
          <tbody>
            {jobs.map((j) => (
              <tr key={j.id}>
                <td style={{ fontFamily: "var(--mono)", fontSize: 11 }}>{j.id}</td>
                <td>{j.kind}</td>
                <td style={{ whiteSpace: "normal" }}>{j.input}</td>
                <td>
                  <span className={`pill ${j.status}`}>
                    {j.status}
                    {j.status === "running" ? ` ${Math.round(j.progress * 100)}%` : ""}
                  </span>
                </td>
                <td style={{ whiteSpace: "normal", color: "var(--dim)" }}>{j.error || j.stage}</td>
                <td>
                  {j.status === "done" && (
                    <>
                      <button className="btn ghost" style={{ padding: "6px 10px", fontSize: 12, marginRight: 8 }}
                        onClick={() => onLoad(j.id)}>load</button>
                      <a href={jobFile(j.id, "analytics.json")} download style={{ marginRight: 8, color: "var(--accent2)", fontSize: 12 }}>json</a>
                    </>
                  )}
                  <button className="btn ghost" style={{ padding: "6px 10px", fontSize: 12 }}
                    onClick={async () => { setBusy(true); await deleteJob(j.id); await refresh(); setBusy(false); }}
                    disabled={busy}>delete</button>
                </td>
              </tr>
            ))}
          </tbody>
        </table>
        {jobs.length === 0 && <div className="empty">Queue is empty — process something in the workspace.</div>}
      </div>
    </div>
  );
}
