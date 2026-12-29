"""
Active agent runs, one per conversation.

A run is a background task that pushes SSE payloads to a queue, so it can
be stopped from another request and can outlive the client that started it.
"""

import asyncio
from typing import AsyncIterator, Awaitable, Callable

from core_setup.errors import public_error

# After one of these the agent has nothing left to do for this turn.
TERMINAL_EVENTS = {"done", "interrupt", "error"}

OnStop = Callable[[str], Awaitable[str]]


class Run:
    def __init__(self) -> None:
        self.queue: asyncio.Queue[dict | None] = asyncio.Queue()
        self.task: asyncio.Task | None = None
        self.stop_requested = False


_active: dict[str, Run] = {}
_tasks: set[asyncio.Task] = set()  # asyncio itself only keeps weak references


def is_running(conversation_id: str) -> bool:
    return conversation_id in _active


def _release(conversation_id: str, run: Run) -> None:
    if _active.get(conversation_id) is run:
        del _active[conversation_id]


async def _drive(
    run: Run,
    conversation_id: str,
    events: AsyncIterator[dict],
    on_stop: OnStop,
) -> None:
    text = ""  # streamed since the last tool call, so not yet checkpointed
    try:
        async for payload in events:
            if payload["type"] == "token":
                text += payload["content"]
            elif payload["type"] == "tool":
                text = ""
            elif payload["type"] in TERMINAL_EVENTS:
                _release(conversation_id, run)
            run.queue.put_nowait(payload)
    except asyncio.CancelledError:
        if not run.stop_requested:
            raise
        run.task.uncancel()
        try:
            content = await on_stop(text)
            run.queue.put_nowait({"type": "stopped", "content": content})
        except Exception as e:
            run.queue.put_nowait(
                {"type": "error", "content": public_error(e, f"Stop {conversation_id}")}
            )
    except Exception as e:
        run.queue.put_nowait(
            {"type": "error", "content": public_error(e, f"Run {conversation_id}")}
        )
    finally:
        _release(conversation_id, run)
        run.queue.put_nowait(None)


def start_run(conversation_id: str, events: AsyncIterator[dict], on_stop: OnStop) -> Run:
    """Start consuming `events` in the background. Call from the event loop."""
    run = Run()
    _active[conversation_id] = run
    run.task = asyncio.create_task(_drive(run, conversation_id, events, on_stop))
    _tasks.add(run.task)
    run.task.add_done_callback(_tasks.discard)
    return run


async def follow_run(run: Run, keep_running: bool) -> AsyncIterator[dict]:
    """
    Yield the run's payloads. If the client goes away, the run is
    cancelled unless keep_running is set.
    """
    try:
        while (payload := await run.queue.get()) is not None:
            yield payload
    finally:
        if not keep_running and not run.task.done():
            run.task.cancel()


async def stop_run(conversation_id: str) -> bool:
    """Stop the active run and wait until it has wound down."""
    run = _active.get(conversation_id)
    if run is None:
        return False
    if not run.stop_requested:
        run.stop_requested = True
        run.task.cancel()
    await asyncio.wait({run.task})
    return True
