"""
Shared fixtures. No test touches the network, PostgreSQL or a real LLM:
the store is LangGraph's InMemoryStore, the checkpointer InMemorySaver,
and model calls are replaced with fakes.
"""

import os
from contextlib import contextmanager

import pytest
from langgraph.store.memory import InMemoryStore

# Modules read these lazily; set harmless values so nothing reaches for
# real services if a fake is missed.
# Live-model integration tests (VORTEX_IT_LLM=1) need the real key from .env.
os.environ.setdefault("DATABASE_URL", "postgresql://test:test@127.0.0.1:1/none")
if os.environ.get("VORTEX_IT_LLM") != "1":
    os.environ.setdefault("OPENROUTER_API_KEY", "test-key")


@pytest.fixture
def memory_store(monkeypatch):
    """Route all long-term-memory store access to one InMemoryStore."""
    store = InMemoryStore()

    @contextmanager
    def _get_store():
        yield store

    import memory.ltm.retrieval as retrieval
    import memory.ltm.store_memory as store_memory

    monkeypatch.setattr(retrieval, "get_store", _get_store)
    monkeypatch.setattr(store_memory, "get_store", _get_store)
    return store
