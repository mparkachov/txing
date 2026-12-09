import { useEffect, useRef, useState, type FormEvent, type ReactNode } from 'react'
import { createPortal } from 'react-dom'
import type { AuthTokens } from './auth'
import { useAgentCapabilityActive, type AgentCapabilityStatus } from './agent-shadow-status'
import {
  AgentConversationSession,
  maxConversationTextBytes,
  openAgentConversationPeer,
  type AgentConversationRun,
  type ConversationState,
  type OpenPeer,
} from './agent-conversation'
import { connectLocalAgent } from './local-agent-conversation'
import { evidenceSummary } from './agent-evidence'
import { AgentDebugControls } from './AgentDebugControls'
import { agentAvailabilityTransition, agentUnavailableReason, type AgentAvailability, type AgentShadowReadStatus } from './agent-availability-log'
import type { AppNotificationInput } from './app-notifications'
import { conversationEvents } from './agent-conversation-events'
import { useSessionEvents } from './session-events'

type AgentDebugProps = { debugTarget?: HTMLElement | null; local: boolean; modeSwitch?: ReactNode }

export function AgentChat({ thingId, agentStatus, agentShadowStatus = 'ready', sparkplugShadow, sparkplugReady, discoveredRun, tokens, debugTarget, log }: {
  thingId: string
  agentStatus: AgentCapabilityStatus
  agentShadowStatus?: AgentShadowReadStatus
  sparkplugShadow: unknown
  sparkplugReady: boolean
  discoveredRun: AgentConversationRun | null
  tokens: () => Promise<AuthTokens>
  debugTarget?: HTMLElement | null
  log?: (entry: AppNotificationInput) => void
}) {
  const [local, setLocal] = useState(false)
  const visible = useAgentCapabilityActive(agentStatus, sparkplugShadow, sparkplugReady)
  const previousAvailability = useRef<AgentAvailability | null>(null)
  useEffect(() => {
    const now = Date.now()
    const current = { thingId, active: visible, ...(!visible ? {
      reason: agentUnavailableReason(agentStatus, agentShadowStatus, sparkplugShadow, sparkplugReady, now),
    } : {}) }
    const entry = agentAvailabilityTransition(previousAvailability.current, current, agentStatus,
      agentShadowStatus, sparkplugShadow, sparkplugReady, now)
    previousAvailability.current = current
    if (entry) log?.(entry)
  }, [thingId, visible, agentStatus, agentShadowStatus, sparkplugShadow, sparkplugReady, log])
  const localAvailable = import.meta.env?.DEV && typeof window !== 'undefined' &&
    (window.location.hostname === 'localhost' || window.location.hostname === '127.0.0.1')
  const modeSwitch = import.meta.env?.DEV && localAvailable ? <button type="button" onClick={() => setLocal((value) => !value)}>
    {local ? 'Use cloud agent' : 'Use local agent'}
  </button> : undefined
  const debug = { debugTarget, local, modeSwitch }
  if (!visible && !localAvailable) return debugTarget ? createPortal(
    <AgentDebugControls local={false} view={null} connectionStatus="Agent chat unavailable." onParameterQueries={() => {}} />, debugTarget,
  ) : null

  return import.meta.env?.DEV && local && localAvailable ? <LocalConversationPanel thingId={thingId} tokens={tokens} {...debug} />
    : visible ? <ConversationPanel key={discoveredRun?.runId} run={discoveredRun} tokens={tokens} {...debug} />
      : debugTarget ? createPortal(<AgentDebugControls local={false} modeSwitch={modeSwitch} view={null}
          connectionStatus="Cloud agent unavailable." onParameterQueries={() => {}} />, debugTarget) : null
}

function LocalConversationPanel({ thingId, tokens, debugTarget, local: localMode, modeSwitch }: {
  thingId: string; tokens: () => Promise<AuthTokens>
} & AgentDebugProps) {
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
  if (!local) {
    const status = failed ? 'Local agent unavailable or connected to a different device.' : 'Connecting to local agent…'
    return <>
      {debugTarget && createPortal(<AgentDebugControls local={localMode} modeSwitch={modeSwitch} view={null}
        connectionStatus={status} onParameterQueries={() => {}} />, debugTarget)}
      <section className="card agent-chat-panel" aria-label="Agent chat">
        <span role="status">{status}</span>
        {failed && <button type="button" onClick={() => setAttempt((value) => value + 1)}>Retry</button>}
      </section>
    </>
  }
  return <ConversationPanel key={`${local.run.runId}-${attempt}`} run={local.run} tokens={tokens} openPeer={local.open}
    onRetry={() => setAttempt((value) => value + 1)} debugTarget={debugTarget} local={localMode} modeSwitch={modeSwitch} />
}

function ConversationPanel({ run, tokens, openPeer, onRetry, debugTarget, local, modeSwitch }: {
  run: AgentConversationRun | null
  tokens: () => Promise<AuthTokens>
  openPeer?: OpenPeer
  onRetry?: () => void
} & AgentDebugProps) {
  const [view, setView] = useState<ConversationState | null>(null)
  const [draft, setDraft] = useState('')
  const [attempt, setAttempt] = useState(0)
  const connection = useRef<AgentConversationSession | null>(null)
  const transcript = useRef<HTMLOListElement>(null)
  const sessionEvents = useSessionEvents()
  const { thingId, runId, deadlineMs } = run ?? {}

  useEffect(() => {
    if (!thingId || !runId || deadlineMs === undefined) return

    let cancelled = false
    // Let Strict Mode retire the first effect before it can request credentials.
    queueMicrotask(() => {
      if (cancelled) return
      let previous: ConversationState | null = null
      const session = new AgentConversationSession({ thingId, runId, deadlineMs }, tokens, (next) => {
        for (const entry of conversationEvents(previous, next)) {
          if (entry.once) sessionEvents.event(entry.topic, entry.message, entry.error ? 'error' : 'neutral')
          else sessionEvents.transition(entry.topic, entry.state, entry.message, 'neutral', true)
        }
        previous = next
        setView(next)
      }, (timeout) => sessionEvents.event('agent-chat-timeout', timeout === 'activation' ?
        'Agent activation deadline reached' : `Agent chat ${timeout} timed out`, timeout === 'activation' ? 'neutral' : 'error'))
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
  }, [thingId, runId, deadlineMs, tokens, openPeer, attempt, sessionEvents])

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
  return <>
    {debugTarget && createPortal(<AgentDebugControls local={local} modeSwitch={modeSwitch} view={view}
      connectionStatus={status} onParameterQueries={(enabled) => { connection.current?.setParameterQueries(enabled) }} />, debugTarget)}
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
  </>
}
