import asyncio
import os
import signal

from langchain.tools import tool


async def run_shell(command: str) -> str:
    """
    Run a shell command and return its combined output. If the caller is
    cancelled (the user pressed Stop), the command and everything it
    started are killed.
    """
    process = await asyncio.create_subprocess_shell(
        command,
        stdin=asyncio.subprocess.DEVNULL,
        stdout=asyncio.subprocess.PIPE,
        stderr=asyncio.subprocess.STDOUT,
        start_new_session=True,  # own process group, so children die too
    )
    try:
        output, _ = await process.communicate()
    except asyncio.CancelledError:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        await process.wait()
        raise
    return output.decode(errors="replace")


@tool
async def terminal_tool(command: str):
    """
    Execute Linux shell commands for:
    - filesystem operations
    - project setup
    - package management
    - system inspection
    - git operations

    Rules:
    Do NOT use this tool for:
    - web scraping
    - webpage extraction
    - webpage understanding
    - HTML parsing
    - browser automation

    Use browser tools for all web-related tasks.

    - Prefer single combined commands.
    - Avoid unnecessary command repetition.
    - Avoid Destructive Operations like deleting etc
    - Use shell chaining when appropriate.
    - Do not use terminal commands for reasoning.
    - Use terminal only for execution and filesystem operations.
    """

    return await run_shell(command)
