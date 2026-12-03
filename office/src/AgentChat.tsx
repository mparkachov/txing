import { useEffect, useRef, useState, type FormEvent } from 'react'
import { createPortal } from 'react-dom'
import type { AuthTokens } from './auth'
import {
  AgentConversationSession,
  maxConversationTextBytes,
  openAgentConversationPeer,
  type AgentConversationRun,
  type ConversationState,
} from './agent-conversation'

const idle: ConversationState = { phase: 'ended', detail: '', turns: [] }
const titles: Record<ConversationState['phase'], string> = {
  connecting: 'Connecting',
  ready: 'Ready',
  busy: 'Busy',
  ended: 'Ended',
}

export function AgentChat({ run, tokens }: {
  run: AgentConversationRun | null
  tokens: () => Promise<AuthTokens>
}) {
  const [open, setOpen] = useState(false)
  const [view, setView] = useState<ConversationState>(idle)
  const [draft, setDraft] = useState('')
  const connection = useRef<AgentConversationSession | null>(null)
  const latestRun = useRef(run)
  const runId = run?.runId

  useEffect(() => {
    latestRun.current = run
    const active = connection.current
    if (active && (!run || run.runId !== active.run.runId || run.thingId !== active.run.thingId)) {
      active.end('Agent run ended.')
      connection.current = null
    }
  }, [run])

  useEffect(() => {
    const end = () => {
      connection.current?.end('Connection ended.')
      connection.current = null
    }
    window.addEventListener('pagehide', end)
    return () => {
      window.removeEventListener('pagehide', end)
      end()
    }
  }, [])

  const start = () => {
    if (!run) return
    connection.current?.end('Connection ended.')
    const session = new AgentConversationSession(run, async () => {
      const current = latestRun.current
      if (current?.runId !== run.runId || current.thingId !== run.thingId) throw new Error('Agent run ended')
      return tokens()
    }, setView)
    connection.current = session
    session.start(openAgentConversationPeer(run.thingId, tokens))
  }

  const toggle = () => {
    if (!open) {
      setOpen(true)
      start()
      return
    }
    connection.current?.end('Connection ended.')
    connection.current = null
    setOpen(false)
    setDraft('')
    setView(idle)
  }

  const submit = (event: FormEvent<HTMLFormElement>) => {
    event.preventDefault()
    if (connection.current?.run.runId === runId && connection.current?.submit(draft)) setDraft('')
  }

  const ready = view.phase === 'ready' && run !== null
  const tooLong = new TextEncoder().encode(draft.trim()).length > maxConversationTextBytes
  const waiting = view.turns.some((turn) => turn.status === 'pending')

  return (
    <>
      <button type="button" className="agent-chat-button" aria-expanded={open}
        aria-controls={open ? 'agent-chat-panel' : undefined} onClick={toggle}>
        Chat
      </button>
      {open && createPortal(
        <section className="card agent-chat-panel" id="agent-chat-panel" aria-label="Agent chat">
          <div className="agent-chat-heading">
            <h2>Agent chat</h2>
            <button type="button" className="agent-chat-button" onClick={toggle}>Close</button>
          </div>
          <div className="agent-chat-status" role="status">
            <strong>{titles[view.phase]}</strong>
            {' '}{view.detail || (!run ? 'Chat unavailable for this run.' : '')}
          </div>
          <ol className="agent-chat-transcript" aria-label="Conversation" role="log">
            {view.turns.map((turn) => (
              <li key={turn.id}>
                <div><strong>You</strong><p>{turn.text}</p></div>
                {turn.status === 'answered' ? <div><strong>Agent</strong><p>{turn.reply}</p></div>
                  : <small>{turn.status === 'pending' ? 'Waiting for reply' : 'Interrupted'}</small>}
              </li>
            ))}
          </ol>
          {view.phase === 'busy' || view.phase === 'ended' ? (
            <button type="button" className="agent-chat-button" disabled={!run} onClick={start}>Connect</button>
          ) : (
            <form className="agent-chat-composer" onSubmit={submit}
              onKeyDown={(event) => event.stopPropagation()}>
              <textarea aria-label="Message to the agent" value={draft} rows={2} disabled={!ready}
                onChange={(event) => setDraft(event.target.value)} />
              <button type="submit" className="agent-chat-button"
                disabled={!ready || waiting || !draft.trim() || tooLong}>Send</button>
              {tooLong && <small role="status">Message exceeds 4 KiB.</small>}
            </form>
          )}
        </section>,
        document.body,
      )}
    </>
  )
}
