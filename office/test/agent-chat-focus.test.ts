import { expect, test } from 'bun:test'
import { watchAgentChatFocus } from '../src/agent-chat-focus'

function chat() {
  const calls: FocusOptions[] = []
  const page = Object.assign(new EventTarget(), {
    defaultView: new EventTarget(), hidden: false, focused: true, blocker: '', active: '',
    hasFocus: () => page.focused,
    querySelector: (selectors: string) => page.blocker && selectors.split(', ').includes(page.blocker),
    activeElement: { closest: (selectors: string) => selectors.split(', ').includes(page.active) },
  })
  const input = {
    ownerDocument: page, disabled: false, isConnected: true, value: 'draft',
    focus(options: FocusOptions) { calls.push(options); page.active = 'input' },
  }
  const connect = () => watchAgentChatFocus(input as unknown as HTMLInputElement)
  return { page, input, calls, connect }
}

test('focuses once on readiness, window return, tab return and reconnect without scrolling or editing', () => {
  const { page, input, calls, connect } = chat()
  const disconnect = connect()
  expect(calls).toEqual([{ preventScroll: true }])
  page.active = ''
  page.defaultView.dispatchEvent(new Event('focus'))
  page.dispatchEvent(new Event('visibilitychange'))
  expect(calls).toHaveLength(2)
  page.active = ''
  page.dispatchEvent(new Event('visibilitychange'))
  disconnect()
  page.active = ''
  page.defaultView.dispatchEvent(new Event('focus'))
  page.dispatchEvent(new Event('visibilitychange'))
  expect(calls).toHaveLength(3)
  const end = connect()
  expect(calls).toHaveLength(4)
  expect(input.value).toBe('draft')
  end()
})

test('leaves background, manual control, dialogs and other inputs alone', () => {
  const { page, input, calls, connect } = chat()
  page.focused = false
  const end = connect()
  const focus = () => page.defaultView.dispatchEvent(new Event('focus'))
  page.focused = true
  page.hidden = true
  focus()
  page.hidden = false
  for (const blocker of ['[data-control-owner="current"]', '.mavlink-controller:not([hidden])',
    'dialog[open]', '[role="dialog"]:not([hidden])', '[role="menu"]:not([hidden])']) {
    page.blocker = blocker
    focus()
  }
  page.blocker = ''
  for (const active of ['input', 'textarea', 'select', '[contenteditable]', 'button']) {
    page.active = active
    focus()
  }
  page.active = ''
  input.disabled = true
  focus()
  expect(calls).toHaveLength(0)
  end()
})
