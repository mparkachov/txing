import { describe, expect, test } from 'bun:test'
import { renderToStaticMarkup } from 'react-dom/server'
import { Children, isValidElement, type ChangeEvent, type ReactElement, type ReactNode } from 'react'
import { AgentDebugControls } from '../src/AgentDebugControls'
import type { ConversationState } from '../src/agent-conversation'

const ready: ConversationState = {
  phase: 'ready', detail: '', turns: [], telemetry: true,
  parameterQueries: { supported: true, enabled: false, pending: false, status: 'disabled', detail: '' },
}

describe('agent debug controls', () => {
  test('shows local selection and the disabled query grant with its lease warning', () => {
    const markup = renderToStaticMarkup(<AgentDebugControls local={false}
      modeSwitch={<button type="button">Use local agent</button>} view={ready}
      connectionStatus="" onParameterQueries={() => {}} />)
    expect(markup).toContain('Agent: Cloud')
    expect(markup).toContain('Use local agent')
    expect(markup).toContain('Switching agents starts a new conversation.')
    expect(markup).toContain('Enable parameter queries')
    expect(markup).toContain('Parameter queries are disabled.')
    expect(markup).toContain('Releasing it can stop or land the vehicle.')
    expect(markup).not.toContain('checked=""')
  })

  test('shows enabled, busy and pending states without changing the grant', () => {
    const view: ConversationState = { ...ready, parameterQueries: {
      ...ready.parameterQueries, enabled: true, pending: true, status: 'lease_busy',
    } }
    const markup = renderToStaticMarkup(<AgentDebugControls local view={view}
      connectionStatus="Connected" onParameterQueries={() => {}} />)
    expect(markup).toContain('Agent: Local')
    expect(markup).toContain('checked=""')
    expect(markup).toContain('disabled=""')
    expect(markup).toContain('The last query found the control lease busy.')
    expect(markup).toContain('Updating setting…')
    expect(markup).not.toContain('Use local agent')
  })

  test('forwards checkbox changes to the current conversation', () => {
    const changes: boolean[] = []
    const findInput = (node: ReactNode): ReactElement<{ onChange: (event: ChangeEvent<HTMLInputElement>) => void }> | undefined => {
      if (!isValidElement(node)) return undefined
      if (node.type === 'input') return node as ReactElement<{ onChange: (event: ChangeEvent<HTMLInputElement>) => void }>
      const children = (node.props as { children?: ReactNode }).children
      return Children.toArray(children).map(findInput).find(Boolean)
    }
    const controls = AgentDebugControls({ local: false, view: ready, connectionStatus: '', onParameterQueries: (enabled) => changes.push(enabled) })
    const input = findInput(controls)
    expect(input).toBeDefined()
    input?.props.onChange({ target: { checked: true } } as ChangeEvent<HTMLInputElement>)
    expect(changes).toEqual([true])
  })

  test('explains unavailable and unsupported query controls', () => {
    const connecting = renderToStaticMarkup(<AgentDebugControls local={false} view={null}
      connectionStatus="Connecting…" onParameterQueries={() => {}} />)
    const unsupported = renderToStaticMarkup(<AgentDebugControls local={false} view={{ ...ready,
      parameterQueries: { ...ready.parameterQueries, supported: false } }}
      connectionStatus="" onParameterQueries={() => {}} />)
    expect(connecting).toContain('Parameter queries are unavailable until chat connects.')
    expect(unsupported).toContain('This agent does not support parameter queries.')
    expect(unsupported).not.toContain('type="checkbox"')
  })
})
