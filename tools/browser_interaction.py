from langchain.tools import tool
from core_setup.mcp_client import call_browser_tool
from tools._browser_utils import format_browser_output


@tool
async def browser_interaction(
    action: str,
    target: str | None = None,
    text: str | None = None,
    key: str | None = None,
    submit: bool = True,
):
    """
    Interact with elements on the currently open webpage in the browser.

    Actions:
    - "click": click an element (requires 'target' ref from snapshot)
    - "hover": hover over an element (requires 'target' ref)
    - "type": type text into an input field (requires 'target' and 'text'; submits Enter by default)
    - "press_key": press a keyboard key (requires 'key', e.g. "Enter", "Tab")
    """
    try:
        if action == "click":
            res = await call_browser_tool("browser_click", {"target": target})
        elif action == "hover":
            res = await call_browser_tool("browser_hover", {"target": target})
        elif action == "type" and text is not None:
            res = await call_browser_tool(
                "browser_type", {"target": target, "text": text, "submit": submit}
            )
        elif action == "press_key" and key:
            res = await call_browser_tool("browser_press_key", {"key": key})
        else:
            return "Invalid action or missing parameters (e.g. text for 'type')."

        out = (
            res.content[0].text
            if res.content
            else f"Action {action} completed on {target}."
        )
        return format_browser_output(out, max_chars=3500)
    except Exception as e:
        return f"Interaction error: {str(e)}"
