"""
Graph routing and streaming, exercised on the real compiled graph
(nodes/builder.py) with an in-memory checkpointer and fake models.
"""

import asyncio
import json

import pytest
from langchain_core.language_models.fake_chat_models import GenericFakeChatModel
from langchain_core.messages import AIMessage, HumanMessage, ToolMessage
from langchain_core.tools import tool
from langgraph.checkpoint.memory import InMemorySaver
from langgraph.graph import END
from langgraph.types import Command

import nodes.executor as executor
import nodes.planner as planner
from core_setup.llm import StructuredOutputError
from core_setup.streaming import final_reply, stream_reply_events
from nodes.builder import build_graph, route_after_planner
from nodes.risk import assess_risk, route_after_risk
from schemas import Plan


@tool
def web_search(query: str) -> str:
    """Fake web search."""
    return f"results for {query}"


@tool
def gmail_send(to: str, body: str) -> str:
    """Fake email send."""
    return f"sent to {to}"


TOOLS = [web_search, gmail_send]


def _config(thread="t1"):
    return {"configurable": {"thread_id": thread, "user_id": "tester", "tools": TOOLS}}


def _patch(monkeypatch, plan=None, planner_error=None, plan_stream=False):
    """Fake planner and executor. The executor calls one tool, then answers."""

    async def fake_structured_invoke(messages, schema):
        if planner_error:
            raise planner_error
        if plan_stream:
            # Mimics ChatOpenAI json_schema mode under astream_events:
            # the structured output arrives as streamed content tokens.
            text = plan.model_dump_json()
            model = GenericFakeChatModel(messages=iter([AIMessage(content=text)]))
            msg = await model.ainvoke(messages)
            return schema.model_validate_json(msg.content)
        return plan

    async def fake_invoke(messages, tools=None):
        last = messages[-1]
        if isinstance(last, HumanMessage) and plan and plan.tools:
            # Round 1: some streamed preamble text plus a tool call.
            model = GenericFakeChatModel(messages=iter([AIMessage(content="Let me check.")]))
            streamed = await model.ainvoke(messages)
            return AIMessage(
                content=streamed.content,
                tool_calls=[{"name": plan.tools[0], "args": _args(plan.tools[0]), "id": "call-1"}],
            )
        model = GenericFakeChatModel(messages=iter([AIMessage(content="Final answer here.")]))
        return await model.ainvoke(messages)

    monkeypatch.setattr(planner, "structured_invoke", fake_structured_invoke)
    monkeypatch.setattr(planner, "build_memory_context", lambda user_id: "")
    monkeypatch.setattr(executor, "invoke", fake_invoke)
    monkeypatch.setattr(executor, "_log_tool_selection", lambda *a, **k: None)


def _args(name):
    return {"query": "weather"} if name == "web_search" else {"to": "a@b.c", "body": "hi"}


def _graph():
    return build_graph(tools=TOOLS, checkpointer=InMemorySaver())


def _human(text):
    return {"messages": [HumanMessage(content=text)]}


# ------------------------------------------------------------ routing units


def test_route_after_planner():
    assert route_after_planner({"error": "x", "plan": ["a"]}) == END
    assert route_after_planner({"error": None, "plan": ["a"]}) == "risk"
    assert route_after_planner({"error": None, "plan": []}) == "executor"


def test_risk_assessment_and_routing():
    assert assess_risk(["web_search"]) == "low"
    assert assess_risk(["web_search", "gmail_send"]) == "medium"
    assert assess_risk(["terminal_tool"]) == "high"
    assert assess_risk(["unknown_tool"]) == "medium"
    assert route_after_risk({"risk_level": "low"}) == "auto_approve"
    assert route_after_risk({"risk_level": "medium"}) == "approval"
    assert route_after_risk({"risk_level": "high"}) == "approval"


# ------------------------------------------------------------ graph flows


def test_low_risk_plan_runs_tool_loop_to_answer(monkeypatch):
    _patch(monkeypatch, plan=Plan(plan=["search"], tools=["web_search"]))

    result = asyncio.run(_graph().ainvoke(_human("weather?"), _config()))

    assert "__interrupt__" not in result
    kinds = [type(m).__name__ for m in result["messages"]]
    assert kinds == ["HumanMessage", "AIMessage", "ToolMessage", "AIMessage"]
    assert result["messages"][-1].content == "Final answer here."


def test_no_plan_answers_directly(monkeypatch):
    _patch(monkeypatch, plan=Plan(plan=[], tools=[]))

    result = asyncio.run(_graph().ainvoke(_human("hello"), _config()))

    assert result["messages"][-1].content == "Final answer here."
    assert len(result["messages"]) == 2


def test_medium_risk_interrupts_then_resumes(monkeypatch):
    _patch(monkeypatch, plan=Plan(plan=["send email"], tools=["gmail_send"]))
    graph = _graph()
    config = _config()

    async def run():
        first = await graph.ainvoke(_human("email bob"), config)
        resumed = await graph.ainvoke(Command(resume=True), config)
        return first, resumed

    first, resumed = asyncio.run(run())

    payload = first["__interrupt__"][0].value
    assert payload == {"plan": ["send email"], "planned_tools": ["gmail_send"], "risk_level": "medium"}
    assert any(isinstance(m, ToolMessage) for m in resumed["messages"])
    assert resumed["messages"][-1].content == "Final answer here."


def test_rejected_plan_is_cancelled(monkeypatch):
    _patch(monkeypatch, plan=Plan(plan=["send email"], tools=["gmail_send"]))
    graph = _graph()
    config = _config()

    async def run():
        await graph.ainvoke(_human("email bob"), config)
        return await graph.ainvoke(Command(resume=False), config)

    result = asyncio.run(run())

    assert result["messages"][-1].content == "Plan cancelled."
    assert not any(isinstance(m, ToolMessage) for m in result["messages"])


def test_planner_failure_ends_with_assistant_message_not_user_echo(monkeypatch):
    """Regression: the stream's "done" event used to echo the user's message."""
    _patch(monkeypatch, planner_error=StructuredOutputError("parse", "bad json"))

    result = asyncio.run(_graph().ainvoke(_human("do something"), _config()))

    assert result["error"].startswith("Planner failed (parse)")
    last = result["messages"][-1]
    assert isinstance(last, AIMessage)
    reply = final_reply(result["messages"], accumulated="")
    assert reply == last.content
    assert reply != "do something"


# ------------------------------------------------------------ streaming


def _collect_stream(graph, inputs, config):
    async def run():
        raw, payloads = [], []

        async def tee():
            async for event in graph.astream_events(inputs, config=config, version="v2"):
                raw.append(event)
                yield event

        async for payload in stream_reply_events(tee()):
            payloads.append(payload)
        return raw, payloads

    return asyncio.run(run())


def test_planner_json_reaches_raw_events_but_not_client(monkeypatch):
    """
    Verifies the suspected bug and its fix: planner structured output is
    streamed as on_chat_model_stream events (raw), and the filter keeps
    it out of the user-facing token stream.
    """
    _patch(monkeypatch, plan=Plan(plan=["search"], tools=["web_search"]), plan_stream=True)

    raw, payloads = _collect_stream(_graph(), _human("weather?"), _config())

    planner_tokens = "".join(
        e["data"]["chunk"].content
        for e in raw
        if e["event"] == "on_chat_model_stream" and e["metadata"].get("langgraph_node") == "planner"
    )
    assert '"plan"' in planner_tokens  # the leak exists without filtering

    streamed_text = "".join(p["content"] for p in payloads if p["type"] == "token")
    assert '"plan"' not in streamed_text
    assert "{" not in streamed_text
    assert streamed_text == "Let me check.\n\nFinal answer here."


def test_tool_progress_event_emitted(monkeypatch):
    _patch(monkeypatch, plan=Plan(plan=["search"], tools=["web_search"]))

    _, payloads = _collect_stream(_graph(), _human("weather?"), _config())

    start = next(p for p in payloads if p["type"] == "tool")
    end = next(p for p in payloads if p["type"] == "tool_end")
    assert (start["name"], start["detail"]) == ("web_search", "weather")
    assert end == {"type": "tool_end", "id": start["id"], "ok": True}
    assert "results for weather" not in json.dumps(payloads)  # raw output stays server-side
    # Every payload is JSON-serialisable for SSE.
    for p in payloads:
        json.dumps(p)


def _event(kind, node, chunk_text=None, name=None):
    event = {"event": kind, "metadata": {"langgraph_node": node}, "data": {}}
    if chunk_text is not None:
        event["data"]["chunk"] = AIMessage(content=chunk_text)
    if name:
        event["name"] = name
    return event


async def _aiter(items):
    for item in items:
        yield item


def _filter(events):
    async def run():
        return [p async for p in stream_reply_events(_aiter(events))]

    return asyncio.run(run())


def test_filter_unit_drops_non_executor_and_separates_rounds():
    events = [
        _event("on_chat_model_start", "planner"),
        _event("on_chat_model_stream", "planner", '{"plan": []}'),
        _event("on_chat_model_end", "planner"),
        _event("on_chat_model_start", "executor"),
        _event("on_chat_model_stream", "executor", ""),          # tool-call chunk, no text
        _event("on_chat_model_end", "executor"),
        _event("on_tool_start", "tools", name="web_search"),
        _event("on_chat_model_start", "executor"),
        _event("on_chat_model_stream", "executor", "Hello"),
        _event("on_chat_model_stream", "executor", " world"),
        _event("on_chat_model_end", "executor"),
    ]

    assert _filter(events) == [
        {"type": "tool", "name": "web_search", "id": "", "detail": ""},
        {"type": "token", "content": "Hello"},
        {"type": "token", "content": " world"},
    ]


@pytest.mark.parametrize(
    "messages,accumulated,expected",
    [
        ([HumanMessage(content="hi"), AIMessage(content="answer")], "", "answer"),
        ([HumanMessage(content="hi")], "partial", "partial"),
        ([HumanMessage(content="hi")], "", "No response was generated."),
        ([], "", "No response was generated."),
    ],
)
def test_final_reply_never_echoes_user(messages, accumulated, expected):
    assert final_reply(messages, accumulated) == expected
