<div align="center">

# Agent Vortex

**A self-hosted personal agent that plans before it acts, asks before it does anything risky, and remembers you between conversations.**

[![Python 3.14](https://img.shields.io/badge/python-3.14-3776AB?logo=python&logoColor=white)](.python-version)
[![LangGraph](https://img.shields.io/badge/orchestration-LangGraph-1C3C3C)](https://github.com/langchain-ai/langgraph)
[![MCP](https://img.shields.io/badge/tools-MCP-6366f1)](https://modelcontextprotocol.io/)
[![Docker Compose](https://img.shields.io/badge/deploy-Docker%20Compose-2496ED?logo=docker&logoColor=white)](docker-compose.yml)

</div>

Agent Vortex is a LangGraph agent with a FastAPI backend, a Next.js web console and an ESP32-S3 handheld client. Every request goes through a **planner → risk assessment → approval → executor** pipeline. The agent can browse the web (Playwright MCP), read and send WhatsApp messages (a WhatsApp MCP sidecar), use Gmail and Google Calendar, run shell commands, and generate PDF and Excel files. Conversations are checkpointed in PostgreSQL, and long-term facts about the user are extracted into a PostgreSQL-backed memory store.

> [!NOTE]
> Agent Vortex is a personal, single-user project under active development. It is **not** hardened for multi-user or internet-facing deployment. Read [Security considerations](#security-considerations) and [Limitations](#limitations) before you expose it beyond `localhost`.

---

## Table of contents

- [Overview](#overview)
- [Capabilities](#capabilities)
- [System architecture](#system-architecture)
- [Agent execution lifecycle](#agent-execution-lifecycle)
- [Risk assessment and human-in-the-loop](#risk-assessment-and-human-in-the-loop)
- [Memory architecture](#memory-architecture)
- [Tools and integrations](#tools-and-integrations)
- [Technology stack](#technology-stack)
- [Project structure](#project-structure)
- [Getting started](#getting-started)
- [Environment configuration](#environment-configuration)
- [Usage](#usage)
- [Configuration and customization](#configuration-and-customization)
- [Development](#development)
- [Security considerations](#security-considerations)
- [Roadmap](#roadmap)
- [Limitations](#limitations)
- [License and acknowledgements](#license-and-acknowledgements)

---

## Overview

Most chat assistants that call tools let the model decide and act in one step. Agent Vortex splits that into two LLM passes:

1. A **planner** looks at the request, the available tools and what it knows about the user, and returns a structured plan: a list of steps plus the exact tool names it intends to use. It does not call any tools.
2. A **risk node** scores the plan from a static tool-risk table. Plans that use only read-only tools run straight away. Plans that would send a message, write to a calendar, interact with a web page or run a shell command **pause the graph** with a LangGraph `interrupt()` until a human approves or rejects them.
3. An **executor** then runs the approved plan in a tool-calling loop and writes the final answer.

Because the graph is checkpointed in PostgreSQL, a paused run survives across HTTP requests. The web UI, the CLI and the handheld device can all show the pending plan and resume it later.

You can use Agent Vortex from three clients, all backed by the same graph:

| Client | Entry point | Notes |
|---|---|---|
| Web console | [`frontend/`](frontend/) (Next.js) | Streaming chat, conversation list, approval card, optional password gate |
| Terminal | [`main.py`](main.py) | Interactive REPL with `y/n` approval prompts |
| Vortex One handheld | [`firmware/`](firmware/) (ESP32-S3) | Push-to-talk voice → server-side speech-to-text → streamed reply; approve or reject with physical buttons |

Typical requests look like this: *"what's on my calendar this week"*, *"summarise the last 20 messages in the family group"*, *"build a PDF of these numbers and send it to Ravi on WhatsApp"* or *"open this URL and pull out the pricing table"*.

---

## Capabilities

Status legend: ✅ implemented · 🟡 partial or has known caveats · 🗺️ planned or not started

| Capability | Status | Where | Notes |
|---|---|---|---|
| Planner → risk → approval → executor graph | ✅ | [`nodes/`](nodes/) | LangGraph `StateGraph` with conditional routing |
| Structured planning | ✅ | [`nodes/planner.py`](nodes/planner.py), [`schemas.py`](schemas.py) | Pydantic `Plan` via `with_structured_output` |
| Rule-based risk scoring | ✅ | [`nodes/risk.py`](nodes/risk.py) | Static per-tool table; unknown tools default to `medium` |
| Human-in-the-loop approval | 🟡 | [`nodes/approval.py`](nodes/approval.py), [`api.py`](api.py) | Works for tools the planner declares. Tools the executor calls without declaring them are **not** gated (see [Limitations](#limitations)) |
| Persistent conversations | ✅ | [`core_setup/checkpointer.py`](core_setup/checkpointer.py), [`memory/conversations.py`](memory/conversations.py) | `AsyncPostgresSaver` + a `conversations` table |
| Long-term memory | 🟡 | [`memory/ltm/`](memory/ltm/) | LLM-extracted facts in `PostgresStore`. No semantic search, and only 10 memories are retrieved |
| Auto-generated conversation titles | ✅ | [`memory/title_generator.py`](memory/title_generator.py) | |
| Streaming responses (SSE) | ✅ | [`api.py`](api.py) | Token, interrupt, done, error and title events |
| Browser automation | ✅ | [`tools/browser_*.py`](tools/), [`core_setup/mcp_client.py`](core_setup/mcp_client.py) | `@playwright/mcp` over stdio through FastMCP, headless Chrome |
| Web search | ✅ | [`tools/web_search.py`](tools/web_search.py) | Scrapes DuckDuckGo Lite. No API key, but it can be rate-limited |
| WhatsApp | ✅ | [`tools/whatsapp_tool.py`](tools/whatsapp_tool.py), [`mcp-whatsapp/`](mcp-whatsapp/) | 10 wrapped tools over a Go MCP sidecar (HTTP + bearer token) |
| Gmail / Google Calendar | ✅ | [`tools/gmail_*.py`](tools/), [`tools/calendar_*.py`](tools/) | Direct Google API client, installed-app OAuth. Only loaded when `credentials.json` exists |
| Shell commands | ✅ | [`tools/terminal_tool.py`](tools/terminal_tool.py) | LangChain `ShellTool`, rated high risk |
| PDF / Excel generation | ✅ | [`tools/generate_pdf.py`](tools/generate_pdf.py), [`tools/generate_excel.py`](tools/generate_excel.py) | WeasyPrint / openpyxl, written to `generated_*` folders |
| Speech-to-text endpoint | ✅ | [`api.py`](api.py) `POST /api/audio/transcribe` | Used by the handheld. OpenRouter or OpenAI |
| Password gate for the API | 🟡 | [`api.py`](api.py) | Optional shared password, sent as a bearer token |
| ESP32-S3 handheld client | 🟡 | [`firmware/`](firmware/) | Voice, streaming and button-based HITL work. Touch and speaker are not done ([milestones](firmware/docs/MILESTONES.md)) |
| Multi-provider LLM fallback | 🗺️ | — | `litellm` is a dependency but isn't imported. The LLM is a single OpenRouter model |
| Automated tests (agent backend) | 🗺️ | — | No Python test suite yet |

---

## System architecture

```mermaid
flowchart LR
    subgraph Clients
        WEB["Next.js console<br/>frontend/"]
        CLI["Terminal REPL<br/>main.py"]
        HH["Vortex One handheld<br/>firmware/ (ESP32-S3)"]
    end

    subgraph Backend["Agent container: FastAPI (api.py)"]
        API["REST + SSE endpoints<br/>/api/chat, /api/approve, ..."]
        STT["/api/audio/transcribe"]

        subgraph Graph["LangGraph StateGraph (nodes/builder.py)"]
            PL["planner"]
            RK["risk"]
            AA["auto_approve"]
            AP["approval<br/>interrupt()"]
            EX["executor"]
            TN["tools<br/>ToolNode"]
        end

        LLM["core_setup/llm.py<br/>ChatOpenAI → OpenRouter"]
        REG["Tool registry<br/>core_setup/tools.py"]
        LTM["LTM service<br/>memory/ltm/"]
    end

    subgraph Data["PostgreSQL 15"]
        CK[("LangGraph checkpoints")]
        CV[("conversations")]
        ST[("store: users/*/memories")]
    end

    subgraph External["Tools and services"]
        PW["Playwright MCP<br/>(stdio, npx)"]
        WA["whatsapp-mcp sidecar<br/>(Go, HTTP :8765)"]
        G["Gmail API /<br/>Calendar API"]
        DDG["DuckDuckGo Lite"]
        SH["Local shell"]
        FS["generated_pdfs/<br/>generated_excels/"]
    end

    WEB -- "HTTP + SSE" --> API
    HH -- "HTTP + SSE" --> API
    HH -- "WAV upload" --> STT
    CLI --> Graph
    API --> Graph

    PL --> RK
    RK -- "low" --> AA --> EX
    RK -- "medium / high" --> AP --> EX
    PL -- "no plan" --> EX
    EX <--> TN

    PL & EX --> LLM
    PL -- "read memories" --> LTM
    LTM --> ST
    Graph -- "checkpointer" --> CK
    API --> CV

    TN --> REG
    REG --> PW & WA & G & DDG & SH & FS
```

### Layers

**Clients.** All three clients use the same graph. The web console and the handheld use the HTTP API. The CLI builds the graph in-process and talks to PostgreSQL directly.

**API layer ([`api.py`](api.py)).** A FastAPI app whose `lifespan` hook runs the startup sequence: create the database tables, run an LLM health check, check the Google token, start Playwright MCP, load the tools, open the checkpointer and compile the graph. It exposes chat (blocking and SSE), approval, conversation, memory-extraction, auth and transcription endpoints. The full list is under [Usage](#http-api).

**Orchestration ([`nodes/`](nodes/), [`state.py`](state.py)).** A LangGraph `StateGraph` over `AgentState`:

```python
class AgentState(TypedDict):
    messages: Annotated[list[BaseMessage], add_messages]
    plan: list[str]
    planned_tools: list[str]
    risk_level: str
    approved: bool
    memory_context: str
    error: str | None
```

**LLM layer ([`core_setup/llm.py`](core_setup/llm.py)).** There is one cached `ChatOpenAI` client pointed at `https://openrouter.ai/api/v1`. The model, temperature and timeout come from [`config.yaml`](config.yaml). Two helpers sit on top: `invoke()` for chat and tool calls (with `bind_tools`) and `structured_invoke()` for Pydantic-schema output, which the planner and the memory extractor use.

**Tool layer ([`core_setup/tools.py`](core_setup/tools.py), [`tools/`](tools/)).** Each tool is a LangChain `@tool` function. Some call MCP servers through FastMCP `Client`s defined in [`core_setup/mcp_client.py`](core_setup/mcp_client.py). The registry builds the tool list at startup and adds the planner-facing descriptions.

**Persistence (PostgreSQL).** Three things are stored in one database: LangGraph checkpoints (the full graph state for each `thread_id`), a small `conversations` table (id, title, created_at), and a LangGraph `PostgresStore` that holds long-term memories.

---

## Agent execution lifecycle

The compiled graph ([`nodes/builder.py`](nodes/builder.py)) has six nodes and these edges:

```mermaid
flowchart TD
    S([START]) --> P[planner]
    P -->|error set| E([END])
    P -->|plan is empty| X[executor]
    P -->|plan has steps| R[risk]
    R -->|risk_level = low| AA[auto_approve<br/>approved = true]
    R -->|risk_level = medium or high| AP[approval<br/>interrupt and wait]
    AA --> X
    AP -->|resume with true or false| X
    X -->|not approved| C[/"Plan cancelled."/] --> E
    X -->|AIMessage has tool_calls| T[tools<br/>ToolNode]
    T --> X
    X -->|no tool_calls| E
```

Here is one request with approval, sent through the web console:

```mermaid
sequenceDiagram
    autonumber
    actor U as User
    participant FE as Next.js console
    participant API as FastAPI
    participant G as LangGraph
    participant DB as PostgreSQL
    participant LLM as OpenRouter
    participant T as Tools / MCP

    U->>FE: "Send Ravi the report on WhatsApp"
    FE->>API: POST /api/chat/{id}/stream
    API->>G: astream_events(HumanMessage)
    G->>DB: load checkpoint for thread_id
    G->>DB: planner reads users/{user}/memories
    G->>LLM: planner prompt + tool list + memories → Plan
    G->>G: risk: whatsapp_send_file → medium
    G->>DB: approval node calls interrupt() and the state is checkpointed
    API-->>FE: SSE {type: "interrupt", plan, planned_tools, risk_level}
    FE-->>U: approval card
    U->>FE: Approve
    FE->>API: POST /api/approve/{id} {approved: true}
    API->>G: ainvoke(Command(resume=true))
    loop until the model stops calling tools
        G->>LLM: executor prompt + approved plan + memories + history
        LLM-->>G: tool_calls
        G->>T: run tools
        T-->>G: results as ToolMessages
    end
    G->>DB: checkpoint final state
    API-->>FE: {status: "success", message}
    Note over API,DB: After the first exchange the API generates a title and saves it to conversations
```

Step by step:

1. **Request.** A `HumanMessage` is appended to the thread's `messages`. The thread is identified by `thread_id = conversation_id`.
2. **Planning.** `planner_node` loads long-term memories for `user_id` (the OS username of the backend process) and builds the tool list from `TOOL_DESCRIPTIONS`. It then asks the LLM for a `Plan { plan: [...], tools: [...] }`. The system prompt contains routing rules: use `web_search` first for factual lookups, browser tools for specific URLs, never `terminal_tool` for anything web-related, and the dedicated tools for WhatsApp and Google. If structured output fails, `error` is set and the graph ends.
3. **Risk.** `risk_node` takes the highest risk level among `planned_tools`.
4. **Approval.** Low risk goes to `auto_approve`. Medium or high risk goes to `approval_node`, which calls `interrupt({plan, planned_tools, risk_level})`. The run stops there until the client resumes it with `Command(resume=<bool>)`.
5. **Execution.** `executor_node` returns `"Plan cancelled."` if the plan was rejected. Otherwise it sends the LLM, with every loaded tool bound, a system prompt (identity, browser-first rules, terminal scope, response style), the user's memories, the approved plan and the message history. `tools_condition` loops through `ToolNode` until the model returns a reply with no tool calls.
6. **Persistence.** Every step is checkpointed. Titles are generated after the first exchange. Long-term memory extraction runs separately (see [Memory architecture](#memory-architecture)).

Error handling stays minimal on purpose. Tool wrappers catch exceptions and return them to the model as error strings. Browser output is cut to 3,500–6,000 characters, and pages that look like CAPTCHA or anti-bot walls are tagged `[BLOCKED: ...]` so the model stops retrying them ([`tools/_browser_utils.py`](tools/_browser_utils.py)). The API sets `recursion_limit: 50`. The CLI uses LangGraph's default.

---

## Risk assessment and human-in-the-loop

### Risk table

From [`nodes/risk.py`](nodes/risk.py):

| Risk | Tools | Behaviour |
|---|---|---|
| **high** | `terminal_tool` | Needs approval |
| **medium** | `gmail_send`, `whatsapp_send_message`, `calendar_write`, `browser_interaction` | Needs approval |
| **medium (default)** | Any tool not in the table, including `whatsapp_send_reply`, `whatsapp_send_reaction`, `whatsapp_send_file`, `whatsapp_create_group`, `whatsapp_mark_chat_read`, `whatsapp_search_contacts`, `whatsapp_get_status` | Needs approval |
| **low** | `web_search`, `gmail_read`, `calendar_read`, `whatsapp_list_chats`, `whatsapp_read_messages`, `browser_navigate`, `browser_read`, `browser_tabs`, `generate_pdf`, `generate_excel` | Auto-approved |

### How approval is exposed

| Client | Pending approval shows up as | Resumed by |
|---|---|---|
| API (streaming) | SSE event `{"type":"interrupt","risk_level","plan","planned_tools"}` | `POST /api/approve/{id}` with `{"approved": true \| false}` |
| API (blocking) | `{"status":"interrupt", ...}` from `POST /api/chat/{id}` | same |
| API (reload) | `GET /api/chat/{id}` returns `interrupt` if one is pending | same |
| CLI | Prints the plan and tools, then asks `Approve? (y/n)` | `Command(resume=answer == "y")` |
| Handheld | HITL screen | Hardware buttons (`firmware/src/main.c`) |

Approval state lives in the PostgreSQL checkpoint, so a pending approval survives a page reload or a backend restart. If the user rejects the plan, `approved = False` and the executor returns `"Plan cancelled."` without calling the LLM.

### What this does and does not guarantee

> [!WARNING]
> Approval is enforced on the **planner's declared tool list**, not on the tool calls the executor actually makes.
>
> - The executor binds **every** loaded tool. Once a plan is approved, or auto-approved as low risk, nothing technically stops the model from calling a tool the plan didn't mention.
> - If the planner returns an **empty plan**, the graph goes straight to the executor with no risk check and no approval, and the executor still has every tool bound.
>
> Treat the HITL layer as a strong guardrail driven by the prompts, not as a sandbox. Real enforcement would mean checking each `tool_call` against `planned_tools` before `ToolNode` runs. That isn't implemented yet.

Other boundaries that the code does enforce:

- `generate_pdf` and `generate_excel` drop any directory components from the requested filename, so they can only write to `generated_pdfs/` and `generated_excels/`.
- The WhatsApp sidecar only accepts calls with a bearer token when it runs with `--allow-remote`. Its own path guards and log redaction are in [`mcp-whatsapp/internal/security/`](mcp-whatsapp/internal/security/).
- `/api/audio/transcribe` rejects bodies over 512 KB and anything that isn't a RIFF file.

---

## Memory architecture

```mermaid
flowchart LR
    subgraph STM["Short-term (per conversation)"]
        M["AgentState.messages<br/>(add_messages reducer)"]
        CK[("checkpoints<br/>AsyncPostgresSaver")]
        M <--> CK
    end

    subgraph META["Conversation index"]
        CV[("conversations<br/>id · title · created_at")]
    end

    subgraph LTM["Long-term (per user)"]
        EXR["extractor.py<br/>LLM → MemoryExtractionResponse"]
        SVC["service.py<br/>last 30 msgs · dedupe · store"]
        ST[("PostgresStore<br/>ns = users/{user_id}/memories")]
        CTX["context.py<br/>build_memory_context()"]
    end

    CK -- "messages on trigger" --> SVC --> EXR
    SVC --> ST
    ST -- "search(ns), limit 10" --> CTX
    CTX -- "Known User Information" --> PL["planner / executor prompts"]
```

| Layer | Storage | Written | Read |
|---|---|---|---|
| **Short-term context** | LangGraph checkpoint tables (from `AsyncPostgresSaver.setup()`) keyed by `thread_id` | After every graph step | Every graph run. The **whole** message history is sent to the LLM, with no trimming or summarisation |
| **Conversation index** | `conversations` table, created in [`core_setup/bootstrap.py`](core_setup/bootstrap.py) | `create_conversation()`, `update_title()` | Conversation lists in the CLI and API |
| **Long-term memory** | LangGraph `PostgresStore`, namespace `("users", user_id, "memories")`. Each value is `{memory_type, content, confidence}` | `extract_and_store_memories()` | `planner_node` on every turn. The result is also passed to the executor through `memory_context` |

**When extraction runs.** It doesn't run after every turn. It runs:

- when the CLI session ends (`main.py` → `shutdown()`), and
- when a client calls `POST /api/conversations/{id}/memories`. The web console calls this when you switch away from a conversation.

**How extraction works** ([`memory/ltm/service.py`](memory/ltm/service.py)):

1. It builds a transcript from the last 30 messages.
2. It asks the LLM for atomic facts that start with "User…" (preferences, projects, identity, skills) and skips one-off tasks and tool output.
3. It drops any memory whose lower-cased text exactly matches one already retrieved, and stores the rest under new UUID keys.

**How retrieval works** ([`memory/ltm/retrieval.py`](memory/ltm/retrieval.py)). It calls `store.search(namespace)` with no query and no vector index, so it returns the store's default page of **10 items**. There is no relevance ranking or embedding search. The deduplication step uses the same 10-item list.

`user_id` comes from `getpass.getuser()`, the OS user the backend runs as (`root` inside the Docker image). That makes memory effectively **single-tenant**.

---

## Tools and integrations

The tools are assembled at startup by `load_tools()` in [`core_setup/tools.py`](core_setup/tools.py):

| Group | Loaded when | Tools |
|---|---|---|
| Core + browser | Always | `terminal_tool`, `generate_pdf`, `generate_excel`, `web_search`, `browser_navigate`, `browser_read`, `browser_interaction`, `browser_tabs` |
| WhatsApp | The `tools.whatsapp_tool` module imports. Sidecar health is **not** probed at startup | `whatsapp_send_message`, `whatsapp_send_reply`, `whatsapp_send_reaction`, `whatsapp_send_file`, `whatsapp_list_chats`, `whatsapp_read_messages`, `whatsapp_search_contacts`, `whatsapp_get_status`, `whatsapp_mark_chat_read`, `whatsapp_create_group` |
| Google | `credentials.json` exists in the working directory | `gmail_read`, `gmail_send`, `calendar_read`, `calendar_write` |

### Integrations

| Integration | What the agent can do | Implementation |
|---|---|---|
| **Playwright MCP** | Navigate and go back, read the page as an accessibility snapshot or as `innerText`, click, hover, type, press keys, manage tabs, read console and network logs | **MCP over stdio.** A module-level FastMCP `Client` launches `npx -y @playwright/mcp@latest --headless --isolated ...` with a small init script ([`core_setup/playwright_stealth.js`](core_setup/playwright_stealth.js)). The four `browser_*` wrappers map to the underlying MCP tool names |
| **WhatsApp** | Send text, replies, reactions and files. List chats, read and search history, search contacts, mark chats read, create groups, check status | **MCP over Streamable HTTP.** A vendored Go server ([`mcp-whatsapp/`](mcp-whatsapp/), based on whatsmeow) runs as its own container. [`tools/whatsapp_tool.py`](tools/whatsapp_tool.py) opens a fresh FastMCP `Client` with a bearer token for each call and resolves names to JIDs through `list_chats` and `search_contacts`. Files are copied into a shared Docker volume before sending |
| **Gmail** | Search and read messages using Gmail query syntax. Send plain-text mail with cc and bcc | **Direct REST API** via `google-api-python-client` (`gmail v1`) |
| **Google Calendar** | List upcoming events on the primary calendar (with a query and a days-ahead window). Create events with attendees (`sendUpdates="all"`) | **Direct REST API** (`calendar v3`). There is no update or delete tool, even though the description says "manage" |
| **Web search** | Titles, URLs and snippets for a query | Direct HTTP POST to `lite.duckduckgo.com`, parsed with `html.parser` |
| **Shell** | Run commands inside the agent container | LangChain `ShellTool` |
| **Documents** | HTML → PDF, JSON rows → XLSX | WeasyPrint, openpyxl |

The vendored WhatsApp server has **41** MCP tools ([its README](mcp-whatsapp/README.md)). Agent Vortex wraps 10 of them as LangChain tools, so the other 31 aren't visible to the agent.

MCP tools are not discovered and registered dynamically. Both MCP servers are reached through **hand-written LangChain wrappers** that call specific tool names. `initialize_browser_mcp()` only lists the Playwright tools to log how many there are.

---

## Technology stack

Versions are the ones locked in [`uv.lock`](uv.lock), [`frontend/package.json`](frontend/package.json) and the Dockerfiles.

| Technology | Responsibility |
|---|---|
| **Python 3.14** ([`.python-version`](.python-version), `requires-python >=3.12`) | Agent backend |
| **LangGraph 1.2** | State graph, `interrupt()` and `Command` for HITL, `ToolNode` / `tools_condition` |
| **langgraph-checkpoint-postgres 3.1** | `AsyncPostgresSaver` checkpoints and `PostgresStore` long-term memory |
| **LangChain / langchain-openai 1.2** | Message types, `@tool`, `ChatOpenAI` client (pointed at OpenRouter), `ShellTool` |
| **OpenRouter** | LLM provider. The default model is set in [`config.yaml`](config.yaml) |
| **FastMCP 3.3** | MCP client for Playwright (stdio) and WhatsApp (HTTP) |
| **FastAPI 0.139 + Uvicorn** | HTTP and SSE API |
| **PostgreSQL 15** (`postgres:15-alpine`) via **psycopg 3** | Checkpoints, conversations, memory store |
| **Playwright MCP** (`@playwright/mcp@latest`, Node 20) | Headless Chrome automation |
| **Go 1.26 + whatsmeow** | WhatsApp MCP sidecar ([`mcp-whatsapp/`](mcp-whatsapp/)) |
| **google-api-python-client / google-auth-oauthlib** | Gmail and Calendar |
| **WeasyPrint 68 / openpyxl** | PDF and Excel output |
| **OpenAI SDK** | Speech-to-text (Whisper via OpenRouter or OpenAI) in `/api/audio/transcribe` |
| **Next.js 16, React 19, react-markdown** | Web console |
| **ESP-IDF 6.1 (PlatformIO), LVGL 8.3** | Vortex One handheld firmware |
| **Docker Compose** | Runs `postgres`, `whatsapp-mcp`, `agent` and `frontend` |
| **uv / Ruff** | Python dependency management and linting |

> `litellm`, `langchain-litellm`, `langchain-google-genai`, `langchain-experimental`, `sqlalchemy`, `typer`, `tenacity`, `rich`, `aiofiles` and `orjson` are listed in `pyproject.toml` but are not imported anywhere in the backend.

---

## Project structure

```text
AgentVortex/
├── api.py                     # FastAPI app: lifespan bootstrap, chat/SSE/approve/memory/STT endpoints
├── main.py                    # Interactive terminal client (same graph, in-process)
├── state.py                   # AgentState TypedDict
├── schemas.py                 # Plan schema returned by the planner
├── config.yaml                # LLM model / temperature / timeout
├── nodes/
│   ├── builder.py             # StateGraph wiring and routing
│   ├── planner.py             # Structured planning + tool routing rules
│   ├── risk.py                # TOOL_RISK table, risk routing, auto_approve
│   ├── approval.py            # interrupt()-based HITL node
│   └── executor.py            # Tool-calling executor prompt + debug logging
├── core_setup/
│   ├── bootstrap.py           # Creates conversations, checkpoint and store tables
│   ├── checkpointer.py        # AsyncPostgresSaver context manager
│   ├── llm.py                 # ChatOpenAI → OpenRouter, invoke / structured_invoke
│   ├── tools.py               # Tool registry, planner tool descriptions
│   ├── mcp_client.py          # FastMCP clients: Playwright (stdio), WhatsApp (HTTP + bearer)
│   ├── playwright_stealth.js  # Browser init script
│   ├── google_auth_check.py   # Shared OAuth scopes, "is Google configured?"
│   ├── google_service.py      # Loads/refreshes token.pickle, builds Gmail/Calendar clients
│   └── setup_google.py        # One-time OAuth flow that writes token.pickle
├── tools/                     # LangChain @tool wrappers (browser, WhatsApp, Gmail, Calendar, ...)
├── memory/
│   ├── conversations.py       # conversations table CRUD
│   ├── title_generator.py     # LLM-generated conversation titles
│   └── ltm/                   # Long-term memory: extract → dedupe → store → retrieve
├── frontend/                  # Next.js 16 web console (single page: src/app/page.tsx)
├── mcp-whatsapp/              # Vendored Go WhatsApp MCP server (own README, tests, CI, MIT licence)
├── firmware/                  # Vortex One ESP32-S3 firmware (own README and docs/)
├── generated_pdfs/            # Output of generate_pdf (bind-mounted)
├── generated_excels/          # Output of generate_excel (bind-mounted)
├── Dockerfile                 # Agent image: Python 3.14, Node 20, Playwright Chrome, uv
├── docker-compose.yml         # postgres, whatsapp-mcp, agent, frontend
├── .env.example               # Environment template
└── pyproject.toml / uv.lock   # Python dependencies
```

Each of these subprojects has its own documentation:

- **WhatsApp sidecar:** [`mcp-whatsapp/README.md`](mcp-whatsapp/README.md)
- **Handheld firmware:** [`firmware/README.md`](firmware/README.md), [`firmware/docs/ARCHITECTURE.md`](firmware/docs/ARCHITECTURE.md), [`firmware/docs/HARDWARE.md`](firmware/docs/HARDWARE.md), [`firmware/docs/MILESTONES.md`](firmware/docs/MILESTONES.md)

---

## Getting started

### Prerequisites

- **Docker** with **Docker Compose v2**
- An **OpenRouter API key**
- For WhatsApp: a phone with WhatsApp that can link a device
- For Gmail and Calendar: a Google Cloud OAuth client (Desktop app), plus [uv](https://docs.astral.sh/uv/) and Python ≥ 3.12 on the host for the one-time OAuth step

### 1. Clone and configure

```bash
git clone https://github.com/CherukuriPavanKumar/Agent-Vortex.git AgentVortex
cd AgentVortex
cp .env.example .env
```

Edit `.env`:

```bash
OPENROUTER_API_KEY=<your key>
WHATSAPP_MCP_TOKEN=<output of: openssl rand -hex 32>
# Optional: require a password for the API and web console
AGENT_PASSWORD=<choose one>
```

`DATABASE_URL` and `WHATSAPP_MCP_URL` in `.env.example` already use the Compose service hostnames, and Compose overrides them for the `agent` service anyway.

### 2. (Optional) Set up Google OAuth

Do this on the **host**, not inside the container. The OAuth flow opens a browser.

1. In Google Cloud Console, enable the **Gmail API** and **Google Calendar API**. Configure the OAuth consent screen and add yourself as a test user. Then create an **OAuth client ID** of type *Desktop app*.
2. Save the downloaded JSON as `credentials.json` in the repository root.
3. Run the one-time flow. It writes `token.pickle` with the scopes from `core_setup/google_auth_check.py`:

   ```bash
   uv sync
   uv run python -m core_setup.setup_google
   ```

   > Use `-m`. Running `python core_setup/setup_google.py` directly fails with `ModuleNotFoundError: core_setup`, even though `google_service.py`'s error message suggests that command.

`docker-compose.yml` always bind-mounts `./credentials.json` and `./token.pickle`. If you skip this step, Docker creates empty **directories** with those names on the host. The agent then sees no `credentials.json` file and leaves the Google tools disabled. If you set up Google later, delete those directories first.

### 3. Start the stack

```bash
docker compose up -d --build
docker compose ps
docker compose logs -f agent      # follow the startup sequence
```

| Service | Host address | Purpose |
|---|---|---|
| `frontend` | http://localhost:3000 | Web console |
| `agent` | http://localhost:8000 | FastAPI backend (interactive docs at `/docs`) |
| `whatsapp-mcp` | http://127.0.0.1:8765/pair | WhatsApp pairing page (loopback only) |
| `postgres` | `localhost:5433` | PostgreSQL (`postgres` / `postgres`, db `agent_vortex`) |

There is no separate migration step. On every start, `bootstrap_database()` creates the `conversations` table and runs `setup()` on the checkpointer and the store.

### 4. Pair WhatsApp

1. Open **http://localhost:8765/pair** on the Docker host.
2. On your phone, go to WhatsApp → *Settings* → *Linked devices* → *Link a device* and scan the QR code.

The session is kept in the `whatsapp_data` volume. See [`mcp-whatsapp/README.md`](mcp-whatsapp/README.md) for how the sidecar works.

### Running without Docker (advanced)

The backend can run on the host, but the Docker image installs several things you'll need to provide yourself: Node 20 (for `npx @playwright/mcp`), Playwright's Chrome, and WeasyPrint's Cairo/Pango libraries.

```bash
docker compose up -d postgres whatsapp-mcp          # infrastructure only
# in .env:
#   DATABASE_URL=postgresql://postgres:postgres@localhost:5433/agent_vortex
#   WHATSAPP_MCP_URL=http://127.0.0.1:8765/mcp
uv sync
uv run uvicorn api:app --reload --port 8000
cd frontend && npm install && npm run dev            # http://localhost:3000
```

> [!CAUTION]
> `core_setup/mcp_client.py` passes the absolute path `/app/core_setup/playwright_stealth.js` to Playwright MCP. That path only exists in the container. On the host, browser tools fail until that path exists or the argument is changed. This setup has not been verified end to end.

---

## Environment configuration

### Agent backend (`.env`, read by `api.py`, `main.py` and `core_setup/`)

| Variable | Required | Default | Description |
|---|---|---|---|
| `OPENROUTER_API_KEY` | **Yes** | — | Used by the LLM client in `core_setup/llm.py` and as the default STT provider |
| `DATABASE_URL` | **Yes** | — (Compose sets it) | PostgreSQL connection string for checkpoints, store and conversations |
| `WHATSAPP_MCP_URL` | No | `http://127.0.0.1:8765/mcp` | WhatsApp MCP endpoint. Compose sets `http://whatsapp-mcp:8765/mcp` |
| `WHATSAPP_MCP_TOKEN` | Yes, for WhatsApp under Compose | `changeme-set-in-dotenv` (Compose fallback) | Shared bearer token. Compose passes it to the sidecar and the agent sends it with every call |
| `WHATSAPP_SHARED_MEDIA_DIR` | No | unset (Compose sets `/app/shared_media`) | Where `whatsapp_send_file` stages files so the sidecar can read them |
| `AGENT_PASSWORD` | No | empty, so auth is off | Shared password for `/api/*`. Not in `.env.example` |
| `OPENAI_API_KEY` | No | — | If set, and `STT_PROVIDER` isn't `openrouter`, transcription goes to OpenAI directly. Not in `.env.example` |
| `STT_PROVIDER` | No | — | Set to `openrouter` to force OpenRouter even when `OPENAI_API_KEY` is set |
| `STT_MODEL` | No | `whisper-1` (OpenAI) / `openai/whisper-large-v3-turbo` (OpenRouter) | Any model with "whisper" in its name uses the transcription API. Other models get the audio as chat `input_audio` |

### Other components

| Variable | Where | Description |
|---|---|---|
| `NEXT_PUBLIC_API_URL` | `frontend` | Backend URL used by the browser. Default `http://localhost:8000`. **Next.js inlines it at build time**, and `frontend/Dockerfile` hardcodes it during `npm run build`. Setting it under `environment:` in Compose doesn't change it. Rebuild the frontend with a different value to point the UI at another host |
| `WHATSAPP_MCP_ADDR`, `WHATSAPP_MCP_MEDIA_ROOT` | `whatsapp-mcp` | Set in `docker-compose.yml` (`0.0.0.0:8765`, `/app/shared_media`) |
| `CONFIG_VORTEX_WIFI_SSID`, `CONFIG_VORTEX_WIFI_PASS`, `CONFIG_VORTEX_BACKEND_URL`, `CONFIG_VORTEX_BACKEND_PASSWORD` | `firmware/` (Kconfig) | Wi-Fi and backend settings for the handheld. Set them in `menuconfig` or a local sdkconfig. Never commit real values |

### Files

| File | Purpose | Committed? |
|---|---|---|
| `config.yaml` | `llm.model`, `llm.temperature`, `llm.timeout` (`llm.max_retries` is present but not read) | Yes |
| `credentials.json` | Google OAuth client secret | No (`.gitignore`) |
| `token.pickle` | Google OAuth user token (refreshed automatically) | No (`.gitignore`) |

---

## Usage

### Web console

Open http://localhost:3000. If `AGENT_PASSWORD` is set, log in first. The token is kept in `localStorage`. Create or select a conversation and type a request. The reply streams in. When the plan needs approval, an approval card shows the risk level, the steps and the tools. Approve or reject it there.

Each tool shows up as a step while it runs, before and after approval. Generated PDFs and spreadsheets get a download button. **Stop** ends a run, but an email or message that has already gone out can't be recalled. A run continues if you switch threads or close the page, and shows its progress when you come back. Threads can be searched by name, renamed and deleted from the sidebar. Deleting one keeps its generated files and long-term memories.

### Terminal client

The container runs Uvicorn by default. To use the terminal REPL instead, start a second process in the running container:

```bash
docker compose exec agent python main.py
```

You'll see the six-step startup, a list of conversations (pick a number or `N` for new), and then a `You:` prompt. Type `exit` or `quit` to leave. Long-term memory extraction runs when the session ends.

```text
Approval Required

Risk Level: high

Planned Actions:
1. List files in generated_pdfs using terminal_tool

Tools:
• terminal_tool

Approve? (y/n):
```

### HTTP API

All routes except `/api/auth` need `Authorization: Bearer <AGENT_PASSWORD>` when a password is set.

| Method and path | Purpose |
|---|---|
| `POST /api/auth` | `{"password"}` → `{"authenticated", "token"}` |
| `GET /api/conversations` | List conversations (`id`, `title`, `created_at`) |
| `POST /api/conversations` | Create a conversation → `{"id"}` |
| `PATCH /api/conversations/{id}` | `{"title"}`. Rename |
| `DELETE /api/conversations/{id}` | Delete the conversation and its messages, stopping it first if it is running |
| `GET /api/chat/{id}` | Messages (assistant entries include `steps`), any pending `interrupt`, and whether it is `running` |
| `POST /api/chat/{id}/stream` | `{"message"}` → SSE events `token`, `tool`, `tool_end`, `interrupt`, `done`, `stopped`, `error`, `title`. Disconnecting cancels the run unless `"keep_running": true` is sent |
| `POST /api/chat/{id}/stop` | Stop the active run → `{"stopped": bool}` |
| `POST /api/chat/{id}` | Blocking version → `{"status": "success" \| "interrupt" \| "error", ...}` |
| `POST /api/approve/{id}` | `{"approved": bool}`. Resumes the paused graph (blocking response) |
| `POST /api/approve/{id}/stream` | Same, but streams the SSE events above |
| `GET /api/files/{pdf\|excel}/{name}` | Download a generated file |
| `POST /api/conversations/{id}/memories` | Run long-term memory extraction for that conversation |
| `POST /api/audio/transcribe` | Raw 16 kHz mono PCM16 WAV body (≤ 512 KB) → `{"text"}` |

```bash
API=http://localhost:8000
ID=$(curl -s -X POST $API/api/conversations | python3 -c 'import sys,json;print(json.load(sys.stdin)["id"])')

curl -N -X POST $API/api/chat/$ID/stream \
  -H 'Content-Type: application/json' \
  -d '{"message": "What is on my calendar this week?"}'

# If the stream ended with an "interrupt" event:
curl -s -X POST $API/api/approve/$ID \
  -H 'Content-Type: application/json' \
  -d '{"approved": true}'
```

Generated files show up on the host in `generated_pdfs/` and `generated_excels/` through bind mounts.

### Vortex One handheld

Building, flashing, wiring and button behaviour are covered in [`firmware/README.md`](firmware/README.md). The device uses `/api/auth`, `/api/conversations`, `/api/audio/transcribe`, `/api/chat/{id}/stream` and `/api/approve/{id}`.

---

## Configuration and customization

**Change the model.** Edit [`config.yaml`](config.yaml) and restart the agent. Under Compose, the file is bind-mounted, so `docker compose restart agent` is enough. Any OpenRouter model ID works if it supports tool calling and structured output:

```yaml
llm:
  model: "deepseek/deepseek-v4.1-flash-1017"
  temperature: 1.0
  timeout: 120
```

To use a provider other than OpenRouter, you have to edit `get_llm()` in [`core_setup/llm.py`](core_setup/llm.py). There is no provider switch.

**Add a tool.**

1. Write a LangChain `@tool` function in `tools/`. Return error strings instead of raising, which is the convention the existing tools follow.
2. Register it in `BASE_TOOLS` (or a new conditional group) in [`core_setup/tools.py`](core_setup/tools.py) and optionally add a planner-facing entry to `TOOL_DESCRIPTIONS`.
3. Give it a risk level in `TOOL_RISK` in [`nodes/risk.py`](nodes/risk.py). Without one it defaults to `medium` and needs approval.
4. If it needs special routing, add a rule to the planner prompt in [`nodes/planner.py`](nodes/planner.py).

**Expose more WhatsApp tools.** Add a wrapper in [`tools/whatsapp_tool.py`](tools/whatsapp_tool.py) that calls `wa_client.call_tool("<sidecar tool name>", {...})`, then register it as described above. The sidecar's full tool list is in [`mcp-whatsapp/README.md`](mcp-whatsapp/README.md).

**Change Playwright behaviour.** The headless, isolated, timeout, viewport and user-agent flags are set in `core_setup/mcp_client.py`.

**Change agent behaviour.** Identity, browser-first policy, terminal scope and reply length are set in the system prompts in `nodes/executor.py` and `nodes/planner.py`.

> The WhatsApp phone helper `normalize_phone_number()` assumes **India (+91)** for 10-digit numbers. Pass numbers in full international form if you're elsewhere.

---

## Development

| Area | Command | Status |
|---|---|---|
| Python lint | `uv run ruff check .` | Configured (Ruff is the only dev dependency). It currently reports 6 auto-fixable findings: unused imports and placeholder-less f-strings |
| Python tests | — | **No backend test suite exists yet** |
| Frontend lint | `cd frontend && npm run lint` | ESLint (`eslint-config-next`) |
| Frontend build / type-check | `cd frontend && npm run build` | |
| WhatsApp sidecar | `cd mcp-whatsapp && make test` (also `vet`, `lint`, `test-race`, `smoke`) | Go unit and e2e tests plus CI, inherited from the upstream project ([`mcp-whatsapp/.github/workflows/ci.yml`](mcp-whatsapp/.github/workflows/ci.yml)). This CI doesn't run for the Agent Vortex repo as a whole |
| Firmware | `cd firmware && pio run` | See [`firmware/README.md`](firmware/README.md) |
| Firmware hardware check | `python3 firmware/tools/test_mic_and_display.py --port /dev/ttyACM0` | Needs `pyserial` and a connected board |
| Compose validation | `docker compose config --quiet` | |

Useful while developing:

- The Compose `agent` service bind-mounts `tools/`, `core_setup/`, `nodes/`, `memory/`, `api.py`, `config.yaml`, `schemas.py` and `state.py`. Code changes only need `docker compose restart agent`, not a rebuild.
- `executor_node` prints a `[Tool Selection]` block to stdout on every step, showing which tools were available and which were chosen. It warns when `terminal_tool` is picked for something that looks like a web task. Watch it with `docker compose logs -f agent`.
- Logging is plain `print()` to stdout. There is no structured logging or log-level configuration.

---

## Security considerations

This project gives an LLM your messaging accounts, email, calendar, a browser and a shell. Read this section before you deploy it.

- **Shell access.** `terminal_tool` runs any command in the agent container. The container has your bind-mounted source, `credentials.json`, `token.pickle`, and network access to PostgreSQL and the WhatsApp sidecar. Approval is required only when the planner declares the tool (see [the HITL caveat](#what-this-does-and-does-not-guarantee)).
- **API exposure.** Compose publishes port `8000` on all interfaces, and CORS allows `*`. When `AGENT_PASSWORD` is empty, which is the default, anyone who can reach that port can run the agent. When it is set, the password is compared in plain text and sent back as the bearer token. There are no sessions, expiry or rate limiting. Keep the backend on a trusted network or put it behind a reverse proxy with real authentication.
- **Database.** PostgreSQL uses `postgres`/`postgres` and is published on host port `5433` on all interfaces. Change the credentials and the port binding before running on a shared network.
- **WhatsApp.** The sidecar's `/pair` page is unauthenticated and bound to `127.0.0.1` on the host. Anyone with host access can link a device. Replace the fallback `WHATSAPP_MCP_TOKEN` with a random secret.
- **Google tokens.** `token.pickle` holds a refreshable token with `gmail.modify`, `gmail.send`, `gmail.readonly` and full `calendar` scopes. Treat it like a password. Both Google files are git-ignored. Keep them that way.
- **Browser automation.** Playwright runs with `--no-sandbox` and `--ignore-https-errors`, uses a desktop Chrome user-agent and sets an init script that hides `navigator.webdriver`. Make sure automated access is allowed by the sites you point it at.
- **Prompt injection.** Web pages, emails and WhatsApp messages the agent reads are passed back to the model as tool output. Content from them can steer later tool calls, and approval only covers declared tools.
- **Logs.** The executor prints tool selections, and the tool wrappers log contact names and file paths. Container logs can contain personal data.
- **Committed artifacts.** Check what you commit. `.playwright-mcp/` contains tracked page snapshots from browsing sessions. Firmware Kconfig defaults (`firmware/src/Kconfig.projbuild`, `firmware/sdkconfig.defaults`) are tracked too, so don't put real Wi-Fi or backend credentials in them.

There has been no security audit. Do not assume Agent Vortex is secure by default.

---

## Roadmap

Drawn from the current code and the project docs. Items are listed only where the repository shows evidence of them.

**Done**
- Planner, risk, approval and executor graph with checkpointed HITL
- PostgreSQL persistence for conversations and long-term memory
- Playwright MCP browser tools, DuckDuckGo web search
- WhatsApp MCP sidecar with 10 wrapped tools, Gmail and Calendar
- FastAPI and SSE backend, Next.js console, Docker Compose deployment
- Vortex One firmware milestones M1–M3 and M5–M7 (boot, display, LVGL, buttons, microphone, speech-to-text and streaming)

**In progress / next**
- Vortex One M4 (touch, blocked on hardware), M8 (full push-to-talk and HITL voice flow), M9 (speaker), M10 (integration testing). See [`firmware/docs/MILESTONES.md`](firmware/docs/MILESTONES.md)

**Gaps worth closing** (identified from the code, not yet scheduled)
- Check executor tool calls against the approved `planned_tools`, and route empty-plan tool calls through risk assessment
- Semantic, query-based long-term memory retrieval (the store supports an embedding index, which isn't configured)
- Context-window management for long conversations
- Actually use the LiteLLM dependency, or remove it, along with the other unused dependencies
- A backend test suite and root-level CI
- Calendar update and delete, and wrapping more of the sidecar's WhatsApp tools

---

## Limitations

- **HITL coverage.** Approval follows what the planner says it will do, not what the executor does (details [above](#what-this-does-and-does-not-guarantee)).
- **Single user.** Memory is keyed by the backend's OS user, and there are no per-user accounts.
- **One LLM, one provider.** It uses OpenRouter through `ChatOpenAI`, with no fallback model. `max_retries` in `config.yaml` isn't used. The chosen model must support tool calling and structured output, or the planner fails with `"Planner failed."`.
- **No context management.** The full message history is sent on every turn.
- **Memory retrieval.** Only the first 10 memories are retrieved and deduplicated against, and they aren't ranked by relevance.
- **Memory extraction is triggered.** It runs at the end of a CLI session or when a client calls the memory endpoint. API conversations that are never "left" are never mined.
- **WhatsApp availability isn't checked.** The tools are registered even when the sidecar is down, and calls fail at runtime. Phone normalisation assumes +91.
- **Docker-specific paths.** The Playwright init script and the WhatsApp file resolver use paths under `/app/`.
- **Web search.** It depends on scraping DuckDuckGo Lite's HTML and can be rate-limited.
- **Frontend API URL** is fixed at image build time.
- **Shutdown.** The FastAPI shutdown hook doesn't extract memories, even though a comment says it does.
- **Resources.** The agent image includes Chrome, Node and WeasyPrint's native libraries, so it is large. Hardware requirements haven't been measured.

---

## License and acknowledgements

**License: needs confirmation.** There is no `LICENSE` file at the repository root, and `pyproject.toml` doesn't declare one. A previous version of this README said "MIT". Until a root `LICENSE` file is added, the licence for the Agent Vortex code is undefined.

The vendored [`mcp-whatsapp/`](mcp-whatsapp/) directory is under the **MIT License**, © 2025 Luke Harries and © 2026 Chris Lloyd-Jones (see [`mcp-whatsapp/LICENSE`](mcp-whatsapp/LICENSE)). It comes from [Sealjay/mcp-whatsapp](https://github.com/Sealjay/mcp-whatsapp), itself a rewrite of [lharries/whatsapp-mcp](https://github.com/lharries/whatsapp-mcp), and builds on [whatsmeow](https://github.com/tulir/whatsmeow). It isn't affiliated with Meta or WhatsApp.

Agent Vortex also builds on [LangGraph](https://github.com/langchain-ai/langgraph), [FastMCP](https://github.com/jlowin/fastmcp), [Playwright MCP](https://github.com/microsoft/playwright-mcp), [FastAPI](https://fastapi.tiangolo.com/), [Next.js](https://nextjs.org/), [ESP-IDF](https://github.com/espressif/esp-idf) and [LVGL](https://lvgl.io/).
