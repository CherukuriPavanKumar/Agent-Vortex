"""
Context management for model calls.

The checkpointer keeps the full conversation; this module only decides
what slice of it is *sent* to the model on each call.

Rules:
  - The current turn (the latest HumanMessage and everything after it:
    AI tool calls and their ToolMessages) is always sent in full. The
    executor needs it to finish the tool loop, and the tools already
    cap their own output size.
  - Earlier turns are fitted into a token budget, newest first, and
    always start on a HumanMessage so no ToolMessage is ever separated
    from the AI tool call that produced it.
  - ToolMessages from earlier turns are shortened: the assistant's
    reply to them is still in the history, so the raw output is rarely
    needed again.
  - Earlier turns that were interrupted mid tool loop (e.g. a tool
    raised) can leave an AI tool call with no ToolMessage. Providers
    reject such a history, so unanswered calls are removed from earlier
    turns before sending.

Token counts are approximate (characters / 4), which is good enough for
budgeting and needs no tokenizer dependency.
"""

from dataclasses import dataclass
from typing import Any, Sequence

from langchain_core.messages import (
    AIMessage,
    BaseMessage,
    HumanMessage,
    ToolMessage,
)
from langchain_core.messages.utils import (
    count_tokens_approximately,
    trim_messages,
)

from core_setup.llm import get_config_section


TRUNCATION_MARKER = "\n... [older tool output truncated]"


@dataclass(frozen=True)
class ContextLimits:
    planner_history_tokens: int = 4000
    executor_history_tokens: int = 12000
    old_tool_output_chars: int = 800


def load_context_limits() -> ContextLimits:
    """Read the `context:` section of config.yaml, falling back to defaults."""
    section = get_config_section("context")
    defaults = ContextLimits()

    def _int(key: str) -> int:
        value = section.get(key, getattr(defaults, key))
        try:
            return max(0, int(value))
        except (TypeError, ValueError):
            return getattr(defaults, key)

    return ContextLimits(
        planner_history_tokens=_int("planner_history_tokens"),
        executor_history_tokens=_int("executor_history_tokens"),
        old_tool_output_chars=_int("old_tool_output_chars"),
    )


def _last_human_index(messages: Sequence[BaseMessage]) -> int | None:
    for idx in range(len(messages) - 1, -1, -1):
        if isinstance(messages[idx], HumanMessage):
            return idx
    return None


def message_text(content: Any) -> str:
    """Plain text of a message's content (string or list of text blocks)."""
    if isinstance(content, str):
        return content
    if isinstance(content, list):
        parts = []
        for item in content:
            if isinstance(item, str):
                parts.append(item)
            elif (
                isinstance(item, dict)
                and item.get("type", "text") == "text"
                and "text" in item
            ):
                parts.append(str(item["text"]))
        return "\n".join(parts)
    return str(content)


def shorten_tool_message(
    message: ToolMessage,
    max_chars: int,
) -> ToolMessage:
    """Return a copy of a ToolMessage whose content is at most max_chars."""
    text = message_text(message.content)
    if len(text) <= max_chars:
        return message
    return message.model_copy(
        update={"content": text[:max_chars] + TRUNCATION_MARKER}
    )


def drop_unanswered_tool_calls(
    messages: Sequence[BaseMessage],
) -> list[BaseMessage]:
    """
    Remove tool calls that have no ToolMessage, and ToolMessages that
    have no tool call. An AIMessage left without calls is kept only if
    it has text.
    """
    answered = {
        m.tool_call_id for m in messages if isinstance(m, ToolMessage)
    }
    issued: set[str] = set()
    result: list[BaseMessage] = []

    for m in messages:
        if isinstance(m, AIMessage) and m.tool_calls:
            kept = [tc for tc in m.tool_calls if tc.get("id") in answered]
            issued |= {tc.get("id") for tc in kept}
            if len(kept) == len(m.tool_calls):
                result.append(m)
            elif kept or message_text(m.content).strip():
                # Provider serialisers fall back to the raw
                # additional_kwargs["tool_calls"] when tool_calls is empty,
                # so filter that copy too.
                kept_ids = {tc.get("id") for tc in kept}
                extra = dict(m.additional_kwargs)
                if "tool_calls" in extra:
                    raw = [
                        tc for tc in extra["tool_calls"]
                        if tc.get("id") in kept_ids
                    ]
                    if raw:
                        extra["tool_calls"] = raw
                    else:
                        extra.pop("tool_calls")
                result.append(
                    m.model_copy(
                        update={
                            "tool_calls": kept,
                            "invalid_tool_calls": [],
                            "additional_kwargs": extra,
                        }
                    )
                )
            continue

        if isinstance(m, ToolMessage) and m.tool_call_id not in issued:
            continue

        result.append(m)

    return result


def build_model_context(
    messages: Sequence[BaseMessage],
    history_tokens: int,
    old_tool_output_chars: int,
) -> list[BaseMessage]:
    """
    Return the messages to send to the model.

    history_tokens bounds the earlier turns only; the current turn is
    never trimmed.
    """
    messages = list(messages)
    split = _last_human_index(messages)

    if split is None:
        # No user turn found (should not happen in practice): leave as is.
        return messages

    history = messages[:split]
    current_turn = messages[split:]

    if not history or history_tokens <= 0:
        return current_turn

    history = [
        shorten_tool_message(m, old_tool_output_chars)
        if isinstance(m, ToolMessage)
        else m
        for m in drop_unanswered_tool_calls(history)
    ]

    trimmed = trim_messages(
        history,
        max_tokens=history_tokens,
        token_counter=count_tokens_approximately,
        strategy="last",
        start_on="human",
        allow_partial=False,
    )

    return [*trimmed, *current_turn]
