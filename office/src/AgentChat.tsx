import { useEffect, useRef, useState, type FormEvent } from 'react'
import type { AuthTokens } from './auth'
import { useAgentCapabilityActive, type AgentCapabilityStatus } from './agent-shadow-status'
import {
  AgentConversationSession,
  maxConversationTextBytes,
  openAgentConversationPeer,
  type AgentConversationRun,
  type ConversationState,
  type ConversationEvidence,
  type OpenPeer,
} from './agent-conversation'
import { connectLocalAgent } from './local-agent-conversation'

function evidenceSummary(evidence: ConversationEvidence): string {
  const data = evidence.data
  const status = typeof data.availability === 'string' ? data.availability.replaceAll('_', ' ') : 'unavailable'
  if (status !== 'available') return `${evidence.tool.replaceAll('_', ' ')}: ${status}`
  const age = typeof data.ageMs === 'number' ? ` · ${Math.max(0, Math.round(data.ageMs))} ms old` : ''
  if (evidence.tool === 'describe_vehicle')
    return `Vehicle: ${String(data.vehicleTypeName ?? data.vehicleType ?? 'unknown')} · autopilot: ${String(data.autopilotName ?? data.autopilot ?? 'unknown')}`
  if (evidence.tool === 'inspect_telemetry') {
    const values = Array.isArray(data.values) ? data.values.map((value: unknown) => {
      if (!value || typeof value !== 'object') return '?'
      const item = value as Record<string, unknown>
      return String(item.number ?? item.integer ?? item.text ?? '?')
    }).join(', ') : '?'
    const degrees = typeof data.degrees === 'number' && Number.isFinite(data.degrees) ? ` (${data.degrees} degrees)` : ''
    return `${String(data.message ?? 'Telemetry')}.${String(data.field ?? 'field')}: ${values}${data.unit ? ` ${String(data.unit)}` : ''}${degrees}${age}`
  }
  if (evidence.tool === 'read_parameter')
    return `${String(data.name ?? 'Parameter')}: ${String(data.number ?? data.integer ?? data.valueAvailability ?? 'unavailable')}${age}`
  if (evidence.tool === 'search_parameters') {
    const matches = Array.isArray(data.matches) ? data.matches : []
    const names = matches.flatMap((entry: unknown) => {
      if (!entry || typeof entry !== 'object') return []
      const name = (entry as Record<string, unknown>).name
      return typeof name === 'string' && name.length <= 16 ? [name] : []
    })
    const displayed = names.slice(0, 12)
    return `Parameter search: ${matches.length} matches${displayed.length ? ` · ${displayed.join(', ')}` : ''}${names.length > displayed.length || data.matchesTruncated ? ' · more matches' : ''}${data.complete ? '' : ' · incomplete inventory'}`
  }
  return evidence.tool.replaceAll('_', ' ')
}

export function AgentChat({ thingId, agentStatus, sparkplugShadow, sparkplugReady, discoveredRun, tokens }: {
  thingId: string
  agentStatus: AgentCapabilityStatus
  sparkplugShadow: unknown
  sparkplugReady: boolean
  discoveredRun: AgentConversationRun | null
  tokens: () => Promise<AuthTokens>
}) {
  const [local, setLocal] = useState(false)
  const visible = useAgentCapabilityActive(agentStatus, sparkplugShadow, sparkplugReady)
  const localAvailable = import.meta.env?.DEV && typeof window !== 'undefined' &&
    (window.location.hostname === 'localhost' || window.location.hostname === '127.0.0.1')
  if (!visible && !localAvailable) return null

  return <>
    {localAvailable && <button type="button" onClick={() => setLocal(!local)}>
      {local ? 'Use cloud agent' : 'Use local agent'}
    </button>}
    {local && localAvailable ? <LocalConversationPanel thingId={thingId} tokens={tokens} />
      : visible ? <ConversationPanel key={discoveredRun?.runId} run={discoveredRun} tokens={tokens} /> : null}
  </>
}

function LocalConversationPanel({ thingId, tokens }: { thingId: string; tokens: () => Promise<AuthTokens> }) {
  const [attempt, setAttempt] = useState(0)
  const [result, setResult] = useState<{ attempt: number; local?: Awaited<ReturnType<typeof connectLocalAgent>> } | null>(null)
  useEffect(() => {
    let cancelled = false
    let connection: Awaited<ReturnType<typeof connectLocalAgent>> | undefined
    // Let Strict Mode retire the first effect before opening the single local slot.
    queueMicrotask(() => {
      if (cancelled) return
      void connectLocalAgent(thingId).then((value) => {
        connection = value
        if (cancelled) value.close()
        else setResult({ attempt, local: value })
      }).catch(() => { if (!cancelled) setResult({ attempt }) })
    })
    return () => { cancelled = true; connection?.close() }
  }, [thingId, attempt])
  const local = result?.attempt === attempt ? result.local : undefined
  const failed = result?.attempt === attempt && !local
  if (!local) return <section className="card agent-chat-panel" aria-label="Agent chat">
    <span role="status">{failed ? 'Local agent unavailable or connected to a different device.' : 'Connecting to local agent…'}</span>
    {failed && <button type="button" onClick={() => setAttempt((value) => value + 1)}>Retry</button>}
  </section>
  return <ConversationPanel key={`${local.run.runId}-${attempt}`} run={local.run} tokens={tokens} openPeer={local.open}
    onRetry={() => setAttempt((value) => value + 1)} />
}

function ConversationPanel({ run, tokens, openPeer, onRetry }: {
  run: AgentConversationRun | null
  tokens: () => Promise<AuthTokens>
  openPeer?: OpenPeer
  onRetry?: () => void
}) {
  const [view, setView] = useState<ConversationState | null>(null)
  const [draft, setDraft] = useState('')
  const [attempt, setAttempt] = useState(0)
  const connection = useRef<AgentConversationSession | null>(null)
  const transcript = useRef<HTMLOListElement>(null)
  const { thingId, runId, deadlineMs } = run ?? {}

  useEffect(() => {
    if (!thingId || !runId || deadlineMs === undefined) return

    let cancelled = false
    // Let Strict Mode retire the first effect before it can request credentials.
    queueMicrotask(() => {
      if (cancelled) return
      const session = new AgentConversationSession({ thingId, runId, deadlineMs }, tokens, setView)
      connection.current = session
      session.start(openPeer ?? openAgentConversationPeer(thingId, tokens))
    })

    const end = () => {
      cancelled = true
      connection.current?.end('Connection ended.')
      connection.current = null
    }
    window.addEventListener('pagehide', end)
    return () => {
      window.removeEventListener('pagehide', end)
      end()
    }
  }, [thingId, runId, deadlineMs, tokens, openPeer, attempt])

  useEffect(() => {
    if (transcript.current) transcript.current.scrollTop = transcript.current.scrollHeight
  }, [view?.turns])

  const submit = (event: FormEvent<HTMLFormElement>) => {
    event.preventDefault()
    if (connection.current?.submit(draft)) setDraft('')
  }

  const ready = view?.phase === 'ready'
  const canRetry = run !== null && (view?.phase === 'busy' || view?.phase === 'ended')
  const status = !run ? 'Chat unavailable for this run.'
    : view?.phase === 'busy' ? `Busy. ${view.detail}`
      : view?.detail || (ready ? '' : 'Connecting…')
  const tooLong = new TextEncoder().encode(draft.trim()).length > maxConversationTextBytes
  const waiting = view?.turns.some((turn) => turn.status === 'pending')
  const parameterStatus = !view?.parameterQueries.enabled ? 'Parameter queries are disabled.'
    : view.parameterQueries.status === 'telemetry_unavailable' ? 'No current MAVLink traffic.'
      : view.parameterQueries.status === 'ineligible_redcon' ? 'Parameter queries are unavailable at this REDCON. Telemetry remains available.'
        : view.parameterQueries.status === 'manual_busy' ? 'The control lease is in use. Telemetry remains available.'
          : view.parameterQueries.status === 'lease_busy' ? 'The last query found the control lease busy. Telemetry remains available.'
            : 'A free lease is requested only when a query needs it.'

  return (
    <section className="card agent-chat-panel" aria-label="Agent chat"
      onKeyDown={(event) => event.stopPropagation()}>
      <div className="agent-chat-status">
        <span role="status">{status}</span>
        {canRetry && (
          <button type="button" className="agent-chat-retry" onClick={() => onRetry ? onRetry() : setAttempt((previous) => previous + 1)}>
            Retry
          </button>
        )}
      </div>
      {view?.parameterQueries.supported && (
        <div className="agent-chat-parameter-queries">
          <label>
            <input type="checkbox" checked={view.parameterQueries.enabled}
              disabled={!ready || view.parameterQueries.pending}
              onChange={(event) => connection.current?.setParameterQueries(event.target.checked)} />
            Enable parameter queries
          </label>
          <small>Uses an available control lease. Releasing it can stop or land the vehicle.</small>
          <small role="status">{parameterStatus}</small>
          {view.parameterQueries.pending && <small role="status">Updating setting…</small>}
          {view.parameterQueries.detail && <small role="status">{view.parameterQueries.detail}</small>}
        </div>
      )}
      <ol ref={transcript} className="agent-chat-transcript" aria-label="Conversation" role="log"
        tabIndex={view?.turns.length ? 0 : undefined}>
        {view?.turns.map((turn) => (
          <li key={turn.id}>
            <p className="agent-chat-sent">
              <span className="agent-chat-speaker">You: </span>{turn.text}
            </p>
            {turn.status === 'answered' ? (
              <>
                <p><span className="agent-chat-speaker">Agent: </span>{turn.reply}</p>
                {turn.evidence && <ul aria-label="Evidence">{turn.evidence.map((item) => <li key={item.id}><small>{evidenceSummary(item)}</small></li>)}</ul>}
              </>
            ) : (
              <small>{turn.status === 'pending' ? 'Waiting for reply' : turn.status === 'failed' ? turn.failure ?? 'The agent could not complete this reply. Try again.' : 'Interrupted'}</small>
            )}
          </li>
        ))}
      </ol>
      <form className="agent-chat-composer" onSubmit={submit}>
        <div className="agent-chat-input">
          <input type="text" aria-label="Message to the agent" placeholder="Message the agent" autoComplete="off"
            value={draft} disabled={!ready} onChange={(event) => setDraft(event.target.value)} />
          <button type="submit" className="agent-chat-send" aria-label="Send message" title="Send message"
            disabled={!ready || waiting || !draft.trim() || tooLong}>
            <svg viewBox="0 0 16 16" aria-hidden="true" focusable="false">
              <path d="M8 13V3m-4 4 4-4 4 4" />
            </svg>
          </button>
        </div>
        {tooLong && <small role="status">Message exceeds 4 KiB.</small>}
      </form>
    </section>
  )
}
