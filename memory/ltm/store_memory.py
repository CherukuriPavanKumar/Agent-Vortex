import hashlib
import re

from memory.ltm.store import get_store


def memory_namespace(user_id) -> tuple[str, str, str]:
    return ("users", user_id, "memories")


def extraction_state_namespace(user_id) -> tuple[str, str, str]:
    # Sibling of the memories namespace, so memory searches never see it.
    return ("users", user_id, "memory_extraction")


def normalize_memory_content(content: str) -> str:
    """
    Canonical form used for duplicate detection:
    lowercase, unified apostrophes, collapsed whitespace, no trailing
    punctuation. "User's name is Pavan." == "user’s  name is pavan"
    """
    text = (content or "").replace("\u2019", "'").replace("\u2018", "'")
    text = re.sub(r"\s+", " ", text).strip().lower()
    return text.rstrip(".!;, ")


def memory_key(content: str) -> str:
    """Deterministic store key derived from the normalized content."""
    digest = hashlib.sha256(
        normalize_memory_content(content).encode("utf-8")
    ).hexdigest()
    return f"mem-{digest[:32]}"


def store_memory(user_id, memory):
    """
    Upsert a memory under a content-derived key, so storing the same
    fact twice overwrites rather than duplicates. Records written before
    this change keep their random UUID keys and are left untouched.
    """
    with get_store() as store:
        store.put(
            memory_namespace(user_id),
            memory_key(memory.content),
            {
                "memory_type": memory.memory_type,
                "content": memory.content,
                "confidence": memory.confidence,
            },
        )


def get_extraction_marker(user_id, thread_id: str) -> str | None:
    """Marker of the conversation state last processed for this thread."""
    with get_store() as store:
        item = store.get(extraction_state_namespace(user_id), str(thread_id))
    return (item.value or {}).get("marker") if item else None


def set_extraction_marker(user_id, thread_id: str, marker: str) -> None:
    with get_store() as store:
        store.put(
            extraction_state_namespace(user_id),
            str(thread_id),
            {"marker": marker},
        )
