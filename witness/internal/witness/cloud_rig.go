package witness

import (
	"context"
	"errors"
	"fmt"

	"github.com/aws/aws-sdk-go-v2/service/iotdataplane/types"
)

// The virtual quad checks its rig on every committed shadow update. Publish
// the replacement and all deletions together, even for an unchanged census.
func projectCloudRig(ctx context.Context, message *SparkplugMessage, observedAt int64, client AWS) error {
	rig := message.EdgeNodeID
	for attempt := 0; attempt < 5; attempt++ {
		if attempt > 0 {
			// A conflicting writer may belong to a different assignment.
			_, cloud, err := resolveTarget(ctx, message, client)
			if err != nil {
				return err
			}
			if !cloud {
				return fmt.Errorf("cloud rig %q changed type during projection", rig)
			}
		}
		shadow, found, err := client.GetSparkplugShadow(ctx, rig)
		if err != nil {
			return err
		}
		version := numberAsInt64(shadow["version"])
		if !found || version <= 0 {
			// Enrollment seeds an offline node. Never fall back to a blind write.
			return fmt.Errorf("cloud rig %q has no versioned sparkplug shadow", rig)
		}
		state, _ := shadow["state"].(map[string]any)
		current, _ := state["reported"].(map[string]any)
		next := cloudRigReport(current, message, observedAt)
		if next == nil {
			return nil
		}
		err = client.UpdateSparkplugShadow(ctx, rig, map[string]any{
			"version": version,
			"state":   map[string]any{"reported": next},
		})
		var conflict *types.ConflictException
		if !errors.As(err, &conflict) {
			return err
		}
	}
	return fmt.Errorf("cloud rig %q sparkplug shadow update contention", rig)
}

func cloudRigReport(current map[string]any, message *SparkplugMessage, observedAt int64) map[string]any {
	topic, _ := current["topic"].(map[string]any)
	kind, _ := topic["messageType"].(string)
	payload, _ := current["payload"].(map[string]any)
	metrics, _ := payload["metrics"].(map[string]any)
	sameRig := topic["namespace"] == SparkplugNamespace && topic["groupId"] == message.GroupID &&
		topic["edgeNodeId"] == message.EdgeNodeID && topic["deviceId"] == nil
	wake := numberAsInt64(message.Metrics["redcon"]) == 1
	if message.MessageType == "NDATA" {
		if !sameRig || (kind != "NBIRTH" && kind != "NDATA") {
			return nil
		}
		// Only a fresh birth can wake a cloud rig.
		if wake && numberAsInt64(metrics["redcon"]) != 1 {
			return nil
		}
	}

	// Fall back to the original IoT rule observation for unstamped reports
	// such as a node death. Lambda retries retain that observation time.
	stamp := observedAt
	if message.SparkplugTimestamp != nil && *message.SparkplugTimestamp > 0 {
		stamp = *message.SparkplugTimestamp
	} else if wake && message.MessageType != "NDEATH" {
		return nil
	}
	if sameRig {
		previous := numberAsInt64(payload["timestamp"])
		if previous <= 0 {
			projection, _ := current["projection"].(map[string]any)
			previous = numberAsInt64(projection["observedAt"])
		}
		if stamp < previous || (stamp == previous && !winsRigTie(message, kind, metrics)) {
			return nil
		}
	}

	next := BuildReportedPayload(message, observedAt)
	nextPayload := next["payload"].(map[string]any)
	if message.MessageType == "NDATA" {
		nextPayload["metrics"] = prepareMetricPatchForMerge(message.Metrics)
	} else {
		nextPayload["metrics"] = replacementMetrics(metrics, message.Metrics)
	}
	return next
}

// NCMD wake emits a birth with a command result and an immediate census
// using the same timestamp. Their sequence numbers come from different
// counters. Keep the result in either delivery order and prefer loss of
// authority over an equally timed wake.
func winsRigTie(message *SparkplugMessage, currentType string, currentMetrics map[string]any) bool {
	if currentType == "NDEATH" || message.MessageType == "NDEATH" {
		return currentType != "NDEATH"
	}
	currentSleep := numberAsInt64(currentMetrics["redcon"]) == 4
	nextSleep := numberAsInt64(message.Metrics["redcon"]) == 4
	if currentSleep != nextSleep {
		return nextSleep
	}
	return message.Metrics["redconCommandId"] != nil && currentMetrics["redconCommandId"] == nil
}
