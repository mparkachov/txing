import { describe, expect, test } from 'bun:test'
import { renderToStaticMarkup } from 'react-dom/server'
import NavigationUserMenu from '../src/NavigationUserMenu'

describe('navigation user menu', () => {
  test('renders Debug and sign off without a separate Session Log action', () => {
    const markup = renderToStaticMarkup(
      <NavigationUserMenu
        authUser={{
          email: 'operator@example.com',
          name: 'Signed in',
          sub: 'abc123',
        }}
        defaultOpen={true}
        txingVersion="9.9.9+g123456789abc"
        isDebugEnabled={false}
        onSignOff={() => {}}
        onToggleDebug={() => {}}
      />,
    )

    expect(markup).toContain('role="menu"')
    expect(markup).toContain('About')
    expect(markup).toContain('9.9.9+g123456789abc')
    expect(markup).toContain('>Debug</button>')
    expect(markup).not.toContain('Session Log')
    expect(markup).toContain('Sign Off')
    expect(markup).not.toContain('Load Shadow')
    expect(markup).not.toContain('Enable Debug')
    expect(markup).not.toContain('Disable Debug')
  })
})
