from langchain_core.messages import AIMessage, HumanMessage, ToolMessage

from core_setup.context import (
    TRUNCATION_MARKER,
    ContextLimits,
    build_model_context,
    load_context_limits,
)


def _turn(i, tool_output="result"):
    """One complete turn: user -> tool call -> tool result -> answer."""
    call_id = f"call-{i}"
    return [
        HumanMessage(content=f"question {i}"),
        AIMessage(content="", tool_calls=[{"name": "web_search", "args": {"query": str(i)}, "id": call_id}]),
        ToolMessage(content=tool_output, tool_call_id=call_id),
        AIMessage(content=f"answer {i}"),
    ]


def _assert_tool_pairs_intact(messages):
    """Every ToolMessage must follow an AIMessage that issued its call."""
    issued = set()
    for m in messages:
        if isinstance(m, AIMessage):
            issued |= {tc["id"] for tc in m.tool_calls}
        if isinstance(m, ToolMessage):
            assert m.tool_call_id in issued, f"orphan ToolMessage {m.tool_call_id}"


def test_short_history_is_unchanged():
    messages = _turn(1) + [HumanMessage(content="next")]
    assert build_model_context(messages, history_tokens=10_000, old_tool_output_chars=800) == messages


def test_long_history_is_trimmed_to_recent_turns():
    messages = []
    for i in range(40):
        messages += _turn(i, tool_output="x" * 500)
    messages.append(HumanMessage(content="latest question"))

    result = build_model_context(messages, history_tokens=300, old_tool_output_chars=100)

    assert len(result) < len(messages)
    assert result[-1].content == "latest question"
    assert isinstance(result[0], HumanMessage)          # starts on a user turn
    assert result[-2].content == "answer 39"            # most recent history kept
    assert all(m.content != "question 0" for m in result)
    _assert_tool_pairs_intact(result)


def test_current_turn_is_never_trimmed_or_shortened():
    """Ongoing tool loop: the latest tool output must reach the executor intact."""
    big = "y" * 20_000
    history = _turn(0, tool_output="z" * 5000)
    current = [
        HumanMessage(content="do the thing"),
        AIMessage(content="", tool_calls=[{"name": "browser_read", "args": {}, "id": "cur"}]),
        ToolMessage(content=big, tool_call_id="cur"),
    ]

    result = build_model_context(history + current, history_tokens=10, old_tool_output_chars=50)

    assert result[-3:] == current
    assert result[-1].content == big
    _assert_tool_pairs_intact(result)


def test_old_tool_outputs_are_shortened():
    messages = _turn(0, tool_output="a" * 5000) + [HumanMessage(content="next")]

    result = build_model_context(messages, history_tokens=100_000, old_tool_output_chars=200)
    tool_msgs = [m for m in result if isinstance(m, ToolMessage)]

    assert len(tool_msgs) == 1
    assert tool_msgs[0].content == "a" * 200 + TRUNCATION_MARKER
    assert tool_msgs[0].tool_call_id == "call-0"
    # The checkpointed original is not mutated.
    assert messages[2].content == "a" * 5000


def test_zero_budget_sends_only_current_turn():
    messages = _turn(0) + [HumanMessage(content="now")]
    assert build_model_context(messages, history_tokens=0, old_tool_output_chars=800) == [messages[-1]]


def test_context_limits_from_config(monkeypatch):
    import core_setup.context as ctx

    monkeypatch.setattr(
        ctx,
        "get_config_section",
        lambda name: {"planner_history_tokens": 111, "executor_history_tokens": "222", "old_tool_output_chars": "bad"},
    )
    limits = load_context_limits()

    assert limits.planner_history_tokens == 111
    assert limits.executor_history_tokens == 222
    assert limits.old_tool_output_chars == ContextLimits().old_tool_output_chars


def test_context_limits_defaults_when_section_missing(monkeypatch):
    import core_setup.context as ctx

    monkeypatch.setattr(ctx, "get_config_section", lambda name: {})
    assert load_context_limits() == ContextLimits()


# ------------------------------------------------------------ orphan tool calls


def _openai_payload(messages):
    from langchain_openai.chat_models.base import _convert_message_to_dict

    return [_convert_message_to_dict(m) for m in messages]


def _crashed_turn():
    """A previous turn where a tool raised: the call has no ToolMessage."""
    raw = [{"id": "dead", "type": "function", "function": {"name": "web_search", "arguments": "{}"}}]
    return [
        HumanMessage(content="old question"),
        AIMessage(
            content="",
            tool_calls=[{"name": "web_search", "args": {}, "id": "dead"}],
            additional_kwargs={"tool_calls": raw},
        ),
    ]


def test_unanswered_tool_call_removed_from_history_payload():
    """Regression: a crashed tool loop left a call the provider would reject."""
    messages = _crashed_turn() + _turn(1) + [HumanMessage(content="now")]

    result = build_model_context(messages, history_tokens=100_000, old_tool_output_chars=800)
    payload = _openai_payload(result)

    assert "dead" not in str(payload)
    assert [m.content for m in result if isinstance(m, HumanMessage)] == ["old question", "question 1", "now"]
    _assert_tool_pairs_intact(result)


def test_partially_answered_call_keeps_answered_part_and_text():
    raw = [
        {"id": "ok", "type": "function", "function": {"name": "web_search", "arguments": "{}"}},
        {"id": "dead", "type": "function", "function": {"name": "gmail_send", "arguments": "{}"}},
    ]
    messages = [
        HumanMessage(content="q"),
        AIMessage(
            content="Working on it",
            tool_calls=[
                {"name": "web_search", "args": {}, "id": "ok"},
                {"name": "gmail_send", "args": {}, "id": "dead"},
            ],
            additional_kwargs={"tool_calls": raw},
        ),
        ToolMessage(content="r", tool_call_id="ok"),
        HumanMessage(content="now"),
    ]

    result = build_model_context(messages, history_tokens=100_000, old_tool_output_chars=800)
    payload = _openai_payload(result)

    assert "dead" not in str(payload)
    assert payload[1]["tool_calls"][0]["id"] == "ok"
    assert payload[1]["content"] == "Working on it"
    _assert_tool_pairs_intact(result)


def test_current_turn_tool_calls_untouched_even_if_pending():
    """Mid-loop the executor's own pending call must not be removed."""
    current = [
        HumanMessage(content="now"),
        AIMessage(content="", tool_calls=[{"name": "web_search", "args": {}, "id": "pending"}]),
    ]
    result = build_model_context(_turn(0) + current, history_tokens=100_000, old_tool_output_chars=800)
    assert result[-2:] == current
