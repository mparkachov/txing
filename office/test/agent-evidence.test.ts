import { describe, expect, test } from 'bun:test'
import { evidenceSummary } from '../src/agent-evidence'

describe('agent evidence summaries', () => {
  test('labels a text-only vehicle result without inventing unknown fields', () => {
    const data = { availability: 'available' }
    expect(evidenceSummary({ id: 'mcp-1', tool: 'describe_vehicle', data })).toBe('describe vehicle')
    expect(evidenceSummary({ id: 'two', tool: 'describe_vehicle', data: {
      ...data, vehicleTypeName: 'Quadrotor', autopilotName: 'ArduPilot',
    } })).toBe('Vehicle: Quadrotor · autopilot: ArduPilot')
  })

  test('shows the derived armed state alongside the raw heartbeat value', () => {
    const data = { availability: 'available', message: 'HEARTBEAT', field: 'base_mode', values: [{ integer: 65 }], armed: false, ageMs: 891 }
    expect(evidenceSummary({ id: 'one', tool: 'inspect_telemetry', data })).toBe('HEARTBEAT.base_mode: 65 · disarmed · 891 ms old')
    expect(evidenceSummary({ id: 'two', tool: 'inspect_telemetry', data: { ...data, values: [{ integer: 193 }], armed: true } })).toContain(' · armed · ')
    const legacy = { availability: data.availability, message: data.message, field: data.field, values: data.values, ageMs: data.ageMs }
    expect(evidenceSummary({ id: 'old', tool: 'inspect_telemetry', data: legacy })).toBe('HEARTBEAT.base_mode: 65 · 891 ms old')
  })

  test('explains an unqualified position without showing a value', () => {
    expect(evidenceSummary({ id: 'one', tool: 'inspect_telemetry', data: { availability: 'position_unqualified' } }))
      .toBe('Position unavailable: this source has not been qualified for current-position answers.')
  })
})
