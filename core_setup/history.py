"""
Turn checkpointed graph messages into what the web console displays.

The graph stores tool calls and raw tool output as messages of their own.
Here each user message is followed by at most one assistant entry, holding
the assistant's text plus a list of steps (the tools it used). Raw tool
output is never included.
"""

from typing import Any, Sequence

from langchain_core.messages import AIMessage, BaseMessage, HumanMessage, ToolMessage

from core_setup.context import message_text
from core_setup.files import generated_file

MAX_DETAIL_CHARS = 120
STOPPED_NOTE = "*Stopped before finishing.*"

# The argument that best says what a call is about, in order of preference.
_DETAIL_KEYS = (
    "command", "query", "url", "to", "contact_name", "chat_name",
    "output_path", "summary", "name", "action",
)


def describe_call(args: Any) -> str:
    """Short description of a tool call from its arguments, or ""."""
    if not isinstance(args, dict):
        return ""
    for key in _DETAIL_KEYS:
        value = args.get(key)
        if isinstance(value, str) and value.strip():
            text = " ".join(value.split())
            if len(text) > MAX_DETAIL_CHARS:
                text = text[: MAX_DETAIL_CHARS - 1] + "…"
            return text
    return ""


def build_history(messages: Sequence[BaseMessage], running: bool = False) -> list[dict]:
    """
    Messages for display: {"role", "content"} plus "steps" on assistant
    entries. A call without a result is "running" if it belongs to the
    current turn of an active run, otherwise "stopped".
    """
    history: list[dict] = []
    steps_by_id: dict[str, dict] = {}

    for message in messages:
        if isinstance(message, HumanMessage):
            history.append({"role": "user", "content": message_text(message.content)})
            continue

        if isinstance(message, AIMessage):
            if not history or history[-1]["role"] != "assistant":
                history.append({"role": "assistant", "content": "", "steps": []})
            entry = history[-1]
            text = message_text(message.content).strip()
            if text:
                entry["content"] = f"{entry['content']}\n\n{text}".strip()
            for call in message.tool_calls:
                step = {
                    "id": call["id"],
                    "name": call["name"],
                    "detail": describe_call(call["args"]),
                    "status": "stopped",
                }
                entry["steps"].append(step)
                steps_by_id[call["id"]] = step
            continue

        if isinstance(message, ToolMessage):
            step = steps_by_id.get(message.tool_call_id)
            if step is None:
                continue
            if message.additional_kwargs.get("stopped"):
                continue
            step["status"] = "error" if message.status == "error" else "done"
            file = generated_file(step["name"], message_text(message.content))
            if file:
                step["file"] = file

    if running and history and history[-1]["role"] == "assistant":
        for step in history[-1]["steps"]:
            if step["status"] == "stopped":
                step["status"] = "running"

    return [
        entry for entry in history
        if entry["role"] == "user" or entry["content"] or entry["steps"]
    ]


def stop_messages(messages: Sequence[BaseMessage], partial_text: str = "") -> list[BaseMessage]:
    """
    Messages that close a turn the user stopped: a result for every
    unanswered tool call, then a note with any text already shown.
    """
    answered = {m.tool_call_id for m in messages if isinstance(m, ToolMessage)}
    closing: list[BaseMessage] = [
        ToolMessage(
            content="Stopped by the user. This may or may not have completed.",
            tool_call_id=call["id"],
            name=call["name"],
            status="error",
            additional_kwargs={"stopped": True},
        )
        for m in messages
        if isinstance(m, AIMessage)
        for call in m.tool_calls
        if call["id"] not in answered
    ]
    text = partial_text.strip()
    closing.append(AIMessage(content=f"{text}\n\n{STOPPED_NOTE}" if text else STOPPED_NOTE))
    return closing
