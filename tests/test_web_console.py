"""
What the web console needs from the API: live steps, streaming after
approval, stop, readable history, file downloads, rename and delete.
Runs the real compiled graph with fake models and an in-memory
checkpointer behind the real FastAPI app.
"""

import asyncio
import json
import uuid

import httpx
import pytest
from langchain_core.language_models.fake_chat_models import GenericFakeChatModel
from langchain_core.messages import AIMessage, HumanMessage, ToolMessage
from langchain_core.tools import tool
from langgraph.checkpoint.memory import InMemorySaver

import api
import core_setup.files as files
import core_setup.runs as runs
import nodes.executor as executor
import nodes.planner as planner
from core_setup.history import STOPPED_NOTE, build_history
from nodes.builder import build_graph
from schemas import Plan
from tools.terminal_tool import run_shell

CID = str(uuid.uuid4())
tool_started: asyncio.Event = None
tool_release: asyncio.Event = None


@tool
async def web_search(query: str) -> str:
    """Fake low-risk tool that waits until the test releases it."""
    tool_started.set()
    await tool_release.wait()
    return "RAW TOOL OUTPUT"


@tool
async def gmail_send(to: str, body: str) -> str:
    """Fake medium-risk tool."""
    tool_started.set()
    await tool_release.wait()
    return "RAW TOOL OUTPUT"


ARGS = {"web_search": {"query": "weather"}, "gmail_send": {"to": "a@b.c", "body": "hi"}}


@pytest.fixture
def app(monkeypatch):
    """app(tool_name) installs a graph that calls that tool, then answers."""
    titles: dict[str, str | None] = {CID: None}

    def rename(cid, title):
        if cid not in titles:
            return False
        titles[cid] = title
        return True

    async def fake_title(message):
        return "Generated title"

    monkeypatch.setattr(api, "AGENT_PASSWORD", "")
    monkeypatch.setattr(api, "generate_title", fake_title)
    monkeypatch.setattr(api, "get_conversation", lambda c: (c, titles[c], None) if c in titles else None)
    monkeypatch.setattr(api, "update_title", rename)
    monkeypatch.setattr(api, "set_title_if_empty", lambda c, t: titles.get(c, "") is None and rename(c, t))
    monkeypatch.setattr(api, "delete_conversation", lambda c: titles.pop(c, "gone") != "gone")
    monkeypatch.setattr(planner, "build_memory_context", lambda user_id: "")
    monkeypatch.setattr(executor, "_log_tool_selection", lambda *a, **k: None)
    runs._active.clear()

    def install(tool_name):
        async def fake_plan(messages, schema):
            return Plan(plan=["do it"], tools=[tool_name])

        async def fake_invoke(messages, tools=None):
            first = isinstance(messages[-1], HumanMessage)
            text = "Let me check." if first else "Final answer."
            model = GenericFakeChatModel(messages=iter([AIMessage(content=text)]))
            reply = await model.ainvoke(messages)
            if first:
                call = {"name": tool_name, "args": ARGS[tool_name], "id": uuid.uuid4().hex}
                return AIMessage(content=reply.content, tool_calls=[call])
            return reply

        monkeypatch.setattr(planner, "structured_invoke", fake_plan)
        monkeypatch.setattr(executor, "invoke", fake_invoke)
        tools = [web_search, gmail_send]
        monkeypatch.setitem(api.app_state, "tools", tools)
        monkeypatch.setitem(api.app_state, "graph", build_graph(tools=tools, checkpointer=InMemorySaver()))
        return titles

    return install


def run(scenario, released=True):
    """Run `await scenario(client)` with the app; tools block unless released."""

    async def main():
        global tool_started, tool_release
        tool_started, tool_release = asyncio.Event(), asyncio.Event()
        if released:
            tool_release.set()
        transport = httpx.ASGITransport(app=api.app)
        async with httpx.AsyncClient(transport=transport, base_url="http://test") as client:
            return await asyncio.wait_for(scenario(client), 20)

    return asyncio.run(main())


def events_of(response):
    assert response.status_code == 200, response.text
    return [json.loads(line[6:]) for line in response.text.splitlines() if line.startswith("data: ")]


def types_of(response):
    return [e["type"] for e in events_of(response) if e["type"] != "token"]


def send(client, **extra):
    return client.post(f"/api/chat/{CID}/stream", json={"message": "hi", **extra})


async def history(client):
    return (await client.get(f"/api/chat/{CID}")).json()


# ------------------------------------------------------------ steps, history


def test_chat_streams_steps_and_history_hides_raw_output(app):
    app("web_search")

    async def scenario(client):
        return await send(client, keep_running=True), await history(client)

    response, past = run(scenario)

    assert types_of(response) == ["tool", "tool_end", "done", "title"]
    assert "RAW TOOL OUTPUT" not in response.text + json.dumps(past)
    assert past["running"] is False
    user, assistant = past["messages"]
    assert user == {"role": "user", "content": "hi"}
    assert assistant["content"] == "Let me check.\n\nFinal answer."
    [step] = assistant["steps"]
    assert (step["name"], step["detail"], step["status"]) == ("web_search", "weather", "done")


def test_history_reports_generated_files_and_failed_steps():
    def call(name, id):
        return {"name": name, "args": {"output_path": "r.pdf"}, "id": id}

    messages = [
        HumanMessage(content="report please"),
        AIMessage(content="", tool_calls=[call("generate_pdf", "1"), call("generate_pdf", "2")]),
        ToolMessage(
            content="Successfully generated PDF file.\nLocation: /app/generated_pdfs/my report.pdf\nSize: 9 bytes",
            tool_call_id="1",
        ),
        ToolMessage(content="boom", tool_call_id="2", status="error"),
    ]

    good, bad = build_history(messages)[1]["steps"]

    assert good["file"] == {"kind": "pdf", "name": "my report.pdf"}
    assert bad["status"] == "error" and "file" not in bad


# ------------------------------------------------------------ approval


def test_approval_streams_steps(app):
    app("gmail_send")

    async def scenario(client):
        first = await send(client, keep_running=True)
        approved = await client.post(f"/api/approve/{CID}/stream", json={"approved": True})
        again = await client.post(f"/api/approve/{CID}/stream", json={"approved": True})
        return first, approved, again

    first, approved, again = run(scenario)

    assert types_of(first) == ["interrupt", "title"]
    assert types_of(approved) == ["tool", "tool_end", "done"]
    assert again.status_code == 409


def test_denied_approval_runs_nothing(app):
    app("gmail_send")

    async def scenario(client):
        await send(client)
        return await client.post(f"/api/approve/{CID}/stream", json={"approved": False})

    response = run(scenario)

    assert events_of(response)[-1] == {"type": "done", "content": "Plan cancelled."}
    assert "tool" not in types_of(response)


def test_handheld_flow_is_unchanged(app):
    """The device sends only {"message"} and uses the blocking approve."""
    app("gmail_send")

    async def scenario(client):
        first = await send(client)
        return first, await client.post(f"/api/approve/{CID}", json={"approved": True})

    first, approved = run(scenario)

    interrupt = next(e for e in events_of(first) if e["type"] == "interrupt")
    assert interrupt == {
        "type": "interrupt",
        "risk_level": "medium",
        "plan": ["do it"],
        "planned_tools": ["gmail_send"],
    }
    assert approved.json() == {"status": "success", "message": "Final answer."}


# ------------------------------------------------------------ stop, detach


@pytest.mark.parametrize("tool_name", ["web_search", "gmail_send"])
def test_stop_ends_the_run_and_the_chat_stays_usable(app, tool_name):
    app(tool_name)

    async def scenario(client):
        if tool_name == "gmail_send":  # stop after approval
            await send(client, keep_running=True)
            request = client.post(f"/api/approve/{CID}/stream", json={"approved": True})
        else:
            request = send(client, keep_running=True)
        streaming = asyncio.create_task(request)
        await tool_started.wait()

        during = await history(client)
        refused = await send(client, keep_running=True)
        stopped = await client.post(f"/api/chat/{CID}/stop")
        response = await streaming
        after = await history(client)

        tool_release.set()
        return during, refused, stopped, response, after, await send(client, keep_running=True)

    during, refused, stopped, response, after, following = run(scenario, released=False)

    assert during["running"] is True and during["interrupt"] is None
    assert during["messages"][-1]["steps"][0]["status"] == "running"
    assert refused.status_code == 409
    assert stopped.json() == {"stopped": True}
    assert events_of(response)[-1] == {"type": "stopped", "content": STOPPED_NOTE}
    assert after["running"] is False and after["interrupt"] is None
    assert after["messages"][-1]["steps"][0]["status"] == "stopped"
    assert after["messages"][-1]["content"].endswith(STOPPED_NOTE)
    assert types_of(following)[0] in ("tool", "interrupt")


def test_stop_without_a_run(app):
    app("web_search")
    response = run(lambda client: client.post(f"/api/chat/{CID}/stop"))
    assert response.json() == {"stopped": False}


@pytest.mark.parametrize("keep_running", [True, False])
def test_client_disconnect(app, keep_running):
    """The console's runs outlive the page; the handheld's are cancelled."""
    app("web_search")

    async def scenario(client):
        request = asyncio.create_task(send(client, keep_running=keep_running))
        await tool_started.wait()
        request.cancel()
        await asyncio.gather(request, return_exceptions=True)
        await asyncio.sleep(0.05)
        alive = api.is_running(CID)
        tool_release.set()
        while api.is_running(CID):
            await asyncio.sleep(0.01)
        return alive, await history(client)

    alive, past = run(scenario, released=False)

    assert alive is keep_running
    assert ("Final answer." in past["messages"][-1]["content"]) is keep_running


def test_stopping_a_shell_command_kills_it(tmp_path):
    marker = tmp_path / "finished"

    async def scenario():
        task = asyncio.create_task(run_shell(f"(sleep 1; touch {marker}) & wait"))
        await asyncio.sleep(0.2)
        task.cancel()
        with pytest.raises(asyncio.CancelledError):
            await task
        await asyncio.sleep(1.2)

    asyncio.run(scenario())
    assert not marker.exists()


def test_shell_output_includes_errors():
    assert asyncio.run(run_shell("echo out; echo err >&2; exit 3")) == "out\nerr\n"


# ------------------------------------------------------------ files


def test_file_download(app, monkeypatch, tmp_path):
    folder = tmp_path / "pdfs"
    folder.mkdir()
    (folder / "my report.pdf").write_bytes(b"%PDF")
    (tmp_path / "secret.pdf").write_bytes(b"secret")
    (folder / "link.pdf").symlink_to(tmp_path / "secret.pdf")
    (folder / "notes.txt").write_text("x")
    monkeypatch.setitem(files.FILE_KINDS, "pdf", (folder, ".pdf", "application/pdf"))

    async def scenario(client):
        good = await client.get("/api/files/pdf/my%20report.pdf")
        bad = [
            (await client.get(f"/api/files/{path}")).status_code
            for path in (
                "pdf/missing.pdf", "pdf/..%2Fsecret.pdf", "pdf/link.pdf",
                "pdf/notes.txt", "other/my%20report.pdf",
            )
        ]
        return good, bad

    good, bad = run(scenario)

    assert good.content == b"%PDF"
    assert "attachment" in good.headers["content-disposition"]
    assert bad == [404] * 5


# ------------------------------------------------------------ rename, delete


def test_rename(app):
    titles = app("web_search")

    async def scenario(client):
        url = f"/api/conversations/{CID}"
        return [
            await client.patch(url, json={"title": "  My   chat "}),
            await client.patch(url, json={"title": "   "}),
            await client.patch(url, json={"title": "x" * 121}),
            await client.patch(f"/api/conversations/{uuid.uuid4()}", json={"title": "a"}),
            await client.patch("/api/conversations/not-an-id", json={"title": "a"}),
        ]

    responses = run(scenario)

    assert [r.status_code for r in responses] == [200, 422, 422, 404, 422]
    assert titles[CID] == "My chat"


def test_delete_stops_the_run_and_removes_messages(app):
    titles = app("web_search")

    async def scenario(client):
        streaming = asyncio.create_task(send(client, keep_running=True))
        await tool_started.wait()
        deleted = await client.delete(f"/api/conversations/{CID}")
        await streaming
        return deleted, await history(client), await client.delete(f"/api/conversations/{CID}")

    deleted, past, again = run(scenario, released=False)

    assert deleted.json() == {"deleted": True}
    assert past["messages"] == [] and CID not in titles
    assert again.status_code == 404


def test_new_routes_require_the_password(app, monkeypatch):
    app("web_search")
    monkeypatch.setattr(api, "AGENT_PASSWORD", "pw")

    async def scenario(client):
        return [
            (await client.request(method, path, json=body)).status_code
            for method, path, body in (
                ("POST", f"/api/chat/{CID}/stop", None),
                ("POST", f"/api/approve/{CID}/stream", {"approved": True}),
                ("GET", "/api/files/pdf/a.pdf", None),
                ("PATCH", f"/api/conversations/{CID}", {"title": "a"}),
                ("DELETE", f"/api/conversations/{CID}", None),
            )
        ]

    assert run(scenario) == [401] * 5
