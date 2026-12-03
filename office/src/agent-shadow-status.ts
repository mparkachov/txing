import { extractReportedState } from './sparkplug-model'

const field = (value: unknown, key: string): unknown =>
  value !== null && typeof value === 'object' && key in value
    ? (value as Record<string, unknown>)[key]
    : undefined

// The agent controller refreshes verification on the one-minute repair pass.
const verificationMaxAgeMs = 75_000

export type AgentCapabilityStatus =
  | { active: true; label: 'running'; expiresAtMs: number }
  | { active: false; label: 'stopped' | 'stopping' | 'expired' | 'error' | 'unavailable' | 'starting' }

export function readAgentStatus(shadow: unknown, nowMs: number, sessionId?: string | null): AgentCapabilityStatus {
  const reported = extractReportedState(shadow)
  const lifecycle = field(reported?.lifecycle, 'state')
  if (lifecycle === 'stopped' || lifecycle === 'stopping' || lifecycle === 'expired' || lifecycle === 'error') {
    return { active: false, label: lifecycle }
  }
  const activationId = field(reported?.activation, 'id')
  if (!reported || typeof activationId !== 'string' || !activationId ||
    (sessionId !== undefined && activationId !== sessionId)) return { active: false, label: 'unavailable' }
  const deadline = field(reported.activation, 'deadline')
  if (typeof deadline !== 'number' || !Number.isSafeInteger(deadline)) return { active: false, label: 'unavailable' }
  if (deadline * 1000 <= nowMs) return { active: false, label: 'expired' }
  if (lifecycle === 'starting') return { active: false, label: 'starting' }
  if (lifecycle !== 'running') return { active: false, label: 'unavailable' }

  const runId = field(reported.run, 'id')
  const verifiedAt = field(reported.lifecycle, 'verifiedAt')
  if (typeof runId !== 'string' || !runId ||
    typeof verifiedAt !== 'number' || !Number.isSafeInteger(verifiedAt) || verifiedAt <= 0) {
    return { active: false, label: 'unavailable' }
  }
  const age = nowMs - verifiedAt * 1000
  if (age < 0 || age >= verificationMaxAgeMs) return { active: false, label: 'unavailable' }
  return { active: true, label: 'running', expiresAtMs: Math.min(deadline * 1000, verifiedAt * 1000 + verificationMaxAgeMs) }
}
