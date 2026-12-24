"""
API error sanitisation: clients get a generic message with a reference;
the raw exception is logged server-side. Runs the FastAPI app in-process
(httpx ASGITransport, no lifespan, so no DB/LLM/MCP startup).
"""

import asyncio
import json
import logging

import httpx
import pytest
from langchain_core.messages import AIMessage, HumanMessage

import api

SECRET = "postgresql://admin:hunter2@db.internal:5432/prod"


class _FailingGraph:
    def __init__(self, exc=None, result=None):
        self.exc = exc or RuntimeError(f"connection failed: {SECRET}")
        self.result = result

    async def astream_events(self, *args, **kwargs):
        raise self.exc
        yield  # pragma: no cover - makes this an async generator

    async def ainvoke(self, *args, **kwargs):
        if self.result is not None:
            return self.result
        raise self.exc

    async def aget_state(self, config):
        raise self.exc


@pytest.fixture
def client(monkeypatch):
    monkeypatch.setattr(api, "AGENT_PASSWORD", "")
    monkeypatch.setattr(api, "get_conversation", lambda cid: (cid, "title", None), raising=False)
    import memory.conversations as conversations

    monkeypatch.setattr(conversations, "get_conversation", lambda cid: (cid, "title", None))

    def _request(method, path, graph, **kwargs):
        monkeypatch.setitem(api.app_state, "graph", graph)
        monkeypatch.setitem(api.app_state, "tools", [])

        async def run():
            transport = httpx.ASGITransport(app=api.app)
            async with httpx.AsyncClient(transport=transport, base_url="http://test") as c:
                return await c.request(method, path, **kwargs)

        return asyncio.run(run())

    return _request


def _sse_events(response):
    return [json.loads(line[6:]) for line in response.text.splitlines() if line.startswith("data: ")]


def test_stream_error_is_sanitised_and_logged(client, caplog):
    with caplog.at_level(logging.ERROR, logger="agent_vortex.errors"):
        response = client("POST", "/api/chat/c1/stream", _FailingGraph(), json={"message": "hi"})

    events = _sse_events(response)
    error = next(e for e in events if e["type"] == "error")
    assert SECRET not in response.text
    assert "hunter2" not in response.text
    assert "error ref" in error["content"]
    ref = error["content"].split("error ref ")[1].rstrip(")")
    assert any(ref in r.getMessage() and SECRET in r.getMessage() for r in caplog.records)
    assert any(r.exc_info for r in caplog.records)  # traceback kept server-side


@pytest.mark.parametrize(
    "method,path,body",
    [
        ("POST", "/api/chat/c1", {"message": "hi"}),
        ("POST", "/api/approve/c1", {"approved": True}),
        ("POST", "/api/conversations/c1/memories", None),
    ],
)
def test_http_500s_are_sanitised(client, method, path, body):
    response = client(method, path, _FailingGraph(), json=body)

    assert response.status_code == 500
    assert "hunter2" not in response.text
    assert "error ref" in response.json()["detail"]


def test_graph_error_returns_user_facing_message_not_raw_error():
    raw = "Planner failed (provider): APIConnectionError: https://openrouter.ai key=sk-secret"
    result = {
        "messages": [HumanMessage(content="hi"), AIMessage(content="I couldn't reach the language model...")],
        "error": raw,
    }

    formatted = api._format_result(result)

    assert formatted == {"status": "error", "error": "I couldn't reach the language model..."}


def test_graph_error_without_reply_is_generic():
    formatted = api._format_result({"messages": [HumanMessage(content="hi")], "error": "secret detail"})

    assert formatted["status"] == "error"
    assert "secret detail" not in formatted["error"]
    assert "error ref" in formatted["error"]


def test_approve_graph_error_shape_preserved_for_clients(client):
    """Frontend and firmware read {"status": "error", "error": str}."""
    result = {"messages": [AIMessage(content="Friendly failure.")], "error": "raw internal"}
    response = client("POST", "/api/approve/c1", _FailingGraph(result=result), json={"approved": True})

    assert response.status_code == 200
    assert response.json() == {"status": "error", "error": "Friendly failure."}
