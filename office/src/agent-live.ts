// The authenticated peer supplies current evidence for each message.
export const liveModels = ['gpt-6-luna', 'gpt-6.3-astra'] as const
export type LiveModel = typeof liveModels[number]
export const liveFeatures = ['live_status_v1'] as const
const videoStates = ['paused', 'waiting', 'sending', 'sampling', 'ready'] as const
const outcomes = ['succeeded', 'model_rejected', 'tool_failed', 'unverified', 'failed', 'interrupted'] as const
const lifetimeMs = 3000

type LiveSample = {
  expiresAt: number
  session: boolean
  sideband: boolean
  mcp: boolean
  telemetry: boolean
  unavailable: boolean
  video: typeof videoStates[number]
  last?: { turn: number; model: LiveModel; outcome: typeof outcomes[number]; ageMs: number }
}
export type LiveConversation = {
  sequence: number
  sample?: LiveSample
}

export function liveReady(live: LiveConversation, now = Date.now()): boolean {
  const s = live.sample
  return !!s && now < s.expiresAt && !s.unavailable && s.session && s.sideband && s.telemetry && s.mcp
}

export function livePresentation(live: LiveConversation, pending: boolean, now = Date.now()) {
  const sample = live.sample && now < live.sample.expiresAt ? live.sample : undefined
  const ready = liveReady(live, now)
  return {
    canSend: ready && !pending,
    video: sample?.session === true && sample.sideband && sample.video === 'ready',
    telemetryOnly: ready && sample?.video !== 'ready',
  }
}

function member<T extends string>(values: readonly T[], value: unknown): value is T {
  return typeof value === 'string' && values.some((item) => item === value)
}
function integer(value: unknown): value is number {
  return typeof value === 'number' && Number.isSafeInteger(value) && value >= 0
}

export function readLiveUpdate(live: LiveConversation, data: Record<string, unknown>, now: number): LiveConversation {
  const { seq, sentAtMs, session, sideband, mcp, telemetry, unavailable, video, turn, model, outcome, ageMs } = data
  if (!integer(seq) || seq <= live.sequence) return live
  const next = { ...live, sequence: seq, sample: undefined }
  // Also bound the age of queued packets delivered after a suspended tab wakes.
  if (!integer(sentAtMs) || sentAtMs > now + lifetimeMs || now - sentAtMs >= lifetimeMs ||
      typeof session !== 'boolean' || typeof sideband !== 'boolean' || typeof mcp !== 'boolean' ||
      typeof telemetry !== 'boolean' || typeof unavailable !== 'boolean' || !member(videoStates, video) ||
      !integer(turn) || (!session && (sideband || video === 'ready' || video === 'sampling'))) return next
  const sample: LiveSample = {
    expiresAt: Math.min(now, sentAtMs) + lifetimeMs, session, sideband, mcp, telemetry, unavailable, video,
  }
  if (turn > 0) {
    if (!member(liveModels, model) || !member(outcomes, outcome) || !integer(ageMs)) return next
    sample.last = { turn, model, outcome, ageMs }
  } else if (outcome !== 'none') return next
  return { ...next, sample }
}
