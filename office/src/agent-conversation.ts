import type { AuthTokens } from './auth'
import { createCredentialProvider } from './aws-credentials'
import { extractReportedState } from './sparkplug-model'

export type AgentConversationRun = { thingId: string; runId: string; deadlineMs: number }
export type ConversationTurn = { id: number; text: string; status: 'pending' | 'answered' | 'interrupted'; reply?: string }
export type ConversationState = {
  phase: 'connecting' | 'ready' | 'busy' | 'ended'
  detail: string
  turns: readonly ConversationTurn[]
}

const label = 'txing.conversation.v1'
const unavailable = 'Chat unavailable for this run.'
const encoder = new TextEncoder()
export const maxConversationTextBytes = 4 * 1024
type Tokens = () => Promise<AuthTokens>
type OpenPeer = (accept: (channel: RTCDataChannel) => void, signal: AbortSignal, ended: () => void) => Promise<void>

const object = (value: unknown): Record<string, unknown> | null =>
  value !== null && typeof value === 'object' && !Array.isArray(value) ? value as Record<string, unknown> : null

export function readAgentConversationRun(
  shadow: unknown, thingId: string, now: number, expectedActivation?: string | null,
): AgentConversationRun | null {
  const reported = object(extractReportedState(shadow))
  const lifecycle = object(reported?.lifecycle)
  const run = object(reported?.run)
  const activation = object(reported?.activation)
  if (lifecycle?.state !== 'running' || typeof run?.id !== 'string' || run.id.length === 0 ||
      typeof activation?.id !== 'string' || activation.id.length === 0 ||
      (expectedActivation !== undefined && expectedActivation !== activation.id) ||
      typeof activation.deadline !== 'number' || !Number.isSafeInteger(activation.deadline) ||
      !Number.isSafeInteger(activation.deadline * 1_000) || activation.deadline * 1_000 <= now) return null
  return { thingId, runId: run.id, deadlineMs: activation.deadline * 1_000 }
}

export function openAgentConversationPeer(thingId: string, tokens: Tokens, forceTurn = false): OpenPeer {
  return async (accept, signal, ended) => {
    const { connectKvsViewer } = await import('./kvs-viewer-peer')
    const { idToken } = await tokens()
    signal.throwIfAborted()
    await connectKvsViewer(
      `${thingId}-agent-conversation`,
      createCredentialProvider(idToken),
      forceTurn,
      (peer) => {
        accept(peer.createDataChannel(label, { ordered: true }))
        peer.addEventListener('connectionstatechange', () => {
          if (peer.connectionState === 'failed' || peer.connectionState === 'disconnected') {
            ended()
          }
        })
      },
      signal,
    )
  }
}

export class AgentConversationSession {
  readonly run: AgentConversationRun
  private readonly tokens: Tokens
  private readonly update: (state: ConversationState) => void
  private readonly lifetime = new AbortController()
  private state: ConversationState = { phase: 'connecting', detail: '', turns: [] }
  private channel?: RTCDataChannel
  private answerApplied = false
  private identified = false
  private credentialsSent = false
  private nextTurn = 1
  private connectTimeout?: ReturnType<typeof setTimeout>
  private runTimeout?: ReturnType<typeof setTimeout>
  private replyTimeout?: ReturnType<typeof setTimeout>

  constructor(
    run: AgentConversationRun, tokens: Tokens, update: (state: ConversationState) => void,
  ) {
    this.run = run
    this.tokens = tokens
    this.update = update
  }

  start(open: OpenPeer): void {
    this.update(this.state)
    if (Date.now() >= this.run.deadlineMs) {
      this.end('Agent run ended.')
      return
    }
    this.runTimeout = setTimeout(() => this.end('Agent run ended.'), this.run.deadlineMs - Date.now())
    this.connectTimeout = setTimeout(() => this.end(this.setupFailure('handshake timed out')), 28_000)
    void open((channel) => this.bind(channel), this.lifetime.signal, () => this.end(
      this.state.phase === 'connecting' ? this.setupFailure('peer disconnected') : 'Connection ended.',
    )).then(() => { this.answerApplied = true })
      .catch(() => this.end(this.setupFailure('signaling failed')))
  }

  private setupFailure(reason: string): string {
    if (!import.meta.env?.DEV) return unavailable
    const channelState = this.channel?.readyState ?? 'absent'
    return `${unavailable} Local diagnostics (${reason}, answer ${this.answerApplied ? 'applied' : 'pending'}, data channel ${channelState}, identity ${this.identified ? 'verified' : 'pending'}, auth ${this.credentialsSent ? 'sent' : 'pending'}).`
  }

  private bind(channel: RTCDataChannel): void {
    if (this.lifetime.signal.aborted) {
      channel.close()
      return
    }
    this.channel = channel
    channel.addEventListener('message', (event) => {
      if (typeof event.data === 'string') this.receive(event.data)
    })
    channel.addEventListener('close', () => this.end(
      this.state.phase === 'connecting' ? this.setupFailure('data channel closed') : 'Connection ended.',
    ))
    channel.addEventListener('error', () => this.end('Connection ended.'))
  }

  private receive(raw: string): void {
    if (this.lifetime.signal.aborted) return
    if (Date.now() >= this.run.deadlineMs) {
      this.end('Agent run ended.')
      return
    }
    if (raw.length > 16 * 1024) return
    let message: Record<string, unknown> | null
    try { message = object(JSON.parse(raw)) }
    catch { this.end(unavailable); return }
    if (this.state.phase === 'connecting') {
      if (message?.type === 'hello' && !this.identified) {
        if (message.thingId !== this.run.thingId || message.runId !== this.run.runId) {
          this.end('The agent run changed. Reconnect to chat.')
          return
        }
        this.identified = true
        void this.tokens().then(({ accessToken }) => {
          if (this.lifetime.signal.aborted) return
          if (Date.now() >= this.run.deadlineMs) {
            this.end('Agent run ended.')
            return
          }
          this.credentialsSent = this.send({ type: 'auth', token: accessToken })
          if (!this.credentialsSent) this.end(this.setupFailure('auth send failed'))
        }).catch(() => this.end('Sign in again to chat.'))
      } else if (this.credentialsSent && message?.type === 'ready' &&
                 Array.isArray(message.features) && message.features.includes('text')) {
        clearTimeout(this.connectTimeout)
        this.set({ ...this.state, phase: 'ready' })
      } else if (this.credentialsSent && message?.type === 'busy') {
        this.end('Another Office conversation is active.', 'busy')
      } else if (this.credentialsSent && message?.type === 'error' && message.code === 'unauthorized') {
        this.end('Office authentication failed. Sign in again to chat.')
      } else {
        this.end(unavailable)
      }
      return
    }
    if (this.state.phase !== 'ready' || message?.type !== 'reply' || typeof message.text !== 'string') return
    const { id, text } = message
    const pending = this.state.turns.find((turn) => turn.id === id && turn.status === 'pending')
    if (!pending) return
    clearTimeout(this.replyTimeout)
    this.set({ ...this.state, turns: this.state.turns.map((turn) => turn === pending
      ? { ...turn, status: 'answered', reply: text } : turn) })
  }

  submit(value: string): boolean {
    const text = value.trim()
    if (this.state.phase !== 'ready' || !text || encoder.encode(text).length > maxConversationTextBytes ||
        this.state.turns.some((turn) => turn.status === 'pending')) return false
    if (Date.now() >= this.run.deadlineMs) {
      this.end('Agent run ended.')
      return false
    }
    const id = this.nextTurn++
    if (!this.send({ type: 'message', id, text })) {
      this.end('The message could not be sent.')
      return false
    }
    this.set({ ...this.state, turns: [...this.state.turns.slice(-99), { id, text, status: 'pending' }] })
    this.replyTimeout = setTimeout(() => this.end('The agent did not reply. Reconnect to chat.'), 10_000)
    return true
  }

  private send(message: Record<string, unknown>): boolean {
    if (this.channel?.readyState !== 'open') return false
    try {
      this.channel.send(JSON.stringify(message))
      return true
    } catch { return false }
  }

  end(detail: string, phase: 'ended' | 'busy' = 'ended'): void {
    if (this.lifetime.signal.aborted) return
    this.send({ type: 'close' })
    this.lifetime.abort()
    this.channel?.close()
    clearTimeout(this.connectTimeout)
    clearTimeout(this.runTimeout)
    clearTimeout(this.replyTimeout)
    this.set({ phase, detail, turns: this.state.turns.map((turn) => turn.status === 'pending'
      ? { ...turn, status: 'interrupted' } : turn) })
  }

  private set(state: ConversationState): void {
    this.state = state
    this.update(state)
  }
}
