"""Public Function URL for the configured environment's current agent release."""

from __future__ import annotations

import json
import logging
import os
import re

import boto3
from botocore.config import Config

from .github import GitHub
from .publisher import Publisher
from .state import Deadline, RetentionIncomplete, SelectionIncomplete, StaleRelease


_LOG = logging.getLogger(__name__)
_LOG.setLevel(logging.INFO)
_TAG = re.compile(r"agent-v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\Z")


def _response(status, body):
    return {"statusCode": status, "headers": {"content-type": "application/json"}, "body": json.dumps(body)}


def _publisher(context):
    deadline = Deadline.from_remaining_ms(context.get_remaining_time_in_millis())
    config = Config(connect_timeout=3, read_timeout=8, retries={"total_max_attempts": 1})
    region = os.environ["AWS_REGION"]
    client = lambda service: boto3.client(service, region_name=region, config=config)
    return Publisher(s3=client("s3"), cloudformation=client("cloudformation"),
                     microvms=client("lambda-microvms"), lambdas=client("lambda"),
                     github=GitHub(os.environ["TXING_GITHUB_REPOSITORY"], deadline),
                     stack_name=os.environ["TXING_AGENT_STACK"],
                     configured_bucket=os.environ["TXING_AGENT_ARTIFACT_BUCKET"],
                     base_version=os.environ["TXING_AGENT_BASE_IMAGE_VERSION"], deadline=deadline)


def lambda_handler(event, context):
    if not isinstance(event, dict) or event.get("version") != "2.0":
        return _response(400, {"ok": False, "error": "expected a Function URL request"})
    if event.get("rawPath") != "/":
        return _response(404, {"ok": False, "error": "use POST /"})
    context_data = event.get("requestContext")
    http = context_data.get("http", {}) if isinstance(context_data, dict) else {}
    if not isinstance(http, dict) or http.get("method") != "POST":
        response = _response(405, {"ok": False, "error": "use POST /"})
        response["headers"]["allow"] = "POST"
        return response
    try:
        body = event.get("body")
        if event.get("isBase64Encoded") or not isinstance(body, str) or len(body) > 1024:
            raise ValueError("invalid request body")
        def pairs(items):
            if len({key for key, _ in items}) != len(items):
                raise ValueError("duplicate keys")
            return dict(items)
        payload = json.loads(body, object_pairs_hook=pairs)
        if (not isinstance(payload, dict) or set(payload) != {"release"}
                or not isinstance(payload["release"], str) or not _TAG.fullmatch(payload["release"])):
            raise ValueError("invalid release")
    except (ValueError, TypeError):
        return _response(400, {"ok": False, "error": "expected an agent-vX.Y.Z release tag"})
    try:
        result = _publisher(context).publish(payload["release"])
    except StaleRelease:
        return _response(409, {"ok": False, "error": "requested release is not current"})
    except SelectionIncomplete:
        _LOG.exception("agent publication selection requires verification")
        return _response(503, {"ok": False, "stage": "selection", "error": "selection incomplete; retry"})
    except RetentionIncomplete as exc:
        _LOG.exception("agent publication retention requires retry")
        return _response(503, {"ok": False, "stage": "retention", "error": "release selected; retry retention",
                               "imageArn": exc.selection["imageArn"], "imageVersion": exc.selection["imageVersion"]})
    except Exception:
        _LOG.exception("agent publication failed")
        return _response(500, {"ok": False, "error": "agent publication failed"})
    return _response(200, {"ok": True, **result})
