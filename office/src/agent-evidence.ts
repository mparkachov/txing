import type { ConversationEvidence } from './agent-conversation'

export function evidenceSummary(evidence: ConversationEvidence): string | null {
  const data = evidence.data
  const status = typeof data.availability === 'string' ? data.availability.replaceAll('_', ' ') : 'unavailable'
  if (evidence.tool === 'inspect_telemetry' && data.availability === 'position_unqualified')
    return 'Position unavailable: this source has not been qualified for current-position answers.'
  if (status !== 'available') return `${evidence.tool.replaceAll('_', ' ')}: ${status}`
  const age = typeof data.ageMs === 'number' ? ` · ${Math.max(0, Math.round(data.ageMs))} ms old` : ''
  if (evidence.tool === 'describe_vehicle' &&
      (data.vehicleTypeName ?? data.vehicleType ?? data.autopilotName ?? data.autopilot) != null)
    return `Vehicle: ${String(data.vehicleTypeName ?? data.vehicleType ?? 'unknown')} · autopilot: ${String(data.autopilotName ?? data.autopilot ?? 'unknown')}`
  if (evidence.tool === 'inspect_telemetry') {
    if ((data.message ?? data.field ?? data.values ?? data.degrees) == null) return null
    const values = Array.isArray(data.values) ? data.values.map((value: unknown) => {
      if (!value || typeof value !== 'object') return '?'
      const item = value as Record<string, unknown>
      return String(item.number ?? item.integer ?? item.text ?? '?')
    }).join(', ') : '?'
    const degrees = typeof data.degrees === 'number' && Number.isFinite(data.degrees) ? ` (${data.degrees} degrees)` : ''
    const armed = data.message === 'HEARTBEAT' && data.field === 'base_mode' && typeof data.armed === 'boolean'
      ? ` · ${data.armed ? 'armed' : 'disarmed'}` : ''
    return `${String(data.message ?? 'Telemetry')}.${String(data.field ?? 'field')}: ${values}${data.unit ? ` ${String(data.unit)}` : ''}${degrees}${armed}${age}`
  }
  if (evidence.tool === 'read_parameter' && (data.name ?? data.number ?? data.integer ?? data.valueAvailability) != null)
    return `${String(data.name ?? 'Parameter')}: ${String(data.number ?? data.integer ?? data.valueAvailability ?? 'unavailable')}${age}`
  if (evidence.tool === 'search_parameters') {
    if (!Array.isArray(data.matches) && data.complete !== false && !data.matchesTruncated) return null
    const matches = Array.isArray(data.matches) ? data.matches : []
    const names = matches.flatMap((entry: unknown) => {
      if (!entry || typeof entry !== 'object') return []
      const name = (entry as Record<string, unknown>).name
      return typeof name === 'string' && name.length <= 16 ? [name] : []
    })
    const displayed = names.slice(0, 12)
    return `Parameter search: ${matches.length} matches${displayed.length ? ` · ${displayed.join(', ')}` : ''}${names.length > displayed.length || data.matchesTruncated ? ' · more matches' : ''}${data.complete ? '' : ' · incomplete inventory'}`
  }
  return null
}

