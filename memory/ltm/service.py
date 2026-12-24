from memory.ltm.extractor import extract_memories
from memory.ltm.retrieval import get_all_memories
from memory.ltm.store_memory import (
    get_extraction_marker,
    normalize_memory_content,
    set_extraction_marker,
    store_memory,
)
from memory.ltm.trust import build_extraction_transcript, is_acceptable_new_memory


def _conversation_marker(messages) -> str:
    """Identifies the conversation's current end (last message id + count)."""
    last_id = getattr(messages[-1], "id", None) or ""
    return f"{len(messages)}:{last_id}"


async def extract_and_store_memories(
    messages,
    user_id: str = "default_user",
    thread_id: str | None = None,
):
    """
    Standalone service to extract memories from a conversation transcript and store them.

    Only what the user said is used as a source of facts (see
    memory/ltm/trust.py); tool output is never shown to the extractor.
    Limits processing to the most recent turns to avoid huge prompts.
    When thread_id is given, a conversation that has not changed since its
    last successful extraction is skipped (no LLM call).
    Does not crash on LLM or quota failures.
    """
    print("\n[LTM] Running background memory extraction...")

    if not messages:
        print("[LTM] No messages to process.")
        return

    marker = _conversation_marker(messages)
    if thread_id:
        try:
            if get_extraction_marker(user_id, thread_id) == marker:
                print("[LTM] No new messages since last extraction. Skipping.")
                return
        except Exception as e:
            print(f"[LTM Warning] Could not read extraction marker: {e}")

    # 1. Build a transcript of user-authored content (plus clipped
    #    assistant replies for reference resolution only).
    conversation_text = build_extraction_transcript(messages)

    if "USER:" not in conversation_text:
        print("[LTM] No user-authored content. Skipping.")
        _mark_done(user_id, thread_id, marker)
        return

    # 2. Run extractor safely
    try:
        memory_result = await extract_memories(conversation_text)
    except Exception as e:
        print(f"[LTM Error] Extraction failed: {e}")
        return

    if not memory_result or not memory_result.memories:
        print("[LTM] No persistent memories detected.")
        _mark_done(user_id, thread_id, marker)
        return

    # 3. Deduplicate against ALL stored memories (not just one page)
    try:
        existing = get_all_memories(user_id)
        existing_contents = {
            normalize_memory_content((m.value or {}).get("content", ""))
            for m in existing
        }
    except Exception as e:
        print(f"[LTM Error] Failed to fetch existing memories for deduplication: {e}")
        return

    # 4. Validate and store
    stored_count = 0
    rejected_count = 0
    store_failed = False
    for memory in memory_result.memories:
        if not is_acceptable_new_memory(memory):
            rejected_count += 1
            continue

        content = normalize_memory_content(memory.content)

        if content in existing_contents:
            continue

        try:
            store_memory(user_id, memory)
            stored_count += 1
            existing_contents.add(content)  # Prevent duplicates within the same batch
        except Exception as e:
            print(f"[LTM Error] Failed to store memory '{memory.content}': {e}")
            store_failed = True
            continue

    if rejected_count:
        print(f"[LTM] Rejected {rejected_count} memories (format, confidence or instruction-like content).")
    print(f"[LTM] Extraction complete. Stored {stored_count} new memories.")

    # Only mark the conversation as processed if nothing was lost, so a
    # failed write is retried on the next extraction.
    if not store_failed:
        _mark_done(user_id, thread_id, marker)


def _mark_done(user_id: str, thread_id: str | None, marker: str) -> None:
    if not thread_id:
        return
    try:
        set_extraction_marker(user_id, thread_id, marker)
    except Exception as e:
        print(f"[LTM Warning] Could not save extraction marker: {e}")
