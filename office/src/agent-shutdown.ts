import {
  extractReportedState,
  extractReportedRedcon,
  extractSparkplugCapabilityAvailability,
  extractSparkplugMessageType,
  extractSparkplugPayloadTimestamp,
} from './sparkplug-model'

export type ShutdownStatus = {
  state: 'pending' | 'delayed' | 'unverified' | 'verified'
  label: string
}

// Session adapters supply the outcome of their own workload checks. Absence
// means a physical device. A missing simulator read must fail closed.
export type SimulationShutdown = {
  stopped: boolean
  lastSessionId: string | null
}

const record = (value: unknown): Record<string, unknown> | undefined =>
  value !== null && typeof value === 'object' && !Array.isArray(value)
    ? value as Record<string, unknown> : undefined

const positive = (value: unknown): value is number =>
  typeof value === 'number' && Number.isSafeInteger(value) && value > 0
const identity = (value: unknown): value is string =>
  typeof value === 'string' && /^[a-zA-Z0-9_.:-]{1,128}$/.test(value)

const unverified: ShutdownStatus = { state: 'unverified', label: 'Shutdown unverified' }
const pending: ShutdownStatus = { state: 'pending', label: 'Shutting down' }
const delayed: ShutdownStatus = { state: 'delayed', label: 'Shutdown delayed' }
export const agentShadowPollIntervalMs = 5_000

// Only the presentation of sleep depends on compute. Never feed this result
// back into device command routing, capability withdrawal or agent authority.
export function readShutdown(
  redcon: number | null, hasAgent: boolean, sparkplug: unknown, agent: unknown,
  now: number, simulation?: SimulationShutdown | null,
): ShutdownStatus | undefined {
  if (!hasAgent || redcon !== 4) return
  const projected = record(record(sparkplug)?.namedShadows)?.sparkplug ?? sparkplug
  const timestamp = extractSparkplugPayloadTimestamp(projected)
  const version = record(projected)?.version
  const type = extractSparkplugMessageType(projected)
  if ((type !== 'DBIRTH' && type !== 'DDATA') || !positive(timestamp) || !positive(version) ||
      extractReportedRedcon(projected) !== 4 || !positive(now) ||
      extractSparkplugCapabilityAvailability(projected, 'sparkplug') !== true ||
      extractSparkplugCapabilityAvailability(projected, 'agent') !== false ||
      (simulation !== undefined && !simulation?.stopped)) return unverified

  const reported = extractReportedState(agent)
  const controller = record(reported?.controller)
  const lifecycle = record(reported?.lifecycle)?.state
  if (!controller || !reported || reported.lastError != null || controller.unverifiedSince !== 0 ||
      controller.observed !== true) return unverified
  const nowSeconds = Math.floor(now / 1000)
  const requested = controller.stopRequestedAt
  const observed = record(extractReportedState(projected)?.projection)?.observedAt
  if (requested != null && (!positive(requested) || requested > nowSeconds)) return unverified
  if (reported.run != null || controller.pendingCleanup != null) {
    if (positive(requested) && nowSeconds - requested >= 120) return delayed
    if (controller.pendingCleanup != null || !identity(record(reported.run)?.microvmId)) return unverified
    if (lifecycle === 'stopping' && positive(requested)) return { state: 'pending', label: 'Agent terminating' }
    // The device can report sleep before the controller receives the change.
    if (!positive(observed) || (lifecycle !== 'running' && lifecycle !== 'starting')) return unverified
    return now - observed >= 120_000 ? delayed : pending
  }

  // The quad can finish its agent at REDCON 3. Allow one poll for the
  // controller to observe the new 4 before reporting a verification error.
  // During that gap the previous receipt cannot confirm this sleep.
  if (lifecycle === 'stopped' && positive(observed) && Math.abs(now - observed) <= agentShadowPollIntervalMs &&
      positive(controller.projectionVersion) && controller.projectionVersion < version &&
      positive(controller.sourceTimestampMs) && controller.sourceTimestampMs < timestamp) return pending
  if (lifecycle !== 'stopped' || reported.endpoint != null || reported.runtime != null ||
      controller.runActivationId != null || controller.runPhase != null || controller.launchRequest != null ||
      requested != null || controller.active !== false ||
      !positive(controller.inactiveObservedAt) || controller.inactiveObservedAt > nowSeconds ||
      controller.sourceTimestampMs !== timestamp || controller.projectionVersion !== version) return unverified

  const activation = record(reported.activation)
  if (reported.activation == null && controller.lastRunId == null && reported.lastShutdown == null)
    return { state: 'verified', label: 'No agent launched' }

  const proof = record(reported.lastShutdown)
  if (!proof || !identity(activation?.id) || proof.activationId !== activation.id ||
      (simulation && simulation.lastSessionId !== activation.id) ||
      !identity(proof.runId) || proof.runId !== controller.lastRunId ||
      !positive(activation.startedAt) || !positive(activation.deadline) ||
      activation.deadline <= activation.startedAt || !positive(proof.verifiedAt) ||
      proof.verifiedAt < activation.startedAt || proof.verifiedAt > nowSeconds ||
      (proof.requestedAt != null && (!positive(proof.requestedAt) ||
        proof.requestedAt < activation.startedAt || proof.requestedAt > proof.verifiedAt))) return unverified

  if (proof.outcome === 'absence_verified' && proof.reason === 'hosting_cutoff' &&
      proof.microvmId == null && proof.terminatedAtMs == null)
    return { state: 'verified', label: 'No remaining agent compute' }
  if (proof.outcome !== 'terminated' || !identity(proof.microvmId) || typeof proof.reason !== 'string' ||
      !['device_inactive', 'activation_expired', 'activation_replaced', 'controller_stop', 'host_terminated']
        .includes(proof.reason)) return unverified
  const at = proof.terminatedAtMs
  if (at == null) return { state: 'verified', label: 'Agent termination verified' }
  if (!positive(at) || at > now || at < activation.startedAt * 1000 || at >= (proof.verifiedAt + 1) * 1000)
    return unverified
  const duration = positive(proof.requestedAt) && at >= proof.requestedAt * 1000
    ? ' · about ' + Math.round(at / 1000 - proof.requestedAt) + ' s from stop request' : ''
  return { state: 'verified', label: 'Agent terminated at ' + new Date(at).toISOString() + duration }
}

export function displayRedcon(redcon: number | null, shutdown?: ShutdownStatus): number | null {
  return shutdown && shutdown.state !== 'verified' ? null : redcon
}
