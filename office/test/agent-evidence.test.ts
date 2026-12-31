import { describe, expect, test } from 'bun:test'
import { createElement } from 'react'
import { renderToStaticMarkup } from 'react-dom/server'
import { AgentReply } from '../src/AgentChat'
import { evidenceSummary } from '../src/agent-evidence'

describe('agent evidence summaries', () => {
  test('a successful call with no details adds no label or placeholder', () => {
    for (const tool of ['describe_vehicle', 'get_param', 'inspect_telemetry', 'read_parameter', 'search_parameters']) {
      expect(evidenceSummary({ id: 'mcp-1', tool, data: { availability: 'available' } })).toBeNull()
    }
  })

  test('keeps structured vehicle details and an explicitly empty parameter search', () => {
    expect(evidenceSummary({ id: 'two', tool: 'describe_vehicle', data: {
      availability: 'available', vehicleTypeName: 'Quadrotor', autopilotName: 'ArduPilot',
    } })).toBe('Vehicle: Quadrotor · autopilot: ArduPilot')
    expect(evidenceSummary({ id: 'three', tool: 'search_parameters', data: {
      availability: 'available', matches: [], complete: true,
    } })).toBe('Parameter search: 0 matches')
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

describe('agent reply presentation', () => {
  test('keeps the complete RTL transcript without repeating tool names or rendering an empty list', () => {
    const reply = 'set_mode — mode changed to RTL\n[state: alt -0.1 m, RTL, disarmed]\nget_status — disarmed, mode RTL'
    const evidence = ['set_mode', 'get_status'].map((tool, i) => ({
      id: `mcp-${i + 1}`, tool, data: { availability: 'available' },
    }))
    const markup = renderToStaticMarkup(createElement(AgentReply, { reply, evidence }))
    expect(markup).toContain(reply)
    expect(markup).not.toContain('set mode')
    expect(markup).not.toContain('get status')
    expect(markup).not.toContain('<ul')
  })

  test('omits the standalone get status label on a conversational answer', () => {
    const reply = 'The rover is disarmed. Mode is MANUAL.'
    const evidence = [{ id: 'get_status', tool: 'get_status', data: { availability: 'available', armed: false, mode: 'MANUAL' } }]
    const markup = renderToStaticMarkup(createElement(AgentReply, { reply, evidence }))
    expect(markup).toBe(renderToStaticMarkup(createElement(AgentReply, { reply })))
    expect(markup).toContain(reply)
  })

  test('keeps useful details and warnings in order alongside a tool with no extra details', () => {
    const evidence = [
      { id: 'one', tool: 'read_parameter', data: { availability: 'available', name: 'FENCE_ENABLE', number: 0 } },
      { id: 'two', tool: 'check_armable', data: { availability: 'available' } },
      { id: 'three', tool: 'get_status', data: { availability: 'unavailable' } },
    ]
    const markup = renderToStaticMarkup(createElement(AgentReply, { reply: 'Partial results.', evidence }))
    expect(markup).toContain('aria-label="Evidence"')
    expect(markup).toContain('FENCE_ENABLE: 0')
    expect(markup).not.toContain('check armable')
    expect(markup).toContain('get status: unavailable')
    expect(markup.indexOf('FENCE_ENABLE')).toBeLessThan(markup.indexOf('get status'))
  })
})
