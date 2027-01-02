// The keyboard can control a vehicle even with its on-screen sticks hidden.
const blocksChatFocus = [
  '[data-control-owner="current"]', '.mavlink-controller:not([hidden])',
  'dialog[open]', '[role="dialog"]:not([hidden])', '[role="alertdialog"]:not([hidden])',
  '[role="menu"]:not([hidden])',
].join(', ')

export function watchAgentChatFocus(input: HTMLInputElement) {
  const page = input.ownerDocument
  const focus = () => {
    if (page.hidden || !page.hasFocus() || input.disabled || !input.isConnected) return
    if (page.activeElement?.closest('input, textarea, select, [contenteditable], [role="textbox"], button, a[href]') ||
        page.querySelector(blocksChatFocus)) return
    input.focus({ preventScroll: true })
  }

  focus()
  page.defaultView?.addEventListener('focus', focus)
  page.addEventListener('visibilitychange', focus)
  return () => {
    page.defaultView?.removeEventListener('focus', focus)
    page.removeEventListener('visibilitychange', focus)
  }
}
