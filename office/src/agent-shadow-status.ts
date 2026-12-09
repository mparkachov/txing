import { useCallback, useSyncExternalStore } from 'react'
import { extractReportedState, extractSparkplugCapabilityAvailability } from './sparkplug-model'

const field = (value: unknown, key: string): unknown =>
  value !== null && typeof value === 'object' && key in value
    ? (value as Record<string, unknown>)[key]
    : undefined

// Follow-ups are rounded to the next minute, and EventBridge Scheduler can
// deliver within that minute. Allow 15 seconds for processing and polling too.
const verificationMaxAgeMs = 135_000

export type AgentCapabilityStatus =
  | { active: true; label: 'running'; activationDeadlineMs: number; expiresAtMs: number }
  | { active: false; label: 'stopped' | 'stopping' | 'expired' | 'error' | 'unavailable' | 'starting'; reason?: string }

export function useAgentCapabilityActive(
  status: AgentCapabilityStatus | undefined, sparkplugShadow: unknown, sparkplugReady: boolean,
): boolean {
  const expiresAtMs = status?.active === true && sparkplugReady &&
    extractSparkplugCapabilityAvailability(sparkplugShadow, 'agent') === true
    ? status.expiresAtMs : null
  const subscribe = useCallback((onExpiry: () => void) => {
    if (expiresAtMs === null || expiresAtMs <= Date.now()) return () => {}
    const timer = window.setTimeout(onExpiry, expiresAtMs - Date.now())
    return () => window.clearTimeout(timer)
  }, [expiresAtMs])
  const isActive = () => expiresAtMs !== null && Date.now() < expiresAtMs
  return useSyncExternalStore(subscribe, isActive, isActive)
}

export function readAgentStatus(shadow: unknown, nowMs: number, sessionId?: string | null): AgentCapabilityStatus {
  const reported = extractReportedState(shadow)
  const lifecycle = field(reported?.lifecycle, 'state')
  if (lifecycle === 'stopped' || lifecycle === 'stopping' || lifecycle === 'expired' || lifecycle === 'error') {
    return { active: false, label: lifecycle }
  }
  const activationId = field(reported?.activation, 'id')
  if (!reported) return { active: false, label: 'unavailable', reason: 'agent shadow unavailable' }
  if (typeof activationId !== 'string' || !activationId)
    return { active: false, label: 'unavailable', reason: 'agent activation missing' }
  if (sessionId !== undefined && activationId !== sessionId)
    return { active: false, label: 'unavailable', reason: 'agent activation does not match the device session' }
  const deadline = field(reported.activation, 'deadline')
  if (typeof deadline !== 'number' || !Number.isSafeInteger(deadline))
    return { active: false, label: 'unavailable', reason: 'agent activation deadline missing or invalid' }
  const activationDeadlineMs = deadline * 1_000
  if (activationDeadlineMs <= nowMs) return { active: false, label: 'expired' }
  if (lifecycle === 'starting') return { active: false, label: 'starting' }
  if (lifecycle !== 'running') return { active: false, label: 'unavailable', reason: 'agent lifecycle unavailable' }

  const runId = field(reported.run, 'id')
  const verifiedAt = field(reported.lifecycle, 'verifiedAt')
  if (typeof runId !== 'string' || !runId)
    return { active: false, label: 'unavailable', reason: 'agent run missing' }
  if (typeof verifiedAt !== 'number' || !Number.isSafeInteger(verifiedAt) || verifiedAt <= 0)
    return { active: false, label: 'unavailable', reason: 'agent verification time missing or invalid' }
  const age = nowMs - verifiedAt * 1000
  if (age < 0) return { active: false, label: 'unavailable', reason: 'agent verification time is in the future' }
  if (age >= verificationMaxAgeMs) return { active: false, label: 'unavailable', reason: 'agent verification expired' }
  return {
    active: true,
    label: 'running',
    activationDeadlineMs,
    expiresAtMs: Math.min(activationDeadlineMs, verifiedAt * 1_000 + verificationMaxAgeMs),
  }
}
