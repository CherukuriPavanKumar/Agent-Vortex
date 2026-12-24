"""
User-facing error messages for the API.

Exception text can contain internal details (connection strings, file
paths, provider responses, prompt fragments), so API clients only get a
generic message plus a short reference. The full traceback is logged
server-side under the same reference, so a report like "error ref
3f9c2a1b" can be matched to the log line.
"""

import logging
import uuid

logger = logging.getLogger("agent_vortex.errors")

GENERIC_ERROR = "Something went wrong while processing your request."


def new_error_ref() -> str:
    return uuid.uuid4().hex[:8]


def public_error(
    exc: BaseException,
    context: str,
    message: str = GENERIC_ERROR,
) -> str:
    """
    Log `exc` with its traceback and return a sanitised message for the
    client. Call from inside an `except` block.
    """
    ref = new_error_ref()
    logger.error(
        "[%s] %s failed: %s: %s",
        ref,
        context,
        type(exc).__name__,
        exc,
        exc_info=exc,
    )
    return f"{message} (error ref {ref})"


def public_state_error(
    detail: str,
    context: str,
    message: str = GENERIC_ERROR,
) -> str:
    """Like public_error, for a failure recorded as text in graph state."""
    ref = new_error_ref()
    logger.error("[%s] %s: %s", ref, context, detail)
    return f"{message} (error ref {ref})"
