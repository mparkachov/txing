package witness

import (
	"context"
	"crypto/sha256"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"time"

	"github.com/aws/aws-sdk-go-v2/aws"
	"github.com/aws/aws-sdk-go-v2/service/iotdataplane"
	"github.com/aws/aws-sdk-go-v2/service/lambdamicrovms"
	"github.com/aws/aws-sdk-go-v2/service/scheduler"
	schedulertypes "github.com/aws/aws-sdk-go-v2/service/scheduler/types"
)

type WatchScheduleTarget struct {
	Group, RoleARN, FunctionARN, FailureQueueARN string
}

func (c *AWSClient) AgentShadow(ctx context.Context, thing string) ([]byte, bool, error) {
	out, err := c.iotData.GetThingShadow(ctx, &iotdataplane.GetThingShadowInput{
		ThingName: aws.String(thing), ShadowName: aws.String("agent"),
	})
	if err != nil {
		if errorIsNotFound(err) {
			return nil, false, nil
		}
		return nil, false, fmt.Errorf("read agent watch shadow: %w", err)
	}
	return out.Payload, true, nil
}

func (c *AWSClient) Microvm(ctx context.Context, id string) (WatchMicrovm, error) {
	out, err := c.microvms.GetMicrovm(ctx, &lambdamicrovms.GetMicrovmInput{MicrovmIdentifier: aws.String(id)})
	if err != nil {
		return WatchMicrovm{}, err
	}
	return WatchMicrovm{ID: aws.ToString(out.MicrovmId), Image: aws.ToString(out.ImageArn), State: string(out.State)}, nil
}

func (c *AWSClient) TerminateMicrovm(ctx context.Context, id string) error {
	_, err := c.microvms.TerminateMicrovm(ctx, &lambdamicrovms.TerminateMicrovmInput{MicrovmIdentifier: aws.String(id)})
	return err
}

func (c *AWSClient) ScheduleAgentWatch(ctx context.Context, run WatchRun, due time.Time) error {
	target := c.watchSchedule
	if target.Group == "" || target.RoleARN == "" || target.FunctionARN == "" || target.FailureQueueARN == "" {
		return errors.New("agent watch scheduler target is incomplete")
	}
	body, err := json.Marshal(run)
	if err != nil {
		return err
	}
	// Scheduler has minute precision. Round up so that the callback cannot
	// arrive before the grace period or try to recreate its own schedule.
	when := due.UTC().Truncate(time.Minute)
	if when.Before(due) {
		when = when.Add(time.Minute)
	}
	next := time.Now().UTC().Truncate(time.Minute).Add(time.Minute)
	if when.Before(next) {
		when = next
	}
	nameKey := sha256.Sum256([]byte(fmt.Sprintf("%s/%d", body, when.Unix())))
	_, err = c.scheduler.CreateSchedule(ctx, &scheduler.CreateScheduleInput{
		Name:                  aws.String(fmt.Sprintf("stop-%x", nameKey[:24])),
		GroupName:             aws.String(target.Group),
		ScheduleExpression:    aws.String(when.Format("at(2006-01-02T15:04:05)")),
		ActionAfterCompletion: schedulertypes.ActionAfterCompletionDelete,
		FlexibleTimeWindow:    &schedulertypes.FlexibleTimeWindow{Mode: schedulertypes.FlexibleTimeWindowModeOff},
		Target: &schedulertypes.Target{
			Arn: aws.String(target.FunctionARN), RoleArn: aws.String(target.RoleARN), Input: aws.String(string(body)),
			DeadLetterConfig: &schedulertypes.DeadLetterConfig{Arn: aws.String(target.FailureQueueARN)},
			RetryPolicy:      &schedulertypes.RetryPolicy{MaximumEventAgeInSeconds: aws.Int32(900), MaximumRetryAttempts: aws.Int32(5)},
		},
	})
	var alreadyExists *schedulertypes.ConflictException
	if errors.As(err, &alreadyExists) {
		return nil
	}
	return err
}

// Construct clients without making service calls from the projection path.
func (c *AWSClient) configureAgentWatch(cfg aws.Config, target WatchScheduleTarget) {
	c.watchSchedule = target
	c.microvms = lambdamicrovms.NewFromConfig(cfg, func(o *lambdamicrovms.Options) {
		o.RetryMaxAttempts = 2
		o.HTTPClient = &watchHTTPClient
	})
	c.scheduler = scheduler.NewFromConfig(cfg, func(o *scheduler.Options) {
		o.RetryMaxAttempts = 2
		o.HTTPClient = &watchHTTPClient
	})
}

var watchHTTPClient = http.Client{Timeout: 2 * time.Second}
