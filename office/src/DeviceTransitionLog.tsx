import { useEffect } from 'react'
import { useSessionEvents } from './session-events'
import { recordDeviceTransitions, type DeviceTransitionInput } from './device-transition-events'

export function DeviceTransitionLog({ redcon, shadowConnection, mcpTransport, robotState, telemetry }: DeviceTransitionInput) {
  const { transition } = useSessionEvents()
  useEffect(() => {
    recordDeviceTransitions(transition, { redcon, shadowConnection, mcpTransport, robotState, telemetry })
  }, [redcon, shadowConnection, mcpTransport, robotState, telemetry, transition])
  return null
}
