import type { AuthTokens } from './auth'
import { createCredentialProvider } from './aws-credentials'
import { readAgentStatus } from './agent-shadow-status'
import { extractReportedState } from './sparkplug-model'
import { liveFeatures, livePresentation, readLiveUpdate, type LiveConversation } from './agent-live'

export type AgentConversationRun = { thingId: string; runId: string; deadlineMs: number; requireLive?: boolean }
export type ConversationEvidence = { id: string; tool: string; data: Record<string, unknown> }
export type ConversationTurn = { id: number; text: string; status: 'pending' | 'answered' | 'interrupted' | 'failed'; reply?: string; failure?: string; evidence?: readonly ConversationEvidence[] }
export type ParameterQueryStatus = 'disabled' | 'ready' | 'telemetry_unavailable' | 'ineligible_redcon' | 'manual_busy' | 'lease_busy' | 'unknown'
export type ConversationTimeout = 'handshake' | 'reply' | 'parameter setting' | 'activation'
export type ConversationState = {
  phase: 'connecting' | 'ready' | 'busy' | 'ended'
  transportLost?: boolean
  detail: string
  turns: readonly ConversationTurn[]
  parameterQueries: { supported: boolean; enabled: boolean; pending: boolean; status: ParameterQueryStatus; detail: string }
  telemetry: boolean
  live?: LiveConversation
  liveEnded?: boolean
}

const label = 'txing.conversation.v1'
const unavailable = 'Chat unavailable for this run.'
const encoder = new TextEncoder()
export const maxConversationTextBytes = 4 * 1024
export const evidenceUnavailableMessage = 'The agent could not verify the evidence for this reply. Check the device state before repeating any command.'
type Tokens = () => Promise<AuthTokens>
export type OpenPeer = (accept: (channel: RTCDataChannel) => void, signal: AbortSignal, ended: () => void) => Promise<void>

const object = (value: unknown): Record<string, unknown> | null =>
  value !== null && typeof value === 'object' && !Array.isArray(value) ? value as Record<string, unknown> : null
const parameterStatus = (value: unknown): ParameterQueryStatus =>
  value === 'disabled' || value === 'ready' || value === 'telemetry_unavailable' || value === 'ineligible_redcon' ||
  value === 'manual_busy' || value === 'lease_busy' ? value : 'unknown'
const turnFailure = (code: unknown): string => {
  switch (code) {
    case 'model_rejected': return 'The configured model was rejected. Your message was not sent.'
    case 'reply_invalid': return 'The model returned an invalid reply. Try again.'
    case 'evidence_unavailable': return evidenceUnavailableMessage
    case 'provider_unavailable': return 'The model service is unavailable. Try again.'
    case 'turn_unavailable': return 'This reply was interrupted or expired. Try again.'
    case 'turn_busy': return 'The agent is still working on another reply. Try again.'
    default: return 'The agent could not complete this reply. Try again.'
  }
}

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
  if (!readAgentStatus(shadow, now, expectedActivation).active) return null
  return { thingId, runId: run.id, deadlineMs: activation.deadline * 1_000, requireLive: true }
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
  private readonly onTimeout: (timeout: ConversationTimeout) => void
  private readonly lifetime = new AbortController()
  private state: ConversationState = {
    phase: 'connecting', detail: '', turns: [], telemetry: false,
    parameterQueries: { supported: false, enabled: false, pending: false, status: 'disabled', detail: '' },
  }
  private channel?: RTCDataChannel
  private identified = false
  private credentialsSent = false
  private nextTurn = 1
  private connectTimeout?: ReturnType<typeof setTimeout>
  private runTimeout?: ReturnType<typeof setTimeout>
  private replyTimeout?: ReturnType<typeof setTimeout>
  private liveTimeout?: ReturnType<typeof setTimeout>
  private replyTimeoutMs = 10_000
  private parameterTimeout?: ReturnType<typeof setTimeout>
  private nextParameterRequest = 1
  private pendingParameterRequest?: { id: number; enabled: boolean }

  constructor(
    run: AgentConversationRun, tokens: Tokens, update: (state: ConversationState) => void,
    onTimeout: (timeout: ConversationTimeout) => void = () => {},
  ) {
    this.run = run
    this.tokens = tokens
    this.update = update
    this.onTimeout = onTimeout
  }

  start(open: OpenPeer): void {
    this.update(this.state)
    if (Date.now() >= this.run.deadlineMs) {
      this.end('Agent run ended.')
      return
    }
    this.runTimeout = setTimeout(() => this.end('Agent run ended.'), this.run.deadlineMs - Date.now())
    this.connectTimeout = setTimeout(() => { this.onTimeout('handshake'); this.transportLost() }, 28_000)
    void open((channel) => this.bind(channel), this.lifetime.signal, () => this.transportLost())
      .catch(() => this.transportLost())
  }

  private transportLost(): void {
    this.end(this.state.phase === 'connecting' ? unavailable : 'Connection ended.', 'transport')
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
    channel.addEventListener('close', () => this.transportLost())
    channel.addEventListener('error', () => this.transportLost())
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
          this.credentialsSent = this.send({ type: 'auth', token: accessToken, features: ['parameter_queries_v1', 'telemetry_v1', ...liveFeatures] })
          if (!this.credentialsSent) this.transportLost()
        }).catch(() => this.end('Sign in again to chat.'))
      } else if (this.credentialsSent && message?.type === 'ready' &&
                 Array.isArray(message.features) && message.features.includes('text')) {
        clearTimeout(this.connectTimeout)
        const telemetry = message.features.includes('telemetry_v1')
        const features = message.features
        const live = telemetry && liveFeatures.every((feature) => features.includes(feature))
          ? { sequence: 0 } : undefined
        if (this.run.requireLive && !live) { this.end(unavailable); return }
        const timeout = message.replyTimeoutMs
        this.replyTimeoutMs = telemetry && typeof timeout === 'number' && Number.isInteger(timeout) && timeout >= 35_000 && timeout <= 65_000
          ? timeout : telemetry ? 35_000 : 10_000
        this.set({ ...this.state, phase: 'ready', telemetry, live, parameterQueries: {
          supported: message.features.includes('parameter_queries_v1'), enabled: false, pending: false, status: 'disabled', detail: '',
        } })
      } else if (this.credentialsSent && message?.type === 'busy') {
        this.end('Another Office conversation is active.', 'busy')
      } else if (this.credentialsSent && message?.type === 'error' && message.code === 'unauthorized') {
        this.end('Office authentication failed. Sign in again to chat.')
      } else {
        this.end(unavailable)
      }
      return
    }
    if (this.state.phase !== 'ready') return
    if (message?.type === 'live_status' && this.state.live) {
      const live = readLiveUpdate(this.state.live, message, Date.now())
      if (live === this.state.live) return
      clearTimeout(this.liveTimeout)
      if (live.sample) {
        this.liveTimeout = setTimeout(() => {
          const current = this.state.live
          if (current?.sequence === live.sequence) this.set({ ...this.state, live: { ...current, sample: undefined } })
        }, Math.max(0, live.sample.expiresAt - Date.now()))
      }
      this.set({ ...this.state, live })
      return
    }
    if (message?.type === 'parameter_queries') {
      const request = this.pendingParameterRequest
      if (!request || message.id !== request.id || typeof message.enabled !== 'boolean') return
      clearTimeout(this.parameterTimeout)
      this.pendingParameterRequest = undefined
      this.set({ ...this.state, parameterQueries: {
        supported: true, enabled: message.enabled, pending: false, status: parameterStatus(message.status),
        detail: request.enabled !== message.enabled ? 'The parameter query setting was not applied.' : '',
      } })
      return
    }
    if (message?.type === 'parameter_queries_status' && this.state.parameterQueries.enabled) {
      this.set({ ...this.state, parameterQueries: { ...this.state.parameterQueries, status: parameterStatus(message.status) } })
      return
    }
    if (message?.type === 'turn_error') {
      const pending = this.state.turns.find((turn) => turn.id === message.id && turn.status === 'pending')
      if (!pending) return
      clearTimeout(this.replyTimeout)
      this.set({ ...this.state,
        turns: this.state.turns.map((turn) => turn === pending ? { ...turn, status: 'failed', failure: turnFailure(message.code) } : turn) })
      return
    }
    if (message?.type !== 'reply' || typeof message.text !== 'string') return
    const { id, text } = message
    const pending = this.state.turns.find((turn) => turn.id === id && turn.status === 'pending')
    if (!pending) return
    clearTimeout(this.replyTimeout)
    const evidence = Array.isArray(message.evidence) ? message.evidence.flatMap((entry): ConversationEvidence[] => {
      const item = object(entry), data = object(item?.data)
      return item && data && typeof item.id === 'string' && typeof item.tool === 'string'
        ? [{ id: item.id, tool: item.tool, data }] : []
    }).slice(0, 8) : []
    this.set({ ...this.state, turns: this.state.turns.map((turn) => turn === pending
      ? { ...turn, status: 'answered', reply: text, ...(evidence.length ? { evidence } : {}) } : turn) })
  }

  setParameterQueries(enabled: boolean): boolean {
    if (this.state.phase !== 'ready' || !this.state.parameterQueries.supported ||
        this.state.parameterQueries.pending || enabled === this.state.parameterQueries.enabled) return false
    if (Date.now() >= this.run.deadlineMs) { this.end('Agent run ended.'); return false }
    const request = { id: this.nextParameterRequest++, enabled }
    if (!this.send({ type: 'parameter_queries', ...request })) {
      this.end('The parameter query setting could not be sent.', 'transport')
      return false
    }
    this.pendingParameterRequest = request
    this.set({ ...this.state, parameterQueries: { ...this.state.parameterQueries, pending: true, detail: '' } })
    this.parameterTimeout = setTimeout(() => { this.onTimeout('parameter setting'); this.end('The parameter query setting was not confirmed.') }, 5_000)
    return true
  }

  submit(value: string): boolean {
    const text = value.trim()
    if (this.state.phase !== 'ready' || !text || encoder.encode(text).length > maxConversationTextBytes ||
        this.state.turns.some((turn) => turn.status === 'pending')) return false
    if (Date.now() >= this.run.deadlineMs) {
      this.end('Agent run ended.')
      return false
    }
    const live = this.state.live
    const presentation = live && livePresentation(live, false)
    if (presentation && !presentation.canSend) return false
    const id = this.nextTurn++
    const scope = presentation ? { telemetryOnly: presentation.telemetryOnly } : {}
    if (!this.send({ type: 'message', id, text, ...scope })) {
      this.end('The message could not be sent.', 'transport')
      return false
    }
    this.set({ ...this.state, turns: [...this.state.turns.slice(-99), { id, text, status: 'pending' }] })
    this.replyTimeout = setTimeout(() => { this.onTimeout('reply'); this.end('The agent did not reply. Reconnect to chat.') }, this.replyTimeoutMs)
    return true
  }

  private send(message: Record<string, unknown>): boolean {
    if (this.channel?.readyState !== 'open') return false
    try {
      this.channel.send(JSON.stringify(message))
      return true
    } catch { return false }
  }

  end(detail: string, reason?: 'busy' | 'transport'): void {
    if (this.lifetime.signal.aborted) return
    if (detail === 'Agent run ended.' && Date.now() >= this.run.deadlineMs) this.onTimeout('activation')
    this.send({ type: 'close' })
    this.lifetime.abort()
    this.channel?.close()
    clearTimeout(this.connectTimeout)
    clearTimeout(this.runTimeout)
    clearTimeout(this.replyTimeout)
    clearTimeout(this.parameterTimeout)
    clearTimeout(this.liveTimeout)
    this.pendingParameterRequest = undefined
    this.set({ phase: reason === 'busy' ? 'busy' : 'ended', detail, transportLost: reason === 'transport',
      telemetry: false, ...(this.state.live ? { liveEnded: true } : {}),
      turns: this.state.turns.map((turn) => turn.status === 'pending'
      ? { ...turn, status: 'interrupted' } : turn),
      parameterQueries: { supported: false, enabled: false, pending: false, status: 'disabled', detail: '' } })
  }

  private set(state: ConversationState): void {
    this.state = state
    this.update(state)
  }
}
