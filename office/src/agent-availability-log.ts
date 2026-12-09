import type { AppNotificationInput } from './app-notifications'
import type { AgentCapabilityStatus } from './agent-shadow-status'
import { extractSparkplugCapabilityAvailability } from './sparkplug-model'

export type AgentShadowReadStatus = 'loading' | 'ready' | 'missing' | 'error'
export type AgentAvailability = { thingId: string; active: boolean; reason?: string }

export function agentUnavailableReason(
  status: AgentCapabilityStatus, shadowStatus: AgentShadowReadStatus,
  sparkplugShadow: unknown, sparkplugReady: boolean, now: number,
): string {
  if (shadowStatus === 'error') return 'agent shadow read failed'
  if (shadowStatus === 'missing') return 'agent shadow missing'
  if (shadowStatus === 'loading') return 'agent shadow loading'
  if (!sparkplugReady) return 'device readiness unavailable'
  const capability = extractSparkplugCapabilityAvailability(sparkplugShadow, 'agent')
  if (capability === null) return 'device agent capability not reported'
  if (!capability) return 'device agent capability inactive'
  if (!status.active) return status.reason ?? (status.label === 'unavailable' ? 'agent status unavailable' : `agent ${status.label}`)
  return status.activationDeadlineMs <= now ? 'agent activation expired' : 'agent verification expired'
}

export function agentAvailabilityTransition(
  previous: AgentAvailability | null,
  current: AgentAvailability,
  status: AgentCapabilityStatus,
  shadowStatus: AgentShadowReadStatus,
  sparkplugShadow: unknown,
  sparkplugReady: boolean,
  now: number,
): AppNotificationInput | null {
  if (!previous || previous.thingId !== current.thingId ||
      (previous.active === current.active && (current.active || previous.reason === current.reason))) return null
  if (current.active) return {
    tone: 'success', message: 'Agent available', dedupeKey: 'agent-availability:available', objectId: current.thingId,
  }

  const reason = current.reason ?? agentUnavailableReason(status, shadowStatus, sparkplugShadow, sparkplugReady, now)
  return {
    tone: 'neutral', message: `Agent unavailable · ${reason}`,
    dedupeKey: 'agent-availability:unavailable', objectId: current.thingId,
  }
}
