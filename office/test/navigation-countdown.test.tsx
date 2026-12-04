import { expect, spyOn, test } from 'bun:test'
import { renderToStaticMarkup } from 'react-dom/server'
import NavigationCountdown from '../src/NavigationCountdown'

test('formats time from the deadline and hides the timer when the source becomes stale', () => {
  const clock = spyOn(Date, 'now').mockReturnValue(10_000)
  try {
    const render = (deadlineMs: number, validUntilMs?: number) => renderToStaticMarkup(
      <NavigationCountdown label="Time remaining" deadlineMs={deadlineMs} validUntilMs={validUntilMs} />,
    )
    expect(render(75_001, 15_000)).toContain('role="timer" aria-label="Time remaining" title="Time remaining">1:06')
    expect(render(10_001)).toContain('>0:01</div>')
    expect(render(10_000)).toBe('')
    expect(render(75_001, 10_000)).toBe('')
  } finally {
    clock.mockRestore()
  }
})
