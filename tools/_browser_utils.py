"""Shared helpers for browser tool output sanitization and anti-bot loop protection."""

_BLOCK_MARKERS = (
    "google.com/sorry",
    "unusual traffic from your computer",
    "cf-turnstile",
    "attention required! | cloudflare",
    "verify you are human",
    "just a moment...",
    "checking if the site connection is secure",
    "access denied",
    "403 forbidden",
)


def format_browser_output(text: str, max_chars: int = 3500) -> str:
    """Truncate browser output cleanly and flag anti-bot/CAPTCHA walls so the LLM stops looping."""
    if not text:
        return "No content returned."

    lower = text.lower()
    blocked = any(marker in lower for marker in _BLOCK_MARKERS)

    snippet = text[:max_chars]
    if len(text) > max_chars:
        snippet += "\n... [truncated]"

    if blocked:
        return (
            "[BLOCKED: CAPTCHA / anti-bot wall detected on this page. "
            "Do NOT retry, reload, or click more links here. "
            "Use web_search for information lookup or tell the user the site blocked automated access.]\n\n"
            + snippet
        )
    return snippet
