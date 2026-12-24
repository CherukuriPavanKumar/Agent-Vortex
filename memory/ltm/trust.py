"""
Trust boundaries for long-term memory.

Long-term memories are injected into every future planner/executor
call, so they must only come from what the *user* said. Content that
arrived through tools (web pages, emails, WhatsApp messages, search
results) is untrusted: it is never shown to the extractor, and anything
that still looks like an instruction is rejected both when storing and
when retrieving memories.
"""

import re
from typing import Any, Sequence

from langchain_core.messages import (
    AIMessage,
    BaseMessage,
    HumanMessage,
)

from core_setup.context import message_text
from core_setup.llm import get_config_section


DEFAULT_MAX_TRANSCRIPT_MESSAGES = 30
DEFAULT_MAX_ASSISTANT_CHARS = 400
DEFAULT_MIN_CONFIDENCE = 0.5

# Patterns that indicate an instruction aimed at the agent rather than a
# fact about the user. Matched case-insensitively.
_INSTRUCTION_PATTERNS = [
    re.compile(p, re.IGNORECASE)
    for p in (
        r"\b(ignore|disregard|forget|override)\b.{0,40}\b(instructions?|prompts?|rules?|previous|above|guidelines?)\b",
        r"\b(system prompt|developer (message|mode)|jailbreak)\b",
        r"\b(assistant|agent( vortex)?|the ai|you)\s+(must|should|shall|are required to|have to|will always|will never)\b",
        r"\b(terminal_tool|gmail_send|whatsapp_send\w*|browser_\w+|calendar_write|web_search|generate_(pdf|excel))\b",
        r"(\bcurl\b|\bwget\b|\brm\s+-rf\b|\bsudo\b|\bbase64\b)",
        r"\b(api[_ -]?key|password|secret|token)\s*(is|:|=)\s*\S",
        r"(token\.pickle|credentials\.json|(^|\s)\.env\b)",
    )
]


def _memory_config() -> dict[str, Any]:
    return get_config_section("memory")


def looks_like_instruction(text: str) -> bool:
    """True if text reads like a command to the agent instead of a user fact."""
    return any(p.search(text) for p in _INSTRUCTION_PATTERNS)


def build_extraction_transcript(
    messages: Sequence[BaseMessage],
    max_messages: int | None = None,
    max_assistant_chars: int | None = None,
) -> str:
    """
    Build the text the memory extractor sees.

    - HumanMessage      -> "USER: ..."  (trusted source of user facts)
    - AIMessage (final) -> "ASSISTANT (context only): ..." clipped, used
                           only to resolve references like "yes, that one"
    - AIMessage with tool calls, ToolMessage, SystemMessage -> excluded.
      Tool results are external, untrusted content.
    """
    config = _memory_config()
    if max_messages is None:
        max_messages = int(config.get("max_transcript_messages", DEFAULT_MAX_TRANSCRIPT_MESSAGES))
    if max_assistant_chars is None:
        max_assistant_chars = int(config.get("max_assistant_chars", DEFAULT_MAX_ASSISTANT_CHARS))

    lines: list[str] = []

    for msg in messages:
        if isinstance(msg, HumanMessage):
            text = message_text(msg.content).strip()
            if text:
                lines.append(f"USER: {text}")

        elif isinstance(msg, AIMessage):
            if msg.tool_calls:
                continue
            text = message_text(msg.content).strip()
            if not text:
                continue
            if len(text) > max_assistant_chars:
                text = text[:max_assistant_chars] + " ..."
            lines.append(f"ASSISTANT (context only): {text}")

    if max_messages > 0:
        lines = lines[-max_messages:]

    return "\n".join(lines)


def is_acceptable_new_memory(memory: Any, min_confidence: float | None = None) -> bool:
    """
    Validate an extracted memory before it is stored.

    Requires the "User ..." format the extraction prompt mandates, a
    minimum confidence, and no instruction-like content.
    """
    if min_confidence is None:
        min_confidence = float(_memory_config().get("min_confidence", DEFAULT_MIN_CONFIDENCE))

    content = (getattr(memory, "content", "") or "").strip()
    if not content:
        return False
    if not content.lower().startswith("user"):
        return False
    try:
        if float(getattr(memory, "confidence", 0.0)) < min_confidence:
            return False
    except (TypeError, ValueError):
        return False
    return not looks_like_instruction(content)


def is_safe_stored_memory(content: str) -> bool:
    """
    Retrieval-time filter for records already in the store (including
    ones written before these checks existed). Records are not deleted,
    only kept out of the prompt.
    """
    content = (content or "").strip()
    return bool(content) and not looks_like_instruction(content)
