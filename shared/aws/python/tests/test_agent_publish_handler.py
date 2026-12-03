import json
import unittest
from unittest.mock import patch

from aws_admin.publish_agent.handler import lambda_handler
from aws_admin.publish_agent.state import RetentionIncomplete, SelectionIncomplete, StaleRelease


def event(body='{"release":"agent-v1.2.3"}', method="POST", path="/"):
    return {"version": "2.0", "rawPath": path, "requestContext": {"http": {"method": method}},
            "isBase64Encoded": False, "body": body}


class AgentHandlerTest(unittest.TestCase):
    @patch("aws_admin.publish_agent.handler._publisher")
    def test_strict_request_validation_never_calls_publisher(self, publisher):
        cases = [(event(method="GET"), 405), (event(path="/other"), 404),
                 (event(body="not json"), 400), (event(body='{"release":"agent-v1.2.3","stack":"other"}'), 400),
                 (event(body='{"release":"agent-v1.2.3","release":"agent-v1.2.4"}'), 400),
                 (event(body='{"release":"agent-v01.2.3"}'), 400),
                 ({**event(), "isBase64Encoded": True}, 400)]
        for request, status in cases:
            with self.subTest(request=request):
                self.assertEqual(lambda_handler(request, None)["statusCode"], status)
        publisher.assert_not_called()

    @patch("aws_admin.publish_agent.handler._publisher")
    def test_returns_exact_publication_result(self, publisher):
        publisher.return_value.publish.return_value = {"release": "agent-v1.2.3", "revision": "a" * 40,
                                                       "imageVersion": "2.0"}
        response = lambda_handler(event(), None)
        self.assertEqual(response["statusCode"], 200)
        self.assertEqual(json.loads(response["body"])["imageVersion"], "2.0")
        publisher.return_value.publish.assert_called_once_with("agent-v1.2.3")

    @patch("aws_admin.publish_agent.handler._publisher")
    def test_stale_selection_and_retention_failures_are_distinguished(self, publisher):
        cases = [(StaleRelease(), 409, None), (SelectionIncomplete(), 503, "selection"),
                 (RetentionIncomplete({"imageArn": "image", "imageVersion": "2"}), 503, "retention")]
        for error, status, stage in cases:
            publisher.return_value.publish.side_effect = error
            with self.subTest(stage=stage):
                response = lambda_handler(event(), None)
                self.assertEqual(response["statusCode"], status)
                self.assertEqual(json.loads(response["body"]).get("stage"), stage)


if __name__ == "__main__":
    unittest.main()
