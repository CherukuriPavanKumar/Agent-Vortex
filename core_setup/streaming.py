"""
Translate LangGraph `astream_events(version="v2")` output into the SSE
payloads served by /api/chat/{id}/stream.

Under astream_events every chat-model call in the graph streams, not
just the user-facing one. In particular the planner's structured-output
call (json_schema mode) streams its raw JSON ({"plan": [...], ...}) as
content tokens. Only the executor's text is the assistant's reply, so
only it is forwarded as "token" events.

Events produced (clients ignore types they do not know):
  {"type": "token", "content": str}   executor text
  {"type": "tool",  "name": str, "id": str, "detail": str}
                                      a tool started
  {"type": "tool_end", "id": str, "ok": bool, "file"?: {"kind", "name"}}
                                      that tool finished

Raw tool output is never sent.
"""

from typing import Any, AsyncIterator, Sequence

from langchain_core.messages import BaseMessage, HumanMessage

from core_setup.files import generated_file
from core_setup.history import describe_call


USER_FACING_NODE = "executor"

# Inserted between text from successive executor rounds of a tool loop,
# so "Let me check that." and the final answer don't run together.
ROUND_SEPARATOR = "\n\n"


def normalize_content(content: Any) -> str:
    """Normalize LLM response content to a plain string."""
    if isinstance(content, str):
        return content
    if isinstance(content, list):
        parts = []
        for item in content:
            if isinstance(item, str):
                parts.append(item)
            elif isinstance(item, dict) and "text" in item:
                parts.append(item["text"])
            else:
                parts.append(str(item))
        return "\n".join(parts)
    return str(content)


def _event_node(event: dict) -> str | None:
    return (event.get("metadata") or {}).get("langgraph_node")


def _chunk_text(chunk: Any) -> str:
    content = getattr(chunk, "content", None)
    if isinstance(content, str):
        return content
    if isinstance(content, list):
        return "".join(
            item.get("text", "")
            for item in content
            if isinstance(item, dict) and item.get("type") == "text"
        )
    return ""


def _tool_end(event: dict) -> dict:
    output = (event.get("data") or {}).get("output")
    payload = {
        "type": "tool_end",
        "id": event.get("run_id", ""),
        "ok": event["event"] == "on_tool_end"
        and getattr(output, "status", "success") != "error",
    }
    content = getattr(output, "content", output)
    file = generated_file(event.get("name", ""), normalize_content(content))
    if file:
        payload["file"] = file
    return payload


async def stream_reply_events(
    events: AsyncIterator[dict],
) -> AsyncIterator[dict]:
    """Yield SSE payload dicts for the user-facing parts of a graph run."""
    round_had_text = False
    needs_separator = False

    async for event in events:
        kind = event.get("event")
        node = _event_node(event)

        if kind == "on_tool_start":
            yield {
                "type": "tool",
                "name": event.get("name", ""),
                "id": event.get("run_id", ""),
                "detail": describe_call((event.get("data") or {}).get("input")),
            }
            continue

        if kind in ("on_tool_end", "on_tool_error"):
            yield _tool_end(event)
            continue

        if node != USER_FACING_NODE:
            continue

        if kind == "on_chat_model_start":
            round_had_text = False

        elif kind == "on_chat_model_stream":
            text = _chunk_text((event.get("data") or {}).get("chunk"))
            if not text:
                continue
            if needs_separator:
                text = ROUND_SEPARATOR + text
                needs_separator = False
            round_had_text = True
            yield {"type": "token", "content": text}

        elif kind == "on_chat_model_end":
            if round_had_text:
                needs_separator = True


def final_reply(
    messages: Sequence[BaseMessage],
    accumulated: str,
) -> str:
    """
    Text for the terminal "done" event.

    The last state message is the reply, unless the run ended without
    producing one, in which case it is the user's own message and must
    not be echoed back as the assistant's answer.
    """
    if messages and not isinstance(messages[-1], HumanMessage):
        return normalize_content(messages[-1].content)
    return accumulated or "No response was generated."
