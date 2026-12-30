import { expect, test } from 'bun:test'
import { renderToStaticMarkup } from 'react-dom/server'
import { VirtualQuadLiveView, VirtualQuadMavlinkDiagnostics } from '../../devices/virtual-quad/web/VirtualQuadLiveView'
import DebugPanel from '../src/DebugPanel'
import MavlinkControllerPanel from '../src/MavlinkControllerPanel'

test.each([[false], [true]])('virtual quad keeps Debug and MAVLink on the video with Debug enabled = %s', (debugEnabled) => {
  const markup = renderToStaticMarkup(
    <VirtualQuadLiveView deviceId="virtual-quad-test" actor="operator"
      videoAvailable mavlinkAvailable resolveIdToken={async () => 'token'}
      debugEnabled={debugEnabled} onToggleDebug={() => {}} debugTarget={null} notify={() => {}} />,
  )
  const stage = markup.slice(markup.indexOf('class="status-video-stage"'), markup.indexOf('class="mavlink-controller"'))
  expect(stage).toContain('class="status-video-overlay-side status-video-overlay-side-start"')
  expect(stage).toContain(`aria-label="${debugEnabled ? 'Disable' : 'Enable'} Debug"`)
  expect(stage).toContain(`aria-pressed="${debugEnabled}"`)
  expect(stage).toContain('aria-description="Connecting MAVLink · View only"')
  expect(stage).toContain('aria-label="Take control"')
  expect(stage).toContain('aria-label="On-screen controller"')
  expect(stage).toContain('aria-expanded="false"')
  expect(markup).toContain('class="mavlink-controller" aria-label="Virtual quadcopter controller" hidden=""')
  expect(markup.match(/aria-label="Take control"/g)).toHaveLength(1)
  expect(markup).not.toContain('ArduPilot / MAVLink')
  expect(markup).not.toContain('Waiting for camera')
})

test.each([
  { owner: 'MCP qualification', label: 'Control held by Agent' },
  { owner: 'agent-parameter-query', label: 'Control held by Agent' },
  { owner: 'MCP operator', label: 'Control held by MCP operator' },
  { owner: 'QGroundControl', label: 'Control held by QGroundControl' },
  { owner: null, label: null },
])('shows the MAVLink owner in Debug and the overlay for %j', ({ owner, label }) => {
  const debug = renderToStaticMarkup(
    <VirtualQuadMavlinkDiagnostics status="live" connectionError={null} videoAvailable view={{
      connected: true, heartbeat: true, camera: true, supported: true,
      held: false, owner, mode: 'Guided', armed: false, landed: 1, position: null,
      error: null, pending: null, canAcquire: true, canTakeOff: false, canMove: false, canLand: false,
    }} />,
  )
  const overlay = renderToStaticMarkup(
    <MavlinkControllerPanel vehicleName="Virtual quadcopter" profile="quad" held={false} owner={owner}
      linkStatus="live" canMove={false} renderVideo={(controls) => controls}
      acquire={{ enabled: true, run: async () => {} }}
      release={{ enabled: false, run: () => {} }} sendMotion={() => {}} />,
  )
  expect(debug).toContain(`<p>${label ?? 'No active controller'}</p>`)
  expect(overlay).toContain(`aria-description="MAVLink live · ${label ?? 'View only'}"`)
  expect(overlay).toContain(`data-control-owner="${owner ? 'other' : 'none'}"`)
  expect(overlay).toContain(`aria-label="${owner ? 'Take over control' : 'Take control'}"`)
})

test('shows quad flight telemetry alongside the named shadows in Debug', () => {
  const markup = renderToStaticMarkup(
    <DebugPanel canLoadShadow lastShadowUpdateLabel="09:48:56" lastShadowUpdateTitle="Last shadow update"
      onLoadShadow={() => {}} shadowDocument={undefined} shadowNames={['mavlink']}
      deviceDiagnostics={(
        <VirtualQuadMavlinkDiagnostics status="live" connectionError={null} videoAvailable view={{
          connected: true, heartbeat: true, camera: true, supported: true,
          held: true, owner: 'operator', mode: 'Guided', armed: true, landed: 2,
          position: { latitude: 0, longitude: 0, altitude: 2, heading: 72, speed: 0.5 },
          error: null, pending: null, canAcquire: false, canTakeOff: false, canMove: true, canLand: true,
        }} />
      )} />,
  )
  expect(markup).toContain('class="mavlink-debug-panel" aria-label="Virtual quadcopter ArduPilot debug"')
  expect(markup).toContain('You have control')
  expect(markup).toContain('Armed · Mode Guided')
  expect(markup).toContain('Airborne')
  expect(markup).toContain('Altitude 2.0 m · Heading 72.0° · Speed 0.5 m/s')
  expect(markup.indexOf('ArduPilot / MAVLink')).toBeLessThan(markup.indexOf('MAVLink shadow'))
})
