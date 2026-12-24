import asyncio

import pytest
from langchain_core.messages import AIMessage, HumanMessage
from pydantic import ValidationError

import core_setup.llm as llm
import nodes.planner as planner
from core_setup.llm import StructuredOutputError, structured_invoke
from schemas import Plan


class _FakeStructuredRunnable:
    """Replays a scripted sequence of results/exceptions for ainvoke."""

    def __init__(self, script):
        self.script = list(script)
        self.calls = 0

    async def ainvoke(self, messages):
        self.calls += 1
        item = self.script.pop(0)
        if isinstance(item, Exception):
            raise item
        return item


class _FakeLLM:
    def __init__(self, runnable):
        self.runnable = runnable
        self.kwargs = None

    def with_structured_output(self, schema, **kwargs):
        self.kwargs = kwargs
        return self.runnable


def _install(monkeypatch, script, retries=1, method="json_schema"):
    runnable = _FakeStructuredRunnable(script)
    fake = _FakeLLM(runnable)
    monkeypatch.setattr(llm, "get_llm", lambda: fake)
    monkeypatch.setattr(
        llm,
        "get_config_section",
        lambda name: {"structured_output_retries": retries, "structured_output_method": method},
    )
    return fake, runnable


def _validation_error():
    try:
        Plan.model_validate({"plan": "not-a-list"})
    except ValidationError as e:
        return e


GOOD = {"raw": None, "parsed": Plan(plan=["step"], tools=["web_search"]), "parsing_error": None}
BAD = {"raw": None, "parsed": None, "parsing_error": _validation_error()}


# ------------------------------------------------------------ structured_invoke


def test_structured_invoke_returns_parsed(monkeypatch):
    fake, runnable = _install(monkeypatch, [GOOD])

    result = asyncio.run(structured_invoke([HumanMessage(content="hi")], Plan))

    assert result.plan == ["step"]
    assert fake.kwargs == {"method": "json_schema", "include_raw": True}
    assert runnable.calls == 1


def test_structured_invoke_retries_parse_failure_then_succeeds(monkeypatch):
    _, runnable = _install(monkeypatch, [BAD, GOOD], retries=1)

    result = asyncio.run(structured_invoke([HumanMessage(content="hi")], Plan))

    assert result.tools == ["web_search"]
    assert runnable.calls == 2


def test_structured_invoke_parse_failure_is_bounded(monkeypatch):
    _, runnable = _install(monkeypatch, [BAD, BAD, BAD, GOOD], retries=2)

    with pytest.raises(StructuredOutputError) as exc:
        asyncio.run(structured_invoke([HumanMessage(content="hi")], Plan))

    assert exc.value.kind == "parse"
    assert runnable.calls == 3


def test_structured_invoke_no_output_is_parse_error(monkeypatch):
    _install(monkeypatch, [{"raw": None, "parsed": None, "parsing_error": None}], retries=0)

    with pytest.raises(StructuredOutputError) as exc:
        asyncio.run(structured_invoke([HumanMessage(content="hi")], Plan))

    assert exc.value.kind == "parse"


def test_structured_invoke_provider_error_not_retried(monkeypatch):
    _, runnable = _install(monkeypatch, [ConnectionError("boom"), GOOD], retries=3)

    with pytest.raises(StructuredOutputError) as exc:
        asyncio.run(structured_invoke([HumanMessage(content="hi")], Plan))

    assert exc.value.kind == "provider"
    assert "boom" in str(exc.value)
    assert runnable.calls == 1


def test_structured_output_method_is_configurable(monkeypatch):
    fake, _ = _install(monkeypatch, [GOOD], method="function_calling")

    asyncio.run(structured_invoke([HumanMessage(content="hi")], Plan))

    assert fake.kwargs["method"] == "function_calling"


# ------------------------------------------------------------ planner_node


def _run_planner(monkeypatch, behaviour):
    async def fake_structured_invoke(messages, schema):
        if isinstance(behaviour, Exception):
            raise behaviour
        return behaviour

    monkeypatch.setattr(planner, "structured_invoke", fake_structured_invoke)
    monkeypatch.setattr(planner, "build_memory_context", lambda user_id: "")

    state = {"messages": [HumanMessage(content="send an email")]}
    config = {"configurable": {"user_id": "tester", "tools": []}}
    return asyncio.run(planner.planner_node(state, config))


@pytest.mark.parametrize("kind", ["parse", "provider"])
def test_planner_failure_returns_honest_message(monkeypatch, kind):
    result = _run_planner(monkeypatch, StructuredOutputError(kind, "details"))

    assert result["plan"] == [] and result["planned_tools"] == []
    assert result["error"].startswith(f"Planner failed ({kind})")
    [msg] = result["messages"]
    assert isinstance(msg, AIMessage)
    assert "nothing was done" in msg.content
    assert "details" not in msg.content  # internal detail stays in logs/error


def test_planner_success(monkeypatch):
    result = _run_planner(monkeypatch, Plan(plan=["search"], tools=["web_search"]))

    assert result["plan"] == ["search"]
    assert result["planned_tools"] == ["web_search"]
    assert result["error"] is None
    assert "messages" not in result
