export function AgentVideoIcon({ connected }: { connected: boolean }) {
  const label = connected ? 'GPT-Live receiving video' : 'GPT-Live video unavailable'
  return (
    <span className="agent-live-camera" data-connected={connected} role="img" aria-label={label} title={label}>
      <svg viewBox="0 0 24 24" aria-hidden="true">
        <path d={connected
          ? 'M5 5h8a2 2 0 0 1 2 2v10a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V7a2 2 0 0 1 2-2Z'
          : 'M9 5h4a2 2 0 0 1 2 2v4M3 7v10a2 2 0 0 0 2 2h10M2 2l20 20'} />
        <path d={connected ? 'M15 10l6-4v12l-6-4' : 'M15 10l6-4v11'} />
      </svg>
    </span>
  )
}
