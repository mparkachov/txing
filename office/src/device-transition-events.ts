import type { AppNotificationInput, NotificationTone } from './app-notifications'
import type { RobotState, ShadowConnectionState } from './shadow-api'
import type { McpTransportKind } from './mcp-descriptor'
import type { DeviceTelemetry } from './device-adapter'
import type { ShutdownStatus } from './agent-shutdown'

export type DeviceTransitionInput = {
  shutdown?: ShutdownStatus
  redcon: number | null; shadowConnection?: ShadowConnectionState
  mcpTransport?: McpTransportKind | null; robotState?: RobotState | null
  telemetry?: DeviceTelemetry | null
}
type Transition = (topic: string, state: string, message: string, tone?: NotificationTone) => void

export function navigationDeadlineMessage(label: string, deadlineMs: number, validUntilMs?: number): string {
  return validUntilMs !== undefined && validUntilMs < deadlineMs
    ? `${label} verification expired` : `${label} deadline reached`
}

export function inventoryTransitions(previous: readonly string[], current: readonly string[]): AppNotificationInput[] {
  const before = new Set(previous), after = new Set(current)
  return [
    ...[...after].filter((thingId) => !before.has(thingId)).map((thingId): AppNotificationInput => ({
      tone: 'neutral', message: 'Thing added to displayed inventory', dedupeKey: 'inventory:added', objectId: thingId,
    })),
    ...[...before].filter((thingId) => !after.has(thingId)).map((thingId): AppNotificationInput => ({
      tone: 'neutral', message: 'Thing removed from displayed inventory', dedupeKey: 'inventory:removed', objectId: thingId,
    })),
  ]
}

export function recordDeviceTransitions(transition: Transition, { redcon, shutdown, shadowConnection, mcpTransport, robotState, telemetry }: DeviceTransitionInput): void {
  const value = redcon === null ? 'unavailable' : String(redcon)
  if (shutdown) {
    const confirmed = shutdown.state === 'verified'
    transition('redcon', shutdown.state + shutdown.label,
      confirmed ? `REDCON 4 · ${shutdown.label}` : shutdown.label,
      confirmed ? 'success' : shutdown.state === 'pending' ? 'neutral' : 'error')
  } else {
    transition('redcon', value, redcon === null ? 'REDCON unavailable' : `REDCON ${redcon}`)
  }
  if (shadowConnection === undefined) return
  const shadow = shadowConnection === 'connected' ? 'connected' : shadowConnection === 'idle' ? 'idle' : 'unavailable'
  transition('shadow-connection', shadow, shadow === 'connected' ? 'Device connection connected' :
    shadow === 'idle' ? 'Device connection closed' : 'Device connection unavailable', shadow === 'connected' ? 'success' : 'neutral')
  const transport = mcpTransport ?? 'unavailable'
  transition('mcp-transport', transport, mcpTransport ? `MCP transport ${mcpTransport}` : 'MCP transport unavailable')
  const control = !robotState ? 'unknown' : robotState.control.activeHeldByCaller ? 'current' :
    robotState.control.activeControl ? 'other' : 'none'
  transition('mcp-control', control, control === 'current' ? 'MCP control held by this session' : control === 'other' ?
    'MCP control held by another controller' : control === 'none' ? 'MCP control has no active owner' : 'MCP control unavailable')
  const video = robotState?.video.status ?? 'unavailable'
  transition('board-video-status', video, `Board video status ${video}`, video === 'error' ? 'error' : 'neutral')
  if (!telemetry) return
  for (const [topic, label, value, yes, no] of [
    ['board-power', 'Board power', telemetry.reportedBoardPower, 'on', 'off'],
    ['board-network', 'Board network', telemetry.reportedBoardOnline, 'online', 'offline'],
    ['mcu-power', 'MCU power', telemetry.reportedMcuPower, 'on', 'off'],
    ['mcu-network', 'MCU network', telemetry.reportedMcuOnline, 'online', 'offline'],
  ] as const) {
    const state = value === null ? 'unavailable' : value ? yes : no
    transition(topic, state, state === 'unavailable' ? `${label} status unavailable` : `${label} ${state}`)
  }
  const battery = telemetry.reportedBatteryMv === null ? 'unavailable' : 'available'
  transition('battery-observation', battery, `Battery telemetry ${battery}`)
}
