import { useEffect, useRef, useState, type FormEvent } from 'react'
import type { AuthTokens } from './auth'
import { useAgentCapabilityActive, type AgentCapabilityStatus } from './agent-shadow-status'
import {
  AgentConversationSession,
  maxConversationTextBytes,
  openAgentConversationPeer,
  type AgentConversationRun,
  type ConversationState,
} from './agent-conversation'

export function AgentChat({ agentStatus, sparkplugShadow, sparkplugReady, discoveredRun, tokens }: {
  agentStatus: AgentCapabilityStatus
  sparkplugShadow: unknown
  sparkplugReady: boolean
  discoveredRun: AgentConversationRun | null
  tokens: () => Promise<AuthTokens>
}) {
  const visible = useAgentCapabilityActive(agentStatus, sparkplugShadow, sparkplugReady)
  if (!visible) return null

  return <ConversationPanel key={discoveredRun?.runId} run={discoveredRun} tokens={tokens} />
}

function ConversationPanel({ run, tokens }: {
  run: AgentConversationRun | null
  tokens: () => Promise<AuthTokens>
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
      session.start(openAgentConversationPeer(thingId, tokens))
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
  }, [thingId, runId, deadlineMs, tokens, attempt])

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

  return (
    <section className="card agent-chat-panel" aria-label="Agent chat"
      onKeyDown={(event) => event.stopPropagation()}>
      <div className="agent-chat-status">
        <span role="status">{status}</span>
        {canRetry && (
          <button type="button" className="agent-chat-retry" onClick={() => setAttempt((previous) => previous + 1)}>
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
              <p><span className="agent-chat-speaker">Agent: </span>{turn.reply}</p>
            ) : (
              <small>{turn.status === 'pending' ? 'Waiting for reply' : 'Interrupted'}</small>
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
