import base64
import getpass
import json
import os
from contextlib import aclosing, asynccontextmanager
from typing import Any
from uuid import UUID

from fastapi import FastAPI, HTTPException, Request, Depends
from fastapi.middleware.cors import CORSMiddleware
from fastapi.responses import FileResponse, StreamingResponse
from pydantic import BaseModel, Field
from dotenv import load_dotenv

from langchain_core.messages import HumanMessage, AIMessage
from langgraph.types import Command

from core_setup.bootstrap import bootstrap_database
from core_setup.checkpointer import get_checkpointer
from core_setup.llm import health_check
from core_setup.tools import load_tools
from core_setup.mcp_client import initialize_browser_mcp, shutdown_browser_mcp
from core_setup.errors import public_error, public_state_error
from core_setup.files import resolve_generated_file
from core_setup.history import build_history, stop_messages
from core_setup.runs import follow_run, is_running, start_run, stop_run
from core_setup.streaming import final_reply, normalize_content, stream_reply_events
from nodes.builder import build_graph

from memory.conversations import (
    create_conversation,
    delete_conversation,
    get_conversation,
    list_conversations,
    set_title_if_empty,
    update_title,
)
from memory.title_generator import generate_title
from memory.ltm.service import extract_and_store_memories

load_dotenv()


# ==========================================================
# Global State
# ==========================================================

app_state: dict[str, Any] = {}

AGENT_PASSWORD = os.getenv("AGENT_PASSWORD", "")


# ==========================================================
# Lifespan
# ==========================================================

@asynccontextmanager
async def lifespan(app: FastAPI):
    """Startup and shutdown lifecycle for the FastAPI app."""

    print("[API] Bootstrapping database...")
    await bootstrap_database()

    print("[API] Checking LLM...")
    llm_status = await health_check()
    print(f"  LLM Response: {llm_status}")

    from core_setup.google_auth_check import is_google_configured
    if is_google_configured():
        print("[API] Checking Google OAuth token...")
        try:
            from core_setup.google_service import get_google_credentials
            get_google_credentials()
            print("  Google OAuth token valid/refreshed.")
        except Exception as e:
            print(f"  Google OAuth check warning: {e}")

    print("[API] Connecting Browser MCP...")
    await initialize_browser_mcp()

    print("[API] Loading tools...")
    tools = load_tools()
    app_state["tools"] = tools

    print("[API] Connecting checkpointer...")
    checkpointer_ctx = get_checkpointer()
    checkpointer = await checkpointer_ctx.__aenter__()
    app_state["checkpointer_ctx"] = checkpointer_ctx

    print("[API] Building graph...")
    graph = build_graph(tools=tools, checkpointer=checkpointer)
    app_state["graph"] = graph

    if AGENT_PASSWORD:
        print(f"[API] Auth enabled (password set)")
    else:
        print("[API] Auth disabled (no AGENT_PASSWORD in .env)")

    print("[API] Ready.\n")
    yield

    # Shutdown — extract memories for all active threads
    print("[API] Shutting down...")

    try:
        await checkpointer_ctx.__aexit__(None, None, None)
    except Exception as e:
        print(f"  Checkpointer exit error: {e}")

    try:
        await shutdown_browser_mcp()
    except Exception as e:
        print(f"  Browser MCP shutdown error: {e}")


# ==========================================================
# App
# ==========================================================

app = FastAPI(lifespan=lifespan)

app.add_middleware(
    CORSMiddleware,
    allow_origins=["*"],
    allow_credentials=True,
    allow_methods=["*"],
    allow_headers=["*"],
)


# ==========================================================
# Authentication
# ==========================================================

async def verify_auth(request: Request):
    """
    Simple token-based auth.
    Frontend sends 'Authorization: Bearer <password>' header.
    Skipped if AGENT_PASSWORD is not set.
    """
    if not AGENT_PASSWORD:
        return

    # Allow the auth endpoint itself
    if request.url.path == "/api/auth":
        return

    auth_header = request.headers.get("Authorization", "")
    if not auth_header.startswith("Bearer "):
        raise HTTPException(status_code=401, detail="Unauthorized")

    token = auth_header[7:]
    if token != AGENT_PASSWORD:
        raise HTTPException(status_code=401, detail="Invalid password")


# ==========================================================
# Schemas
# ==========================================================

class ChatRequest(BaseModel):
    message: str
    keep_running: bool = False


class RenameRequest(BaseModel):
    title: str = Field(max_length=120)


class ApproveRequest(BaseModel):
    approved: bool


class AuthRequest(BaseModel):
    password: str


# ==========================================================
# Helpers
# ==========================================================

def _build_config(conversation_id: str) -> dict:
    return {
        "recursion_limit": 50,
        "configurable": {
            "thread_id": conversation_id,
            "user_id": getpass.getuser(),
            "tools": app_state.get("tools"),
        },
    }


def _pending_interrupt(state) -> dict | None:
    """The approval request the graph is paused on, if any."""
    for task in getattr(state, "tasks", None) or []:
        if getattr(task, "interrupts", None):
            iv = task.interrupts[0].value
            return {
                "risk_level": iv.get("risk_level") or iv.get("risk", "low"),
                "plan": iv.get("plan", []),
                "planned_tools": iv.get("planned_tools", iv.get("tools", [])),
            }
    return None


def _sse_event(data: dict) -> str:
    """Format a single SSE event."""
    return f"data: {json.dumps(data)}\n\n"


# ==========================================================
# Endpoints — Auth
# ==========================================================

@app.post("/api/auth")
async def authenticate(req: AuthRequest):
    """Verify password and return success if correct."""
    if not AGENT_PASSWORD:
        return {"authenticated": True}

    if req.password == AGENT_PASSWORD:
        return {"authenticated": True, "token": AGENT_PASSWORD}

    raise HTTPException(status_code=401, detail="Wrong password")


# ==========================================================
# Endpoints — Voice / Speech-to-Text (M7)
# ==========================================================

MAX_AUDIO_UPLOAD_BYTES = 512 * 1024  # 512 KB (~16 s @ 16 kHz mono PCM16 WAV)


@app.post("/api/audio/transcribe", dependencies=[Depends(verify_auth)])
async def transcribe_audio(request: Request):
    """
    Transcribe raw 16 kHz mono PCM16 WAV audio uploaded by the handheld.
    Uses server-side .env credentials (never embedded in ESP32 firmware).
    Defaults to OpenRouter's /audio/transcriptions endpoint using
    openai/whisper-large-v3-turbo (with fallback to multimodal chat input_audio
    when STT_MODEL is a multimodal LLM, or direct OpenAI when OPENAI_API_KEY is set).
    """
    audio_bytes = await request.body()
    if not audio_bytes:
        raise HTTPException(status_code=400, detail="Empty audio body")
    if len(audio_bytes) > MAX_AUDIO_UPLOAD_BYTES:
        raise HTTPException(status_code=413, detail="Audio exceeds 512 KB limit")
    if len(audio_bytes) < 44 or audio_bytes[:4] != b"RIFF":
        raise HTTPException(status_code=400, detail="Expected RIFF/WAVE PCM16 body")

    try:
        from openai import AsyncOpenAI

        openai_key = os.getenv("OPENAI_API_KEY", "").strip()
        openrouter_key = os.getenv("OPENROUTER_API_KEY", "").strip()
        provider = os.getenv("STT_PROVIDER", "").strip().lower()

        if openai_key and provider != "openrouter":
            client = AsyncOpenAI(api_key=openai_key)
            stt_model = os.getenv("STT_MODEL", "whisper-1")
            result = await client.audio.transcriptions.create(
                model=stt_model,
                file=("audio.wav", audio_bytes, "audio/wav"),
            )
            return {"text": result.text.strip()}

        if not openrouter_key:
            raise RuntimeError("Neither OPENROUTER_API_KEY nor OPENAI_API_KEY is set")

        stt_model = os.getenv("STT_MODEL") or "openai/whisper-large-v3-turbo"
        client = AsyncOpenAI(
            api_key=openrouter_key,
            base_url="https://openrouter.ai/api/v1",
        )

        if "whisper" in stt_model.lower():
            result = await client.audio.transcriptions.create(
                model=stt_model,
                file=("audio.wav", audio_bytes, "audio/wav"),
            )
            return {"text": (result.text or "").strip()}

        b64_audio = base64.b64encode(audio_bytes).decode("ascii")
        resp = await client.chat.completions.create(
            model=stt_model,
            temperature=0.0,
            messages=[
                {
                    "role": "user",
                    "content": [
                        {
                            "type": "text",
                            "text": (
                                "Transcribe the spoken speech in this audio verbatim. "
                                "Output ONLY the exact transcribed text with no commentary, "
                                "markdown, or surrounding quotes. If there is no intelligible "
                                "speech (only silence or background noise), output an empty string."
                            ),
                        },
                        {
                            "type": "input_audio",
                            "input_audio": {
                                "data": b64_audio,
                                "format": "wav",
                            },
                        },
                    ],
                }
            ],
        )
        text = (resp.choices[0].message.content or "").strip()
        return {"text": text}
    except Exception as e:
        raise HTTPException(
            status_code=500,
            detail=public_error(e, "Transcription", message="Transcription failed."),
        )


# ==========================================================
# Endpoints — Conversations
# ==========================================================

@app.get("/api/conversations", dependencies=[Depends(verify_auth)])
async def get_conversations():
    convos = list_conversations()
    return [
        {
            "id": str(c[0]),
            "title": c[1] or "Untitled",
            "created_at": c[2],
        }
        for c in convos
    ]


@app.post("/api/conversations", dependencies=[Depends(verify_auth)])
async def create_new_conversation():
    convo_id = create_conversation()
    return {"id": convo_id}


@app.patch("/api/conversations/{conversation_id}", dependencies=[Depends(verify_auth)])
async def rename_conversation(conversation_id: UUID, req: RenameRequest):
    title = " ".join(req.title.split())
    if not title:
        raise HTTPException(status_code=422, detail="Title can't be empty")
    if not update_title(str(conversation_id), title):
        raise HTTPException(status_code=404, detail="Conversation not found")
    return {"id": str(conversation_id), "title": title}


@app.delete("/api/conversations/{conversation_id}", dependencies=[Depends(verify_auth)])
async def remove_conversation(conversation_id: UUID):
    """
    Delete a conversation and its messages, stopping it first if it is
    running. Long-term memories and generated files are kept.
    """
    graph = app_state.get("graph")
    if not graph:
        raise HTTPException(status_code=500, detail="Graph not initialized")

    convo_id = str(conversation_id)
    await stop_run(convo_id)
    try:
        await graph.checkpointer.adelete_thread(convo_id)
        deleted = delete_conversation(convo_id)
    except Exception as e:
        raise HTTPException(
            status_code=500,
            detail=public_error(e, f"Delete {convo_id}"),
        )
    if not deleted:
        raise HTTPException(status_code=404, detail="Conversation not found")
    return {"deleted": True}


# ==========================================================
# Endpoints — Chat History
# ==========================================================

@app.get("/api/chat/{conversation_id}", dependencies=[Depends(verify_auth)])
async def get_chat_history(conversation_id: str):
    graph = app_state.get("graph")
    if not graph:
        raise HTTPException(status_code=500, detail="Graph not initialized")

    config = {"configurable": {"thread_id": conversation_id}}
    running = is_running(conversation_id)
    state = await graph.aget_state(config)

    return {
        "messages": build_history(state.values.get("messages", []), running),
        "interrupt": None if running else _pending_interrupt(state),
        "running": running,
    }


# ==========================================================
# Endpoints — Streaming Chat
# ==========================================================

async def _run_events(graph, config: dict, conversation_id: str, graph_input):
    """Run the graph and yield SSE payloads, ending with interrupt/done/error."""
    accumulated = ""

    try:
        events = graph.astream_events(graph_input, config=config, version="v2")

        # Only the executor's text is the reply; planner JSON and
        # other internal model calls are filtered out.
        async for payload in stream_reply_events(events):
            if payload["type"] == "token":
                accumulated += payload["content"]
            yield payload

    except Exception as e:
        yield {
            "type": "error",
            "content": public_error(e, f"Chat stream {conversation_id}"),
        }
        return

    # After stream completes, check for interrupt
    try:
        state = await graph.aget_state(config)
        interrupt = _pending_interrupt(state)
        if interrupt:
            yield {"type": "interrupt", **interrupt}
        else:
            # Get the final full message from state
            yield {
                "type": "done",
                "content": final_reply(state.values.get("messages", []), accumulated),
            }
    except Exception as e:
        fallback = public_error(e, f"Chat stream final state {conversation_id}")
        yield {"type": "done", "content": accumulated or fallback}


async def _with_title(events, conversation_id: str, message: str):
    """Pass events through, then name the conversation if it has no title."""
    failed = False
    async for payload in events:
        failed = payload["type"] == "error"
        yield payload

    if failed:
        return

    try:
        convo = get_conversation(conversation_id)
        if convo and not convo[1]:  # Title is None initially
            title = await generate_title(message)
            # The user may have renamed it while the title was generated.
            if set_title_if_empty(conversation_id, title):
                yield {"type": "title", "content": title}
    except Exception as e:
        print(f"[Title Generation Error]: {e}")


def _stream_run(graph, config: dict, conversation_id: str, events, keep_running: bool):
    """Start `events` as the conversation's active run and stream it as SSE."""

    async def on_stop(partial_text: str) -> str:
        state = await graph.aget_state(config)
        closing = stop_messages(state.values.get("messages", []), partial_text)
        # As the executor's output, so the turn is over and nothing is pending.
        await graph.aupdate_state(config, {"messages": closing}, as_node="executor")
        return closing[-1].content

    run = start_run(conversation_id, events, on_stop)

    async def sse():
        async with aclosing(follow_run(run, keep_running)) as payloads:
            async for payload in payloads:
                yield _sse_event(payload)

    return StreamingResponse(
        sse(),
        media_type="text/event-stream",
        headers={
            "Cache-Control": "no-cache",
            "Connection": "keep-alive",
            "X-Accel-Buffering": "no",
        },
    )


@app.post("/api/chat/{conversation_id}/stream", dependencies=[Depends(verify_auth)])
async def chat_stream(conversation_id: str, req: ChatRequest):
    """
    SSE streaming endpoint.

    Events sent:
      - {type: "token", content: "..."}    — incremental LLM text
      - {type: "tool", id, name, detail}   — a tool started
      - {type: "tool_end", id, ok, file?}  — that tool finished
      - {type: "interrupt", ...}           — HITL approval required
      - {type: "done", content: "..."}     — final complete message
      - {type: "stopped", content: "..."}  — the user stopped the run
      - {type: "error", content: "..."}    — error
      - {type: "title", content: "..."}    — generated conversation title

    With keep_running the run survives the client disconnecting, and a
    second run in the same conversation is refused. Without it (the
    handheld), disconnecting cancels the run.
    """
    graph = app_state.get("graph")
    if not graph:
        raise HTTPException(status_code=500, detail="Graph not initialized")
    if req.keep_running and is_running(conversation_id):
        raise HTTPException(status_code=409, detail="This chat is still running.")

    config = _build_config(conversation_id)
    graph_input = {"messages": [HumanMessage(content=req.message)]}
    events = _with_title(
        _run_events(graph, config, conversation_id, graph_input),
        conversation_id,
        req.message,
    )
    return _stream_run(graph, config, conversation_id, events, req.keep_running)


@app.post("/api/chat/{conversation_id}/stop", dependencies=[Depends(verify_auth)])
async def stop_chat(conversation_id: str):
    """Stop the active run. An action already sent out can't be undone."""
    return {"stopped": await stop_run(conversation_id)}


# ==========================================================
# Endpoints — Non-streaming Chat (fallback)
# ==========================================================

@app.post("/api/chat/{conversation_id}", dependencies=[Depends(verify_auth)])
async def chat(conversation_id: str, req: ChatRequest):
    graph = app_state.get("graph")
    if not graph:
        raise HTTPException(status_code=500, detail="Graph not initialized")

    config = _build_config(conversation_id)

    try:
        result = await graph.ainvoke(
            {"messages": [HumanMessage(content=req.message)]},
            config=config,
        )

        # Generate title for first message
        try:
            state = await graph.aget_state(config)
            msg_count = len(state.values.get("messages", []))
            if msg_count <= 2:
                title = await generate_title(req.message)
                update_title(conversation_id, title)
        except Exception:
            pass

        return _format_result(result)

    except Exception as e:
        raise HTTPException(
            status_code=500,
            detail=public_error(e, f"Chat {conversation_id}"),
        )


# ==========================================================
# Endpoints — Approval
# ==========================================================

@app.post("/api/approve/{conversation_id}", dependencies=[Depends(verify_auth)])
async def approve(conversation_id: str, req: ApproveRequest):
    graph = app_state.get("graph")
    if not graph:
        raise HTTPException(status_code=500, detail="Graph not initialized")

    config = _build_config(conversation_id)

    try:
        result = await graph.ainvoke(
            Command(resume=req.approved),
            config=config,
        )
        return _format_result(result)
    except Exception as e:
        raise HTTPException(
            status_code=500,
            detail=public_error(e, f"Approve {conversation_id}"),
        )


@app.post("/api/approve/{conversation_id}/stream", dependencies=[Depends(verify_auth)])
async def approve_stream(conversation_id: str, req: ApproveRequest):
    """
    Like /api/approve, but streams the same events as /api/chat/{id}/stream.
    The run continues if the client disconnects.
    """
    graph = app_state.get("graph")
    if not graph:
        raise HTTPException(status_code=500, detail="Graph not initialized")

    config = _build_config(conversation_id)
    pending = _pending_interrupt(await graph.aget_state(config))
    # Checked after the await, with none before the run starts, so two
    # clicks can't both get through.
    if is_running(conversation_id) or not pending:
        raise HTTPException(status_code=409, detail="Nothing is waiting for approval.")

    events = _run_events(graph, config, conversation_id, Command(resume=req.approved))
    return _stream_run(graph, config, conversation_id, events, keep_running=True)


# ==========================================================
# Endpoints — Generated Files
# ==========================================================

@app.get("/api/files/{kind}/{name}", dependencies=[Depends(verify_auth)])
async def download_file(kind: str, name: str):
    """Download a PDF or Excel file the agent generated."""
    found = resolve_generated_file(kind, name)
    if not found:
        raise HTTPException(status_code=404, detail="File not found")
    path, media_type = found
    return FileResponse(path, media_type=media_type, filename=name)


# ==========================================================
# Endpoints — Memory Extraction
# ==========================================================

@app.post("/api/conversations/{conversation_id}/memories", dependencies=[Depends(verify_auth)])
async def extract_memories(conversation_id: str):
    """
    Manually trigger long-term memory extraction for a conversation.
    Called by the frontend when switching away from a conversation.
    """
    graph = app_state.get("graph")
    if not graph:
        raise HTTPException(status_code=500, detail="Graph not initialized")

    config = {"configurable": {"thread_id": conversation_id}}

    try:
        state = await graph.aget_state(config)
        messages = state.values.get("messages", [])

        if not messages:
            return {"extracted": False, "reason": "No messages in conversation"}

        await extract_and_store_memories(
            messages,
            user_id=getpass.getuser(),
            thread_id=conversation_id,
        )

        return {"extracted": True, "message_count": len(messages)}

    except Exception as e:
        raise HTTPException(
            status_code=500,
            detail=public_error(e, f"Memory extraction {conversation_id}"),
        )


# ==========================================================
# Result Formatter
# ==========================================================

def _format_result(result: dict) -> dict:
    if "__interrupt__" in result:
        interrupt = result["__interrupt__"][0].value
        return {
            "status": "interrupt",
            "risk_level": interrupt.get("risk_level") or interrupt.get("risk", "low"),
            "plan": interrupt.get("plan", []),
            "planned_tools": interrupt.get("planned_tools", interrupt.get("tools", [])),
        }

    messages = result.get("messages", [])

    if result.get("error"):
        # The raw error (e.g. planner/provider details) stays in the
        # server log. Nodes that fail end the turn with a user-facing
        # AIMessage; return that, or a generic message with a reference.
        if messages and isinstance(messages[-1], AIMessage):
            public_state_error(result["error"], "Graph run")
            return {"status": "error", "error": normalize_content(messages[-1].content)}
        return {"status": "error", "error": public_state_error(result["error"], "Graph run")}

    if not messages:
        return {"status": "success", "message": "No response."}

    return {
        "status": "success",
        "message": normalize_content(messages[-1].content),
    }
