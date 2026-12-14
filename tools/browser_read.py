from langchain.tools import tool
from core_setup.mcp_client import call_browser_tool
from tools._browser_utils import format_browser_output


@tool
async def browser_read(action: str = "snapshot"):
    """
    Read, extract, and understand content from the currently open webpage in the browser.

    USE THIS TOOL to:
    - Read text, titles, links, headings from a webpage after navigating to it
    - Extract article content, news headlines, search results, listings
    - Get clean plain-text content ("text") or element refs ("snapshot")
    - Read browser console logs or network requests

    Parameters:
    - action: What to read from the page. Options:
        * "snapshot" (DEFAULT - accessibility tree with element refs for clicking/typing)
        * "text" (clean visible page text without DOM tree noise — best for reading articles/answers)
        * "screenshot" (visual only, returns confirmation)
        * "console" (browser JavaScript console logs)
        * "network" (HTTP requests made by the page)
    """
    if action == "text":
        try:
            res = await call_browser_tool(
                "browser_evaluate",
                {"function": "() => (document.body ? document.body.innerText : '')"},
            )
            text = res.content[0].text if res.content else ""
            return format_browser_output(text, max_chars=6000)
        except Exception as e:
            return f"Error reading page text: {e}"

    action_map = {
        "snapshot": "browser_snapshot",
        "screenshot": "browser_take_screenshot",
        "console": "browser_console_messages",
        "network": "browser_network_requests",
    }

    tool_name = action_map.get(action)
    if not tool_name:
        return "Invalid browser read action. Use snapshot, text, screenshot, console, or network."

    try:
        result = await call_browser_tool(tool_name, {})
        text = result.content[0].text if result.content else "No content returned"

        if action == "screenshot":
            return "Screenshot captured successfully."

        return format_browser_output(text, max_chars=6000)
    except Exception as e:
        return f"Error executing {tool_name}: {str(e)}"
