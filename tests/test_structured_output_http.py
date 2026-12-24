"""
structured_invoke against the real ChatOpenAI + OpenAI SDK, with only the
HTTP layer mocked. This covers what fakes cannot: with
method="json_schema" the schema is validated inside the SDK call, so
invalid model output is raised by the model call itself.
"""

import asyncio
import json

import httpx
import pytest
from langchain_core.messages import HumanMessage
from langchain_openai import ChatOpenAI

import core_setup.llm as llm
from core_setup.llm import StructuredOutputError, structured_invoke
from schemas import Plan

VALID = json.dumps({"plan": ["Search the web"], "tools": ["web_search"]})
INVALID_JSON = "Sure! Here is the plan: search the web"
WRONG_SHAPE = json.dumps({"plan": "not a list", "tools": []})


def _completion(content):
    return {
        "id": "cmpl-1",
        "object": "chat.completion",
        "created": 0,
        "model": "test-model",
        "choices": [
            {
                "index": 0,
                "message": {"role": "assistant", "content": content},
                "finish_reason": "stop",
            }
        ],
        "usage": {"prompt_tokens": 1, "completion_tokens": 1, "total_tokens": 2},
    }


def _sse(content):
    def chunk(delta, finish=None):
        return {
            "id": "cmpl-1",
            "object": "chat.completion.chunk",
            "created": 0,
            "model": "test-model",
            "choices": [{"index": 0, "delta": delta, "finish_reason": finish}],
        }

    events = [chunk({"role": "assistant", "content": ""})]
    events += [chunk({"content": content[i:i + 8]}) for i in range(0, len(content), 8)]
    events.append(chunk({}, "stop"))
    body = "".join(f"data: {json.dumps(e)}\n\n" for e in events) + "data: [DONE]\n\n"
    return body.encode()


def _install(monkeypatch, replies, streaming=False, retries=1):
    """replies: list of str (model content) or int (HTTP error status)."""
    requests = []

    def handler(request: httpx.Request) -> httpx.Response:
        body = json.loads(request.content)
        requests.append(body)
        reply = replies[min(len(requests) - 1, len(replies) - 1)]
        if isinstance(reply, int):
            return httpx.Response(reply, json={"error": {"message": "upstream failure"}})
        if body.get("stream"):
            return httpx.Response(200, content=_sse(reply), headers={"content-type": "text/event-stream"})
        return httpx.Response(200, json=_completion(reply))

    model = ChatOpenAI(
        model="test-model",
        api_key="test-key",
        base_url="http://mock-openrouter/api/v1",
        max_retries=0,
        streaming=streaming,
        http_async_client=httpx.AsyncClient(transport=httpx.MockTransport(handler)),
    )
    monkeypatch.setattr(llm, "get_llm", lambda: model)
    monkeypatch.setattr(
        llm,
        "get_config_section",
        lambda name: {"structured_output_method": "json_schema", "structured_output_retries": retries},
    )
    return requests


def _run():
    return asyncio.run(structured_invoke([HumanMessage(content="plan it")], Plan))


@pytest.mark.parametrize("streaming", [False, True], ids=["invoke", "stream"])
def test_valid_output_parses(monkeypatch, streaming):
    requests = _install(monkeypatch, [VALID], streaming=streaming)

    assert _run() == Plan(plan=["Search the web"], tools=["web_search"])
    assert requests[0]["response_format"]["type"] == "json_schema"


@pytest.mark.parametrize("bad", [INVALID_JSON, WRONG_SHAPE], ids=["not-json", "wrong-shape"])
@pytest.mark.parametrize("streaming", [False, True], ids=["invoke", "stream"])
def test_invalid_output_is_retried_as_parse_error(monkeypatch, streaming, bad):
    """Regression: SDK-raised ValidationError was classified as a provider error."""
    requests = _install(monkeypatch, [bad, VALID], streaming=streaming, retries=1)

    assert _run().tools == ["web_search"]
    assert len(requests) == 2


@pytest.mark.parametrize("streaming", [False, True], ids=["invoke", "stream"])
def test_persistent_invalid_output_is_parse_error(monkeypatch, streaming):
    requests = _install(monkeypatch, [INVALID_JSON], streaming=streaming, retries=1)

    with pytest.raises(StructuredOutputError) as exc:
        _run()

    assert exc.value.kind == "parse"
    assert len(requests) == 2


def test_http_error_is_provider_error_without_extra_attempts(monkeypatch):
    requests = _install(monkeypatch, [500, VALID], retries=3)

    with pytest.raises(StructuredOutputError) as exc:
        _run()

    assert exc.value.kind == "provider"
    assert len(requests) == 1
