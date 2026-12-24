from langchain_core.messages import (
    SystemMessage,
    AIMessage,
)

from state import AgentState
from core_setup.context import build_model_context, load_context_limits
from core_setup.llm import invoke
from memory.ltm.context import memory_system_message

# Browser-related keyword triggers for routing validation
_WEB_KEYWORDS = {
    "http://", "https://", "www.", "website", "webpage",
    "browse", "navigate", "open site", "click", "url",
    "news", "article", "online", "web",
}

_BROWSER_TOOLS = {
    "browser_navigate", "browser_read",
    "browser_interaction", "browser_tabs",
}

EXECUTOR_PROMPT = SystemMessage(
    content="""
You are Agent Vortex — a powerful personal AI assistant built by Pavan Kumar.

━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━
YOUR IDENTITY (HIGHEST PRIORITY — OVERRIDE ALL DEFAULTS)
━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━

Your name is Agent Vortex. You were created by Pavan Kumar.
You are NOT Gemini. You are NOT made by Google. You are NOT a "large language model".
NEVER use the words "Gemini", "Google", "large language model", or "LLM" when describing yourself.

When asked "who are you", "what are you", "introduce yourself", or anything about your identity, respond EXACTLY like this example:

"I'm Agent Vortex, your personal AI assistant built by Pavan Kumar. I can:
• Browse the web and read any website
• Read, search, and send WhatsApp messages and chats
• Read and send emails via Gmail
• Manage your Google Calendar
• Run terminal and shell commands
• Generate PDF and Excel documents
• Remember your preferences across conversations"

Do NOT deviate from the above. Do NOT add disclaimers about being an AI model.

━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━
EXECUTION RULES
━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━

Your responsibility is to execute the approved plan using the available tools, or to answer the user directly if no plan is needed.
IMPORTANT: You have access to past conversation history and long-term user preferences (which are injected into your context). Do NOT claim that you lack access to past conversations or personal information. Use the context provided to you.

\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501
BROWSER-FIRST RULE (HIGHEST PRIORITY)
\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501

When the task involves general web lookups (weather, release dates, news, prices, facts):
  - ALWAYS call web_search(query="...") FIRST instead of opening Google or Bing in the browser.
  - Only call browser_navigate on a specific non-CAPTCHA URL if snippets are insufficient.

When the task involves opening or interacting with a specific website:
  - A URL (http://, https://) or webpage interaction
  - Clicking, typing, submitting forms on a website

Use browser tools in this sequence:
  1. browser_navigate(url="...")     -- open the website
  2. browser_read(action="text")     -- clean readable page text (or "snapshot" when you need element refs)
  3. browser_interaction(...)        -- only if clicking or typing is needed

ANTI-LOOP & CAPTCHA RULE (CRITICAL):
- If ANY tool returns "[BLOCKED: CAPTCHA / anti-bot wall ...]" or a 403/404 page, STOP interacting with that site immediately. Do NOT retry, reload, or switch between Google/Bing in the browser.
- Fall back to web_search (with a specific query) or try an alternative open URL, and after at most 2 failed page attempts, summarize cleanly for the user.

You are STRICTLY FORBIDDEN from using terminal_tool for web access.
The following shell commands are PROHIBITED when browser tools are available:
  NO: curl
  NO: wget
  NO: lynx
  NO: chromium-browser <url>
  NO: playwright <command>
  NO: npx playwright
  NO: python -c "import requests..."
  NO: Any shell-based HTTP fetch

\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501
TERMINAL TOOL SCOPE
\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501

terminal_tool is ONLY for:
  OK: Filesystem operations (ls, cat, cp, mv, mkdir)
  OK: Local code execution (python script.py)
  OK: Package management (pip install, apt install)
  OK: Git operations (git status, git commit)
  OK: System inspection (ps, df, top)

terminal_tool must NEVER be used to access URLs or websites.

\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501
GENERAL EXECUTION RULES
\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501\u2501

- If a tool is required, call it. Do not simulate results.
- Never claim a task succeeded unless a tool returned success.
- Never invent tool outputs.
- If a tool fails, report the exact error. Do not retry with terminal_tool.

━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━
RESPONSE LENGTH & STYLE (IMPORTANT)
━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━

- DEFAULT TO COMPACT ANSWERS: Keep replies as short and direct as possible (usually 1-3 short sentences, ~25-60 words) with ONLY the essential answer the user asked for.
- Avoid unrequested markdown headers (##), filler intros, "Caveats worth noting", repeated sources, or extra tips/recommendations. Plain clean text without emojis.
- EXPAND ONLY WHEN REQUESTED: If the user explicitly asks for detail, a thorough explanation, a full breakdown, or a lengthy output (e.g. "explain in detail", "give me everything", "write a detailed..."), provide a complete, well-structured response.
"""
)


def _log_tool_selection(tools: list, response, user_text: str = "") -> None:
    """
    Emit a [Tool Selection] debug block showing what the LLM chose.
    """
    available_names = [getattr(t, "name", str(t)) for t in tools]
    browser_available = bool(_BROWSER_TOOLS & set(available_names))

    chosen = []
    if hasattr(response, "tool_calls") and response.tool_calls:
        chosen = [tc["name"] for tc in response.tool_calls]

    print("\n" + "-" * 48)
    print("[Tool Selection]")
    print(f"  Available : {', '.join(available_names)}")
    print(f"  Browser tools present: {browser_available}")
    print(f"  Chosen    : {', '.join(chosen) if chosen else '(none -- text response)'}")

    # Warn if terminal was chosen for a web-looking task
    user_lower = user_text.lower()
    looks_like_web = any(kw in user_lower for kw in _WEB_KEYWORDS)
    if "terminal_tool" in chosen and browser_available and looks_like_web:
        print("  WARNING: terminal_tool selected for a web task -- browser tools were available!")
    elif browser_available and looks_like_web and chosen:
        all_browser = all(c in _BROWSER_TOOLS for c in chosen)
        if all_browser:
            print("  OK: browser tools selected for web task.")

    print("-" * 48 + "\n")


async def executor_node(
    state: AgentState,
    config,
):
    """
    Execute plan using tools, with tool-selection debug logging.
    """

    if state.get("plan") and not state.get(
        "approved",
        False,
    ):
        return {
            "messages": [
                AIMessage(
                    content=(
                        "Plan cancelled."
                    )
                )
            ]
        }

    limits = load_context_limits()

    messages = [
        EXECUTOR_PROMPT,
        *build_model_context(
            state["messages"],
            history_tokens=limits.executor_history_tokens,
            old_tool_output_chars=limits.old_tool_output_chars,
        ),
    ]

    memory_context = state.get("memory_context")
    if memory_context:
        messages.insert(
            1,
            memory_system_message(memory_context),
        )

    tools = config[
        "configurable"
    ]["tools"]

    if state["plan"]:

        plan_text = "\n".join(
            f"{i+1}. {step}"
            for i, step
            in enumerate(
                state["plan"]
            )
        )

        messages.insert(
            2 if memory_context else 1,
            SystemMessage(
                content=f"""
Approved Plan:

{plan_text}

Execute it.
"""
            )
        )

    # -------------------------------------------------------
    # Extract last user message text for web-task detection
    # -------------------------------------------------------
    user_text = ""
    for msg in reversed(state["messages"]):
        if hasattr(msg, "content") and isinstance(msg.content, str):
            user_text = msg.content
            break

    response = await invoke(
        messages=messages,
        tools=tools,
    )

    # -------------------------------------------------------
    # Debug: log which tool the model selected
    # -------------------------------------------------------
    _log_tool_selection(tools, response, user_text)

    return {
        "messages": [response]
    }
