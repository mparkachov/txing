import type { AuthTokens } from './auth'
import {
  AgentConversationSession,
  type AgentConversationRun, type ConversationState, type ConversationTimeout, type OpenPeer,
} from './agent-conversation'

// Cover the native peer's 30 s ICE silence threshold without polling indefinitely.
const delaysMs = [2_000, 4_000, 8_000, 10_000, 10_000, 10_000]

// Owned by one device view. A stale shadow can temporarily unmount its panel.
// Only the retry budget survives that gap, never credentials, messages or grants.
export class AgentChatRecovery {
  private pending?: { run: AgentConversationRun; until: number; attempts: number }

  private remember(run: AgentConversationRun) {
    this.pending = { run, until: Math.min(Date.now() + 60_000, run.deadlineMs), attempts: 0 }
  }

  private nextDelay(state: ConversationState) {
    if (!this.pending || !(state.transportLost || state.phase === 'busy')) return
    const delay = delaysMs[this.pending.attempts]
    if (!delay || Date.now() + delay >= this.pending.until) return
    this.pending.attempts++
    return delay
  }

  connect(
    run: AgentConversationRun, tokens: () => Promise<AuthTokens>, open: OpenPeer,
    update: (state: ConversationState, recovering: boolean) => void,
    onTimeout: (timeout: ConversationTimeout) => void,
  ) {
    const prior = this.pending
    if (prior && (prior.run.thingId !== run.thingId || prior.run.runId !== run.runId ||
        prior.run.deadlineMs !== run.deadlineMs || prior.run.requireLive !== run.requireLive ||
        Date.now() >= prior.until)) this.pending = undefined

    let session: AgentConversationSession
    let timer: ReturnType<typeof setTimeout> | undefined
    let admitted = false
    let stopped = false

    const start = () => {
      session = new AgentConversationSession(run, tokens, onState, onTimeout)
      session.start(open)
    }

    const onState = (state: ConversationState) => {
      if (state.phase === 'ready') {
        admitted = true
        this.pending = undefined
      } else if (!stopped && (state.phase === 'ended' || state.phase === 'busy')) {
        if (admitted && state.transportLost) this.remember(run)
        admitted = false
        const delay = this.nextDelay(state)
        if (delay === undefined) this.pending = undefined
        else timer = setTimeout(() => {
          if (stopped) return
          // A background timer may fire long after its scheduled time.
          if (this.pending && Date.now() < this.pending.until) start()
          else {
            this.pending = undefined
            update(state, false)
          }
        }, delay)
      }
      update(state, !stopped && !!this.pending)
    }

    start()
    return {
      submit: (text: string) => session.submit(text),
      end: () => {
        if (stopped) return
        stopped = true
        clearTimeout(timer)
        if (admitted) this.remember(run)
        session.end('Connection ended.')
      },
    }
  }
}
