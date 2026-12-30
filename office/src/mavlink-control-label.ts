// These actor strings come from the agent's lease requests. They are display hints only.
export const isMavlinkAgentActor = (actor: string): boolean =>
  actor === 'MCP qualification' || actor === 'agent-parameter-query'

export const mavlinkOwnerLabel = (actor: string): string =>
  `Control held by ${isMavlinkAgentActor(actor) ? 'Agent' : actor}`
