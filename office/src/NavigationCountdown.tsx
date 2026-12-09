import { useEffect, useState } from 'react'
import type { DeviceNavigationTimeout } from './device-adapter'
import { useSessionEvents } from './session-events'
import { navigationDeadlineMessage } from './device-transition-events'

export default function NavigationCountdown({ label, deadlineMs, validUntilMs }: DeviceNavigationTimeout) {
  const [now, setNow] = useState(Date.now)
  const hiddenAtMs = Math.min(deadlineMs, validUntilMs ?? deadlineMs)
  const visible = now < hiddenAtMs
  const seconds = Math.ceil((deadlineMs - now) / 1_000)
  const { event } = useSessionEvents()

  useEffect(() => {
    const timer = window.setTimeout(() => {
      event('navigation-timeout', navigationDeadlineMessage(label, deadlineMs, validUntilMs))
    }, Math.max(0, hiddenAtMs - Date.now()))
    return () => window.clearTimeout(timer)
  }, [deadlineMs, event, hiddenAtMs, label, validUntilMs])

  useEffect(() => {
    if (!visible) return
    const nextSecondMs = deadlineMs - (seconds - 1) * 1_000
    const delayMs = Math.max(0, Math.min(nextSecondMs, hiddenAtMs) - Date.now())
    const timer = window.setTimeout(() => setNow(Date.now()), delayMs)
    return () => window.clearTimeout(timer)
  }, [deadlineMs, hiddenAtMs, now, seconds, visible])

  if (!visible) return null

  return (
    <div className="navigation-session-time" role="timer" aria-label={label} title={label}>
      {Math.floor(seconds / 60)}:{String(seconds % 60).padStart(2, '0')}
    </div>
  )
}
