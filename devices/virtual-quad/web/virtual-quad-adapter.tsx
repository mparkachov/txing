import { useState } from 'react'
import type { DeviceSessionProps, SessionDeviceWebAdapter } from '../../../office/src/device-adapter'
import { readAgentStatus } from '../../../office/src/agent-shadow-status'
import type { CapabilityTransitions } from '../../../office/src/capability-state'
import {
  extractReportedRedcon, extractSparkplugCapabilityAvailability, hasLiveSparkplugDeviceProjection,
} from '../../../office/src/sparkplug-model'
import { VirtualQuadLiveView, VirtualQuadMavlinkDiagnostics } from './VirtualQuadLiveView'
import { readQuadMediaAvailability } from './virtual-quad-media-status'
import { useVirtualQuadRedcon } from './virtual-quad-redcon'
import {
  isVirtualQuadProjectionFresh,
  matchesVirtualQuadSession,
  readVirtualQuadNavigationTimeout,
  readVirtualQuadSession,
  useVirtualQuadSession,
  virtualQuadProjectedSession,
} from './virtual-quad-session'

function capabilityTransitions(
  target: DeviceSessionProps['target'], session: ReturnType<typeof readVirtualQuadSession>, sparkplug: unknown, now: number,
): CapabilityTransitions | undefined {
  // Before the first heartbeat and after Stop, the lifecycle can be current
  // even though the simulator has no live availability window.
  if (!session || (session.phase !== 'starting' && session.phase !== 'stopping') ||
      !matchesVirtualQuadSession(target, session, sparkplug)) return
  const deadline = session.phase === 'starting' ? session.startupDeadlineMs : session.shutdownDeadlineMs
  if (deadline === null) return
  const expiresAtMs = Math.min(deadline, session.availabilityExpiresAtMs ?? deadline)
  if (now < expiresAtMs) return { simulation: { label: session.phase, expiresAtMs } }
}

function shutdownStatus(
  target: DeviceSessionProps['target'], session: ReturnType<typeof readVirtualQuadSession>, sparkplug: unknown,
) {
  const lastSessionId = session?.lastSessionId ?? null
  return {
    stopped: session?.phase === 'stopped' && hasLiveSparkplugDeviceProjection(sparkplug, target) &&
      extractSparkplugCapabilityAvailability(sparkplug, 'simulation') === false &&
      lastSessionId === virtualQuadProjectedSession(sparkplug),
    lastSessionId,
  }
}

function displayRedcon(redcon: number | null, fresh: boolean) {
  return redcon !== null && redcon < 3 && !fresh ? 3 : redcon
}

function VirtualQuadDeviceView({
  target, actor, sparkplug, agentShadow, resolveIdToken, debugEnabled, onToggleDebug, notify, log, children,
}: DeviceSessionProps) {
  const view = useVirtualQuadSession(target, resolveIdToken)
  const [debugTarget, setDebugTarget] = useState<HTMLDivElement | null>(null)
  const { session, fresh, now } = view
  const commands = useVirtualQuadRedcon(target, view, resolveIdToken, notify, log)
  const sessionId = session?.sessionId ?? null

  const projection = view.sparkplug ?? sparkplug
  const redcon = extractReportedRedcon(projection)
  const media = readQuadMediaAvailability(fresh, session?.phase, redcon, view.sparkplug)
  const hasMedia = sessionId !== null && (media.mavlink || media.video)
  return children({
    sparkplug: projection,
    redcon: displayRedcon(redcon, fresh),
    capabilityTransitions: capabilityTransitions(target, session, view.sparkplug, now),
    simulationShutdown: shutdownStatus(target, session, view.sparkplug),
    targetRedcon: commands.pendingRedcon,
    canStart: commands.canStart,
    canStop: commands.canStop,
    selectRedcon: commands.select,
    navigationTimeout: readVirtualQuadNavigationTimeout(session),
    agentStatus: readAgentStatus(agentShadow, now, fresh ? sessionId : null),
    conversationActivationId: media.mavlink && extractSparkplugCapabilityAvailability(view.sparkplug, 'agent') === true
      ? sessionId : null,
    simulationExpiresAtMs: fresh ? session?.availabilityExpiresAtMs ?? null : null,
    debugDiagnostics: hasMedia ? <div ref={setDebugTarget} /> : (
      <VirtualQuadMavlinkDiagnostics status="inactive" connectionError={null} view={null} videoAvailable={false} />
    ),
    content: hasMedia ? (
      <VirtualQuadLiveView
        key={sessionId}
        deviceId={target.deviceId}
        actor={actor}
        videoAvailable={media.video}
        mavlinkAvailable={media.mavlink}
        resolveIdToken={resolveIdToken}
        debugEnabled={debugEnabled}
        onToggleDebug={onToggleDebug}
        debugTarget={debugTarget}
        notify={notify}
      />
    ) : <></>,
  })
}

const virtualQuadAdapter: SessionDeviceWebAdapter = {
  type: 'virtual-quad',
  displayName: 'Virtual Quadcopter',
  View: VirtualQuadDeviceView,
  catalogShadows: ['simulation'],
  readCatalogStatus: (target, { sparkplug, agent, simulation }, now) => {
    const session = readVirtualQuadSession(simulation)
    const fresh = isVirtualQuadProjectionFresh(target, session, sparkplug, now)
    const redcon = extractReportedRedcon(sparkplug)
    return {
      redcon: displayRedcon(redcon, fresh),
      capabilityTransitions: capabilityTransitions(target, session, sparkplug, now),
      simulationShutdown: shutdownStatus(target, session, sparkplug),
      agentStatus: readAgentStatus(agent, now, fresh ? session?.sessionId ?? null : null),
      simulationExpiresAtMs: fresh ? session?.availabilityExpiresAtMs ?? null : null,
    }
  },
}

export default virtualQuadAdapter
