from core_setup.llm import get_config_section
from memory.ltm.store import get_store
from memory.ltm.store_memory import memory_namespace


# Memories injected into the prompt per call. PostgresStore.search
# silently defaults to 10 when no limit is passed, so it is always
# explicit here.
DEFAULT_MAX_RETRIEVED = 50

# Page size used when reading every memory (for deduplication).
_PAGE_SIZE = 100


def _max_retrieved() -> int:
    value = get_config_section("memory").get("max_retrieved", DEFAULT_MAX_RETRIEVED)
    try:
        return max(1, int(value))
    except (TypeError, ValueError):
        return DEFAULT_MAX_RETRIEVED


def get_memories(user_id, limit: int | None = None):
    """
    Return up to `limit` memories (default: memory.max_retrieved in
    config.yaml), most recently updated first.
    """
    if limit is None:
        limit = _max_retrieved()

    with get_store() as store:
        return store.search(memory_namespace(user_id), limit=limit)


def get_all_memories(user_id):
    """Return every stored memory for the user, reading in pages."""
    results = []
    offset = 0

    with get_store() as store:
        while True:
            page = store.search(
                memory_namespace(user_id),
                limit=_PAGE_SIZE,
                offset=offset,
            )
            results.extend(page)
            if len(page) < _PAGE_SIZE:
                break
            offset += _PAGE_SIZE

    return results
