package main

import (
	"fmt"
	"strings"
	"testing"
)

func TestPassiveObserversReceiveFlightAndCameraInputs(t *testing.T) {
	required := map[int]int{108: 33, 193: 200, 245: 200, 1: 500, 24: 500, 242: 500}
	for _, line := range strings.Split(strings.TrimSpace(messageIntervals), "\n") {
		var id, interval int
		if _, err := fmt.Sscan(line, &id, &interval); err != nil || interval <= 0 || interval > required[id] {
			t.Fatalf("invalid or duplicate message interval %q", line)
		}
		delete(required, id)
	}
	if len(required) > 0 {
		t.Fatalf("missing message intervals %v", required)
	}
}
