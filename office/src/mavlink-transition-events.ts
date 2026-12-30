import type { NotificationTone } from './app-notifications'
import { isMavlinkAgentActor } from './mavlink-control-label'
import type { MavlinkVideoStatus } from './VideoControlOverlay'

type Transition = (topic: string, state: string, message: string, tone?: NotificationTone) => void
export type MavlinkTransitionInput = {
  linkStatus: MavlinkVideoStatus; linkDetail?: string | null; held: boolean; owner?: string | null
  armed?: boolean | null; mode?: string | null; gamepadStatus: string
}

export function recordMavlinkTransitions(transition: Transition, input: MavlinkTransitionInput): void {
  const { linkStatus, linkDetail, held, owner, armed, mode, gamepadStatus } = input
  const state = linkStatus === 'live' ? 'live' : linkStatus === 'waiting for heartbeat' ? 'heartbeat' :
    linkStatus === 'inactive' ? 'unavailable' : 'connecting'
  const message = state === 'live' ? 'MAVLink live' : state === 'heartbeat' ? 'MAVLink waiting for heartbeat' :
    state === 'connecting' ? 'MAVLink connecting or reconnecting' : 'MAVLink unavailable'
  transition('mavlink-link', state, message, state === 'live' ? 'success' : 'neutral')
  const timeout = linkDetail === 'No telemetry received' ? 'telemetry' :
    linkDetail?.toLowerCase().includes('timed out') ? 'connection' : 'none'
  transition('mavlink-timeout', timeout, timeout === 'telemetry' ? 'MAVLink telemetry timed out' :
    timeout === 'connection' ? 'MAVLink connection timed out' : 'MAVLink timeout no longer reported', timeout === 'none' ? 'neutral' : 'error')
  const control = linkStatus !== 'live' && linkStatus !== 'waiting for heartbeat' ? 'unknown' :
    held ? 'current' : !owner ? 'none' : isMavlinkAgentActor(owner) ? 'agent' : 'other'
  transition('mavlink-control', control, {
    current: 'MAVLink control held by this session',
    agent: 'MAVLink control held by Agent',
    other: 'MAVLink control held by another controller',
    none: 'MAVLink control has no active owner',
    unknown: 'MAVLink control unavailable',
  }[control])
  const armState = armed === true ? 'armed' : armed === false ? 'disarmed' : 'unknown'
  transition('mavlink-armed', armState, armState === 'unknown' ? 'Vehicle armed state unavailable' : `Vehicle ${armState}`)
  const safeMode = mode && /^[A-Za-z0-9 _-]{1,32}$/.test(mode) ? mode : 'unavailable'
  transition('mavlink-mode', safeMode, safeMode === 'unavailable' ? 'Vehicle mode unavailable' : `Vehicle mode ${safeMode}`)
  const gamepad = gamepadStatus === 'Gamepad connected' ? 'connected' :
    gamepadStatus === 'Controller mapping unsupported' ? 'unsupported' :
      gamepadStatus === 'Gamepad unavailable in this browser' ? 'unavailable' : 'disconnected'
  const gamepadMessage = gamepad === 'connected' ? 'Gamepad connected' : gamepad === 'unsupported' ?
    'Gamepad mapping unsupported' : gamepad === 'unavailable' ? 'Gamepad unavailable' : 'Gamepad disconnected'
  transition('gamepad', gamepad, gamepadMessage, gamepad === 'connected' ? 'success' : 'neutral')
}
