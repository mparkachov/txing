import { describe, expect, test } from 'bun:test'
import { readFileSync } from 'node:fs'
import { resolve } from 'node:path'
import {
  buildMcpActivateArguments,
  createShadowSessionRuntime,
  normalizeMcpActor,
  parseRobotState,
  type ShadowSession,
} from '../src/shadow-api-runtime'
import {
  buildShadowTopics,
  extractShadowClientToken,
  parseShadowPayload,
  type ShadowPublishPacket,
  type ShadowSubscriptionPacket,
} from '../src/shadow-protocol'

const repoRoot = resolve(import.meta.dir, '../..')
const runtimeSource = readFileSync(resolve(repoRoot, 'office/src/shadow-api-runtime.ts'), 'utf-8')

describe('shadow api runtime helpers', () => {
  test('parses full active-control owner metadata from robot state', () => {
    const robotState = parseRobotState({
      control: {
        activeRequired: true,
        activeTtlMs: 5000,
        activeHeldByCaller: false,
        activeOwnerSessionId: 'session-a',
        activeExpiresAtMs: 20000,
        activeEpoch: 9,
        activeControl: {
          sessionId: 'session-a',
          actor: 'operator-a',
          transport: 'webrtc-datachannel',
          sinceMs: 10000,
          expiresAtMs: 20000,
          epoch: 9,
        },
      },
      motion: {
        leftSpeed: 0,
        rightSpeed: 0,
        sequence: 2,
      },
      video: {
        available: true,
        ready: true,
        status: 'ready',
        viewerConnected: true,
        lastError: null,
      },
    })

    expect(robotState?.control.activeControl).toEqual({
      sessionId: 'session-a',
      actor: 'operator-a',
      transport: 'webrtc-datachannel',
      sinceMs: 10000,
      expiresAtMs: 20000,
      epoch: 9,
    })
    expect(robotState?.control.activeOwnerSessionId).toBe('session-a')
    expect(robotState?.control.activeEpoch).toBe(9)
  })

  test('builds active-control activation arguments from the signed-in actor', () => {
    expect(normalizeMcpActor(' operator@example.com ')).toBe('operator@example.com')
    expect(normalizeMcpActor('   ')).toBe('unknown signed-in user')
    expect(buildMcpActivateArguments('operator@example.com')).toEqual({
      actor: 'operator@example.com',
    })
    expect(buildMcpActivateArguments('operator@example.com', true)).toEqual({
      actor: 'operator@example.com',
      takeover: true,
    })
  })

  test('consumes MCP status active-control ownership updates', () => {
    expect(runtimeSource).toContain('this.updateRobotControlFromMcpStatus(parsed)')
    expect(runtimeSource).toContain('this.updateRobotControlFromMcpStatus(status)')
    expect(runtimeSource).toContain('activeControl.sessionId === this.mcpSessionId')
    expect(runtimeSource).toContain('this.setMcpActiveControl(null)')
  })

  test('maintains active control while idle instead of releasing on stop', () => {
    const zeroTwistMatch = runtimeSource.match(
      /if \(isZeroTwist\(twist\)\) \{([\s\S]*?)\n {4}const active = await this\.ensureMcpActiveControl\(\)/,
    )

    expect(runtimeSource).toContain('private scheduleMcpActiveControlRenew')
    expect(runtimeSource).toContain('void this.renewMcpActiveControlLease()')
    expect(runtimeSource).toContain('private async renewMcpActiveControlLease()')
    expect(zeroTwistMatch?.[1]).toContain("this.callMcpToolInternal('cmd_vel.stop'")
    expect(zeroTwistMatch?.[1]).not.toContain('control.release_active')
    expect(zeroTwistMatch?.[1]).not.toContain('buildLocalRobotControlState(null, false)')
  })

  test('emits session-log diagnostics when active control is lost', () => {
    expect(runtimeSource).toContain('ActiveControlLossReason,')
    expect(runtimeSource).toContain('onActiveControlLost: (event: ActiveControlLossEvent) => void')
    expect(runtimeSource).toContain('private reportActiveControlLoss(')
    expect(runtimeSource).toContain('private reportActiveControlLossFromMcpStatus(')
    expect(runtimeSource).toContain('private tryReacquireActiveControlAfterNoOwnerStatus()')
    expect(runtimeSource).toContain("'mcp-status-no-owner'")
    expect(runtimeSource).toContain("'mcp-status-another-owner'")
    expect(runtimeSource).toContain("'renew-active-failed'")
    expect(runtimeSource).toContain("'cmd-vel-stop-failed'")
    expect(runtimeSource).toContain('this.tryReacquireActiveControlAfterNoOwnerStatus()')
    expect(runtimeSource).toContain('return this.activateMcpControl()')
    expect(runtimeSource).toContain('automatic reacquire after daemon no-owner status failed')
    expect(runtimeSource).toContain('daemon status reported another active owner')
    expect(runtimeSource).toContain('control.renew_active failed and automatic reacquire failed')
    expect(runtimeSource).toContain('cmd_vel.stop could not confirm the active session')
    expect(runtimeSource).toContain('Take active control is available.')
  })

  test('keeps browser live-shadow, Sparkplug command, and MCP paths on MQTT5', () => {
    expect(runtimeSource).toContain("import * as mqtt5 from 'aws-crt/dist.browser/browser/mqtt5'")
    expect(runtimeSource).toContain(
      'AwsIotMqtt5ClientConfigBuilder.newWebsocketMqttBuilderWithSigv4Auth',
    )
    expect(runtimeSource).toContain('builder.withSessionBehavior(mqtt5.ClientSessionBehavior.Clean)')
    expect(runtimeSource).toContain('new mqtt5.Mqtt5Client(builder.build())')

    expect(runtimeSource).toContain('packet: mqtt5.PublishPacket')
    expect(runtimeSource).toContain('const packet = buildGetShadowPublishPacket(')
    expect(runtimeSource).toContain('void client\n        .publish(packet)')
    expect(runtimeSource).toContain('const result = await client.publish(packet as mqtt5.PublishPacket)')

    expect(runtimeSource).toContain('const packet = buildSparkplugRedconCommandPacket(')
    expect(runtimeSource).toContain("ensureSuccessfulPuback(result, packet.topicName, 'Sparkplug DCMD.redcon')")

    expect(runtimeSource).toContain('ensureMqttMcpSessionSubscription')
    expect(runtimeSource).toContain('buildMcpSessionS2cTopic(this.options.thingName, this.mcpSessionId)')
    expect(runtimeSource).toContain('} as mqtt5.SubscribePacket')
    expect(runtimeSource).toContain('buildMcpSessionC2sTopic(this.options.thingName, this.mcpSessionId)')
    expect(runtimeSource.match(/as mqtt5\.PublishPacket/g)?.length ?? 0).toBeGreaterThanOrEqual(4)
  })
})

test('reports only rejections of pending Office shadow requests', async () => {
  const errors: string[] = []
  const documents: unknown[] = []
  const requests: ShadowPublishPacket[] = []
  const session = createShadowSessionRuntime({
    thingName: 'test-quad',
    awsRegion: 'eu-central-1',
    sparkplugGroupId: 'test-town',
    sparkplugEdgeNodeId: 'test-rig',
    capabilities: ['sparkplug', 'simulation'],
    mcpActor: 'office-test',
    resolveIdToken: async () => 'unused',
    onShadowDocument: (document) => documents.push(document),
    onRobotStateChange: () => {},
    onMcpTransportChange: () => {},
    onConnectionStateChange: () => {},
    onError: (message) => errors.push(message),
    onActiveControlLost: () => {},
  }) as ShadowSession & {
    subscribeAndRefresh: () => Promise<void>
    handleMessageReceived: (event: { message: { topicName: string; payload: string } }) => void
  }
  Object.assign(session, {
    client: {
      isConnected: () => true,
      subscribe: async (packet: ShadowSubscriptionPacket) => ({
        reasonCodes: packet.subscriptions.map(() => 1),
      }),
      publish: async (packet: ShadowPublishPacket) => {
        requests.push(packet)
      },
      removeListener: () => {},
      stop: () => {},
      close: () => {},
    },
  })

  const sparkplug = buildShadowTopics('test-quad', 'sparkplug')
  const simulation = buildShadowTopics('test-quad', 'simulation')
  const latestToken = (topic: string) => {
    const request = requests.filter((packet) => packet.topicName === topic).at(-1)
    return extractShadowClientToken(parseShadowPayload(request?.payload))
  }
  const receive = (topicName: string, payload: Record<string, unknown>) => {
    session.handleMessageReceived({ message: { topicName, payload: JSON.stringify(payload) } })
  }
  const unrelated = { code: 409, message: 'Version conflict' }

  try {
    await session.subscribeAndRefresh()
    const initialToken = latestToken(sparkplug.get)
    expect(initialToken).toBeString()

    receive(sparkplug.updateRejected, unrelated)
    receive(sparkplug.getRejected, { ...unrelated, clientToken: 'another-client' })
    receive(simulation.getRejected, { ...unrelated, clientToken: initialToken })
    receive(sparkplug.updateRejected, { ...unrelated, clientToken: initialToken })
    expect(errors).toEqual([])

    const rejectedInitial = { clientToken: initialToken, message: 'Initial shadow unavailable' }
    receive(sparkplug.getRejected, rejectedInitial)
    receive(sparkplug.getRejected, rejectedInitial)
    expect(errors).toEqual(['Initial shadow unavailable'])

    const snapshot = session.requestSnapshot()
    const refreshToken = latestToken(sparkplug.get)
    expect(refreshToken).toBeString()
    expect(refreshToken).not.toBe(initialToken)

    const update = { state: { reported: { redcon: 1 } }, version: 6 }
    receive(sparkplug.updateAccepted, update)
    expect(documents).toEqual([{
      state: update.state,
      namedShadows: { sparkplug: update },
    }])

    const rejectedRefresh = { clientToken: refreshToken, message: 'Refresh denied' }
    receive(sparkplug.getRejected, rejectedRefresh)
    await expect(snapshot).rejects.toThrow('Refresh denied')
    expect(errors).toEqual(['Initial shadow unavailable', 'Refresh denied'])
  } finally {
    session.close()
  }
})
