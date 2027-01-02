import { useEffect, useState } from 'react'
import { getThingNamedShadow } from '../../../office/src/catalog-api'
import type { DeviceCommandTarget, DeviceNavigationTimeout } from '../../../office/src/device-adapter'
import {
  extractReportedRedcon,
  extractReportedState,
  extractSparkplugCapabilityAvailability,
  extractSparkplugMetrics,
  extractSparkplugPayloadTimestamp,
  extractSparkplugRedconCommandStatus,
  hasLiveSparkplugDeviceProjection,
} from '../../../office/src/sparkplug-model'

export type QuadTarget = DeviceCommandTarget

const phases = ['stopped', 'starting', 'operational', 'stopping', 'failed'] as const
type Phase = typeof phases[number]

type Session = {
  phase: Phase
  terminalRevision: number
  sessionId: string | null
  lastSessionId: string | null
  lastOutcome: string | null
  lastReason: string | null
  availabilityWatermarkMs: number | null
  availabilityExpiresAtMs: number | null
  runMavlink: boolean
  runVideo: boolean | null
  startupDeadlineMs: number | null
  flightDeadlineMs: number | null
  shutdownDeadlineMs: number | null
  hardDeadlineMs: number | null
}

const integer = (value: unknown): number | null =>
  typeof value === 'number' && Number.isSafeInteger(value) && value >= 0 ? value : null

const text = (value: unknown): string | null =>
  typeof value === 'string' && value !== '' ? value : null

export const readVirtualQuadSession = (shadow: unknown): Session | null => {
  const reported = extractReportedState(shadow)
  const phase = phases.find((value) => value === reported?.phase)
  const terminalRevision = integer(reported?.terminalRevision)
  if (!reported || !phase || terminalRevision === null) return null
  const sessionId = text(reported.sessionId)
  const run = reported.run && typeof reported.run === 'object' ? reported.run as Record<string, unknown> : null
  const terminal = phase === 'stopped' || phase === 'failed'
  if (terminal ? reported.sessionId != null || reported.run != null : sessionId === null) return null
  return {
    phase, terminalRevision, sessionId, lastSessionId: text(reported.lastSessionId),
    lastOutcome: text(reported.lastOutcome),
    lastReason: text(reported.lastReason),
    availabilityWatermarkMs: integer(reported.availabilityWatermarkMs),
    availabilityExpiresAtMs: integer(reported.availabilityExpiresAtMs),
    runMavlink: run?.simulation === true && run.mavlink === true,
    runVideo: typeof run?.video === 'boolean' ? run.video : null,
    startupDeadlineMs: integer(reported.startupDeadlineMs),
    flightDeadlineMs: integer(reported.flightDeadlineMs),
    shutdownDeadlineMs: integer(reported.shutdownDeadlineMs),
    hardDeadlineMs: integer(run?.hardDeadlineMs),
  }
}

const navigationTimeouts = {
  starting: { deadlineField: 'startupDeadlineMs', label: 'Simulator startup time remaining' },
  operational: { deadlineField: 'flightDeadlineMs', label: 'Flight time remaining' },
  stopping: { deadlineField: 'shutdownDeadlineMs', label: 'Simulator shutdown time remaining' },
} as const

export function readVirtualQuadNavigationTimeout(session: Session | null): DeviceNavigationTimeout | null {
  if (!session || session.phase === 'stopped' || session.phase === 'failed') return null
  const { deadlineField, label } = navigationTimeouts[session.phase]
  const deadlineMs = session[deadlineField]
  return deadlineMs === null ? null : { deadlineMs, label }
}

export const virtualQuadProjectedSession = (sparkplug: unknown): string | null => {
  const data = extractSparkplugMetrics(sparkplug)?.virtualQuad
  return data && typeof data === 'object' && 'sessionId' in data ? text(data.sessionId) : null
}

const sessionTimestamp = (target: QuadTarget, sessionId: string | null, sparkplug: unknown) =>
  sessionId !== null && virtualQuadProjectedSession(sparkplug) === sessionId &&
    hasLiveSparkplugDeviceProjection(sparkplug, target) ? extractSparkplugPayloadTimestamp(sparkplug) : null

export const isVirtualQuadProjectionFresh = (
  target: QuadTarget,
  session: Session | null,
  sparkplug: unknown,
  now: number,
): boolean => {
  if (!session || (session.phase !== 'starting' && session.phase !== 'operational')) return false
  const timestamp = sessionTimestamp(target, session.sessionId, sparkplug)
  return session.availabilityExpiresAtMs !== null && now < session.availabilityExpiresAtMs &&
    session.availabilityWatermarkMs !== null && timestamp !== null && timestamp >= session.availabilityWatermarkMs
}

// Same upper bounds as HealthLimit and CleanupLimit in lambda/internal/session/state.go.
const healthLimitMs = 15_000
const cleanupLimitMs = 30_000

// Lifecycle writes and their Sparkplug projections arrive separately. An
// accepted command for this same session can still describe a transition
// across the gap. It never satisfies the readiness watermark above.
export function readVirtualQuadTransition(
  target: QuadTarget, session: Session | null, sparkplug: unknown, now: number,
) {
  if (!session || session.phase === 'failed' || session.availabilityWatermarkMs === null) return
  const sessionId = session.phase === 'stopped' ? session.lastSessionId : session.sessionId
  const timestamp = sessionTimestamp(target, sessionId, sparkplug)
  if (!sessionId || timestamp === null) return

  const receipt = extractSparkplugRedconCommandStatus(sparkplug)
  const commandId = text(extractSparkplugMetrics(sparkplug)?.redconCommandId)
  const live = extractSparkplugCapabilityAvailability(sparkplug, 'sparkplug') === true
  const behind = timestamp < session.availabilityWatermarkMs
  const stopAccepted = live && commandId && receipt?.targetRedcon === 4 && receipt.status === 'accepted' &&
    extractReportedRedcon(sparkplug) === 3 && extractSparkplugCapabilityAvailability(sparkplug, 'simulation') === false
  if (stopAccepted && session.phase !== 'stopping') {
    // Either Stop arrived first or the final simulator write arrived first.
    if (behind !== (session.phase === 'stopped') || timestamp > now) return
    const expiresAtMs = Math.min(timestamp + cleanupLimitMs, session.shutdownDeadlineMs ?? Infinity)
    if (now < expiresAtMs) return { sessionId, label: 'stopping', expiresAtMs }
    return
  }
  if (session.phase === 'stopped') return

  if (behind) {
    if (!live || receipt?.targetRedcon !== 1 || commandId !== sessionId ||
        (receipt.status !== 'accepted' && !(session.phase === 'stopping' && receipt.status === 'succeeded'))) return
  } else if (session.phase === 'operational') return
  const stopping = session.phase === 'stopping'
  const deadline = stopping ? session.shutdownDeadlineMs : session.startupDeadlineMs
  if (deadline === null) return
  const expiresAtMs = Math.min(deadline, session.availabilityExpiresAtMs ?? deadline,
    behind ? timestamp + healthLimitMs : deadline)
  if (now < expiresAtMs) return { sessionId, label: stopping ? 'stopping' : 'starting', expiresAtMs }
}

type Snapshot = {
  target: QuadTarget
  session: Session | null
  sparkplug: unknown
}

const telemetryOnly = (sparkplug: unknown) =>
  extractReportedRedcon(sparkplug) === 2 &&
  extractSparkplugCapabilityAvailability(sparkplug, 'sparkplug') === true &&
  extractSparkplugCapabilityAvailability(sparkplug, 'simulation') === true &&
  extractSparkplugCapabilityAvailability(sparkplug, 'mavlink') === true &&
  extractSparkplugCapabilityAvailability(sparkplug, 'agent') === true &&
  extractSparkplugCapabilityAvailability(sparkplug, 'video') === false

// The simulator commits readiness before the corresponding Sparkplug update.
// Only re-read a video upgrade when both reports still support the existing
// telemetry session. Neither the old projection nor the new run enables video.
function videoUpgradeRecheckDeadline(previous: Snapshot | null, next: Snapshot, now: number) {
  const before = previous?.session
  const after = next.session
  if (!previous || previous.target !== next.target || !before?.runMavlink || before.runVideo !== false ||
    !after?.runMavlink || after.runVideo !== true || after.phase !== 'operational' ||
    before.sessionId !== after.sessionId || before.terminalRevision !== after.terminalRevision ||
    before.availabilityExpiresAtMs === null || after.availabilityExpiresAtMs === null ||
    after.availabilityExpiresAtMs <= now || after.availabilityWatermarkMs === null) return null

  const timestamp = extractSparkplugPayloadTimestamp(next.sparkplug)
  if (timestamp === null || timestamp >= after.availabilityWatermarkMs ||
    timestamp < (extractSparkplugPayloadTimestamp(previous.sparkplug) ?? 0) ||
    !telemetryOnly(previous.sparkplug) || !telemetryOnly(next.sparkplug) ||
    !isVirtualQuadProjectionFresh(next.target, before, previous.sparkplug, now) ||
    !isVirtualQuadProjectionFresh(next.target, before, next.sparkplug, now)) return null
  return Math.min(now + 1_000, before.availabilityExpiresAtMs, after.availabilityExpiresAtMs)
}

export async function resolveVirtualQuadSnapshot(
  previous: Snapshot | null, candidate: Snapshot, readAgain: () => Promise<Snapshot | null>,
): Promise<Snapshot> {
  const now = Date.now()
  const deadline = videoUpgradeRecheckDeadline(previous, candidate, now)
  const delayMs = 350
  if (deadline === null || deadline - now <= delayMs) return candidate

  // Give the projection a chance to catch up, bounded by one poll and both
  // original expiries. An unresolved pair goes through the normal stale path.
  await new Promise<void>((resolve) => setTimeout(resolve, delayMs))
  const remaining = deadline - Date.now()
  if (remaining <= 0) return candidate
  let timeout: ReturnType<typeof setTimeout> | undefined
  try {
    const checked = await Promise.race([
      readAgain(),
      new Promise<null>((resolve) => { timeout = setTimeout(() => resolve(null), remaining) }),
    ])
    const received = Date.now()
    if (!checked || received >= deadline) return candidate
    // Surface Stop, missing reports and session changes immediately. Only
    // fence a regressed pair that could otherwise restore stale readiness.
    if (checked.session?.sessionId === candidate.session?.sessionId &&
      isVirtualQuadProjectionFresh(checked.target, checked.session, checked.sparkplug, received) &&
      (checked.session?.availabilityWatermarkMs ?? 0) < (candidate.session?.availabilityWatermarkMs ?? 0)) return candidate
    return checked
  } finally {
    clearTimeout(timeout)
  }
}

export const useVirtualQuadSession = (
  target: QuadTarget | null,
  resolveIdToken: () => Promise<string>,
) => {
  const [snapshot, setSnapshot] = useState<Snapshot | null>(null)
  const [now, setNow] = useState(Date.now)

  useEffect(() => {
    if (!target) return
    let cancelled = false
    let nextPoll: number | undefined
    let previous: Snapshot | null = null
    const readPair = async (): Promise<Snapshot> => {
      const [simulation, sparkplug] = await Promise.allSettled([
        getThingNamedShadow(resolveIdToken, target.deviceId, 'simulation'),
        getThingNamedShadow(resolveIdToken, target.deviceId, 'sparkplug'),
      ])
      return {
        target,
        session: simulation.status === 'fulfilled' ? readVirtualQuadSession(simulation.value) : null,
        sparkplug: sparkplug.status === 'fulfilled' ? sparkplug.value : null,
      }
    }
    const refresh = async () => {
      const candidate = await readPair()
      if (cancelled) return
      const next = await resolveVirtualQuadSnapshot(previous, candidate, async () => cancelled ? null : readPair())
      if (cancelled) return
      previous = next
      setSnapshot(next)
      setNow(Date.now())
      nextPoll = window.setTimeout(() => { void refresh() }, 1_000)
    }
    void refresh()
    const lifecycleClock = window.setInterval(() => setNow(Date.now()), 1_000)
    return () => {
      cancelled = true
      window.clearTimeout(nextPoll)
      window.clearInterval(lifecycleClock)
    }
  }, [target, resolveIdToken])

  const current = target && snapshot?.target === target ? snapshot : null
  const expiresAt = current?.session?.availabilityExpiresAtMs
  useEffect(() => {
    if (!expiresAt || expiresAt <= Date.now()) return
    const timer = window.setTimeout(() => setNow(Date.now()), expiresAt - Date.now())
    return () => window.clearTimeout(timer)
  }, [expiresAt])
  return {
    session: current?.session ?? null,
    sparkplug: current?.sparkplug ?? null,
    fresh: current ? isVirtualQuadProjectionFresh(current.target, current.session, current.sparkplug, now) : false,
    now,
  }
}
