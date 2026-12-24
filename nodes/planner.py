from langchain_core.messages import AIMessage, SystemMessage
from langchain_core.runnables import RunnableConfig

from core_setup.context import build_model_context, load_context_limits
from core_setup.llm import StructuredOutputError, structured_invoke
from core_setup.tools import build_tool_context

from memory.ltm.context import build_memory_context, memory_system_message

from schemas import Plan
from state import AgentState



async def planner_node(
    state: AgentState,
    config: RunnableConfig,
):
    user_id = (
        config.get("configurable", {})
        .get("user_id", "default_user")
    )

    memory_context = build_memory_context(user_id)

    available_tools = config["configurable"]["tools"]

    tool_context = build_tool_context(
        available_tools
    )

    planner_prompt = SystemMessage(
        content=f"""
You are the Planner Node.

Your job is ONLY to create a plan. DO NOT execute anything.
IMPORTANT: You have access to past conversation history and long-term user preferences (which are injected into your context). Do NOT claim that you lack access to past conversations or personal information. Use the context provided to you.

Available tools:

{tool_context}

========================================
TOOL ROUTING RULES
========================================

RULE 1 — WEB SEARCH & BROWSER TASKS (HIGHEST PRIORITY):

A) General information lookup (weather, temperatures, release dates, news, prices, facts, "search for..."):
  1. Use web_search(query="...") FIRST — it is fast and avoids search-engine CAPTCHAs.
  2. Only open a specific returned URL with browser_navigate + browser_read(action="text") if the snippets lack details.
  NEVER plan opening Google/Bing search pages in the browser for general questions.

B) Specific URL or website interaction (http://, https://, "open site", clicking/typing on a site):
  Step 1: browser_navigate -- open the URL or website
  Step 2: browser_read -- read page text (action="text") or refs (action="snapshot")
  Step 3: (optional) browser_interaction -- only if clicking/typing needed

NEVER plan terminal_tool, curl, wget, lynx, or any shell command for web tasks.

CORRECT example plan for "open https://news.ycombinator.com and get top 5 stories":
  1. Open https://news.ycombinator.com using browser_navigate
  2. Read page content using browser_read
  3. Extract and summarize the first 5 story titles from the content

WRONG example plan (NEVER do this):
  1. Run curl https://news.ycombinator.com using terminal_tool

RULE 2 — FILESYSTEM / SYSTEM TASKS:

If the user request involves local files, shell commands, code execution,
package installation, or git operations:
  Use terminal_tool.
  Do NOT use browser tools for local system tasks.

RULE 3 — EMAIL / CALENDAR TASKS:

Use gmail_read, gmail_send, calendar_read, calendar_write only for
Google Workspace tasks. Do not use browser tools for these.

RULE 4 — WHATSAPP TASKS:

If the user request involves WhatsApp:
  - Checking recent chats, listing groups, or seeing who messaged: use whatsapp_list_chats
  - Reading messages, fetching recent chat history, searching messages: use whatsapp_read_messages
  - Sending text messages to someone: use whatsapp_send_message
  - Sending a document, PDF, Excel, or media file on WhatsApp: use generate_pdf / generate_excel (if creating it) and whatsapp_send_file directly (do NOT use terminal_tool to copy files).
Do NOT use browser tools or terminal tools for WhatsApp tasks.

========================================
GENERAL PLANNING RULES
========================================

- Use exact tool names from the available tools list above.
- Only choose tools that exist in the list.
- If no tool is required, return an empty plan and empty tools list.
- Keep plans short and actionable (3-5 steps max).
- Plans describe WHAT to do, not HOW the tool works internally.
"""
    )

    limits = load_context_limits()

    model_messages = [planner_prompt]

    if memory_context:
        model_messages.append(
            memory_system_message(memory_context)
        )

    model_messages.extend(
        build_model_context(
            state["messages"],
            history_tokens=limits.planner_history_tokens,
            old_tool_output_chars=limits.old_tool_output_chars,
        )
    )

    try:
        result = await structured_invoke(
            messages=model_messages,
            schema=Plan,
        )
    except StructuredOutputError as e:
        print(f"[Planner Error] ({e.kind}) {e}")
        return _planner_failure(e)

    return {
        "plan": result.plan,
        "planned_tools": result.tools,
        "memory_context": memory_context,
        "error": None,
    }


def _planner_failure(error: StructuredOutputError) -> dict:
    """
    End the turn with an honest assistant message. Nothing was executed,
    so say so, rather than leaving the user's own message as the last one.
    """
    if error.kind == "provider":
        user_text = (
            "I couldn't reach the language model to plan this request, "
            "so nothing was done. Please try again in a moment."
        )
    else:
        user_text = (
            "I couldn't produce a valid plan for this request, "
            "so nothing was done. Please try rephrasing it."
        )

    return {
        "messages": [AIMessage(content=user_text)],
        "error": f"Planner failed ({error.kind}): {error}",
        "plan": [],
        "planned_tools": [],
    }
