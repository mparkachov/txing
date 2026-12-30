import { extractSparkplugCapabilityAvailability } from '../../../office/src/sparkplug-model'
import type { MavlinkVideoStatus } from '../../../office/src/VideoControlOverlay'

export const quadFrameFreshnessMs = 2_000

// A stalled viewer can have a working signaling socket and a live sender.
// Only decoded frames renew its deadline. Keep the existing negotiation window.
export function quadViewerExpired(now: number, openedAt: number, frameAt: number, failedAt: number | null = null) {
  if (failedAt !== null) return now - failedAt >= (frameAt < openedAt ? 10_000 : 1_000)
  return frameAt < openedAt ? now - openedAt >= 30_000 : now - frameAt >= quadFrameFreshnessMs
}

export function readQuadMediaAvailability(
  fresh: boolean, phase: string | undefined, redcon: number | null, sparkplug: unknown,
) {
  const operational = fresh && phase === 'operational' && redcon === 1
  return {
    mavlink: fresh && (phase === 'starting' || phase === 'operational') &&
      (redcon === 1 || redcon === 2) && extractSparkplugCapabilityAvailability(sparkplug, 'mavlink') === true,
    video: operational && extractSparkplugCapabilityAvailability(sparkplug, 'video') === true,
  }
}

export function readQuadMavlinkStatus(
  view: { heartbeat: boolean; connected: boolean } | null, connectionError: string | null,
): MavlinkVideoStatus {
  if (view?.heartbeat) return 'live'
  if (view?.connected) return 'waiting for heartbeat'
  return connectionError ? 'reconnecting' : 'connecting'
}
