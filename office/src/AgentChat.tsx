import { useEffect, useRef, useState, type FormEvent } from 'react'
import type { AuthTokens } from './auth'
import { useAgentCapabilityActive, type AgentCapabilityStatus } from './agent-shadow-status'
import {
  maxConversationTextBytes,
  openAgentConversationPeer,
  type AgentConversationRun,
  type ConversationState,
  type ConversationTurn,
} from './agent-conversation'
import { AgentChatRecovery } from './agent-chat-recovery'
import { watchAgentChatFocus } from './agent-chat-focus'
import { evidenceSummary } from './agent-evidence'
import { agentAvailabilityTransition, agentUnavailableReason, type AgentAvailability, type AgentShadowReadStatus } from './agent-availability-log'
import type { AppNotificationInput } from './app-notifications'
import { conversationEvents } from './agent-conversation-events'
import { useSessionEvents } from './session-events'
import { livePresentation } from './agent-live'
import { AgentVideoIcon } from './AgentLiveStatus'


export function AgentChat({ thingId, agentStatus, agentShadowStatus = 'ready', sparkplugShadow, sparkplugReady, discoveredRun, tokens, log }: {
  thingId: string
  agentStatus: AgentCapabilityStatus
  agentShadowStatus?: AgentShadowReadStatus
  sparkplugShadow: unknown
  sparkplugReady: boolean
  discoveredRun: AgentConversationRun | null
  tokens: () => Promise<AuthTokens>
  log?: (entry: AppNotificationInput) => void
}) {
  const visible = useAgentCapabilityActive(agentStatus, sparkplugShadow, sparkplugReady)
  const [recovery] = useState(() => new AgentChatRecovery())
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
  if (!visible || !agentStatus.active || !discoveredRun) return null
  return <ConversationPanel key={discoveredRun.runId} run={discoveredRun}
    recovery={recovery} shadowVideo={agentStatus.liveVideoConnected === true} tokens={tokens} />
}

export function AgentReply({ reply, evidence = [] }: Pick<ConversationTurn, 'reply' | 'evidence'>) {
  const details = evidence.flatMap((item) => {
    const summary = evidenceSummary(item)
    return summary === null ? [] : [<li key={item.id}><small>{summary}</small></li>]
  })
  return <>
    <p><span className="agent-chat-speaker">Agent: </span>{reply}</p>
    {details.length > 0 && <ul aria-label="Evidence">{details}</ul>}
  </>
}

function ConversationPanel({ run, recovery, shadowVideo, tokens }: {
  run: AgentConversationRun
  recovery: AgentChatRecovery
  shadowVideo: boolean
  tokens: () => Promise<AuthTokens>
}) {
  const [view, setView] = useState<ConversationState | null>(null)
  const [draft, setDraft] = useState('')
  const [attempt, setAttempt] = useState(0)
  const connection = useRef<ReturnType<AgentChatRecovery['connect']> | null>(null)
  const transcript = useRef<HTMLOListElement>(null)
  const messageInput = useRef<HTMLInputElement>(null)
  const sessionEvents = useSessionEvents()
  const { thingId, runId, deadlineMs, requireLive } = run

  useEffect(() => {
    if (!thingId || !runId || deadlineMs === undefined) return

    let cancelled = false
    // Let Strict Mode retire the first effect before it can request credentials.
    queueMicrotask(() => {
      if (cancelled) return
      let previous: ConversationState | null = null
      const update = (next: ConversationState, recovering: boolean) => {
        for (const entry of conversationEvents(previous, next)) {
          if (entry.once) sessionEvents.event(entry.topic, entry.message, entry.error ? 'error' : 'neutral')
          else sessionEvents.transition(entry.topic, entry.state, entry.message, 'neutral', true)
        }
        previous = next
        setView(recovering ? { ...next, phase: 'connecting', detail: 'Reconnecting…', liveEnded: true } : next)
      }
      connection.current = recovery.connect({ thingId, runId, deadlineMs, requireLive },
        tokens, openAgentConversationPeer(thingId, tokens), update,
        (timeout) => sessionEvents.event('agent-chat-timeout', timeout === 'activation' ?
          'Agent activation deadline reached' : `Agent chat ${timeout} timed out`, timeout === 'activation' ? 'neutral' : 'error'))
    })

    const end = () => {
      cancelled = true
      connection.current?.end()
      connection.current = null
    }
    window.addEventListener('pagehide', end)
    return () => {
      window.removeEventListener('pagehide', end)
      end()
    }
  }, [thingId, runId, deadlineMs, requireLive, tokens, attempt, sessionEvents, recovery])

  useEffect(() => {
    if (transcript.current) transcript.current.scrollTop = transcript.current.scrollHeight
  }, [view?.turns])

  const submit = (event: FormEvent<HTMLFormElement>) => {
    event.preventDefault()
    if (connection.current?.submit(draft)) setDraft('')
  }

  const ready = view?.phase === 'ready'
  useEffect(() => {
    if (ready && messageInput.current) return watchAgentChatFocus(messageInput.current)
  }, [ready])

  const waiting = !!view?.turns.some((turn) => turn.status === 'pending')
  const live = view?.live
  const presentation = live && livePresentation(live, waiting)
  const canRetry = (view?.phase === 'busy' || view?.phase === 'ended')
  const status = view?.phase === 'busy' ? `Busy. ${view.detail}` : view?.detail
  const tooLong = new TextEncoder().encode(draft.trim()).length > maxConversationTextBytes
  const canSend = ready && !waiting && (!presentation || presentation.canSend)
  // Once the first peer update arrives it supersedes polling. A missing or
  // expired update then clears the icon even if the shadow is still green.
  const videoConnected = live?.sequence ? !!presentation?.video : !view?.liveEnded && shadowVideo === true
  return <>
    <section className="card agent-chat-panel" aria-label="Agent chat"
      onKeyDown={(event) => event.stopPropagation()}>
      <div className="agent-chat-status">
        {!live && status && <span role="status">{status}</span>}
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
              <AgentReply reply={turn.reply} evidence={turn.evidence} />
            ) : (
              <small>{turn.status === 'pending' ? 'Waiting for reply' : turn.status === 'failed' ? turn.failure ?? 'The agent could not complete this reply. Try again.' : 'Interrupted'}</small>
            )}
          </li>
        ))}
      </ol>
      <form className="agent-chat-composer" onSubmit={submit}>
        <div className="agent-chat-input agent-chat-live">
          <input ref={messageInput} type="text" aria-label="Message to the agent" placeholder="Message the agent" autoComplete="off"
            value={draft} disabled={!ready} onChange={(event) => setDraft(event.target.value)} />
          <AgentVideoIcon connected={videoConnected} />
          <button type="submit" className="agent-chat-send" aria-label="Send message" title="Send message"
            disabled={!canSend || !draft.trim() || tooLong}>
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
