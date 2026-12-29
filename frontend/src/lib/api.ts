// Everything the console asks of the backend.

const API = process.env.NEXT_PUBLIC_API_URL || "http://localhost:8000";

export type GeneratedFile = { kind: string; name: string };

export type Step = {
  id: string;
  name: string;
  detail: string;
  status: "running" | "done" | "error" | "stopped";
  file?: GeneratedFile;
};

export type Message = {
  role: "user" | "assistant";
  content: string;
  steps?: Step[];
};

export type Conversation = {
  id: string;
  title: string;
  created_at: string;
};

export type Interrupt = {
  risk_level: string;
  plan: string[];
  planned_tools: string[];
};

export type ChatState = {
  messages: Message[];
  interrupt: Interrupt | null;
  running: boolean;
};

export type StreamEvent =
  | { type: "token" | "done" | "stopped" | "error" | "title"; content: string }
  | { type: "tool"; id: string; name: string; detail: string }
  | { type: "tool_end"; id: string; ok: boolean; file?: GeneratedFile }
  | ({ type: "interrupt" } & Interrupt);

// ---------------------------------------------------------- Auth

const TOKEN_KEY = "agent_token";

export function hasToken(): boolean {
  return localStorage.getItem(TOKEN_KEY) !== null;
}

export function clearToken() {
  localStorage.removeItem(TOKEN_KEY);
}

export async function login(password: string): Promise<boolean> {
  const res = await fetch(`${API}/api/auth`, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ password }),
  });
  if (!res.ok) return false;
  const data = await res.json();
  if (data.token) localStorage.setItem(TOKEN_KEY, data.token);
  return true;
}

// ---------------------------------------------------------- Requests

export class ApiError extends Error {
  constructor(
    public status: number,
    message: string
  ) {
    super(message);
  }
}

async function request(
  path: string,
  options: { method?: string; body?: unknown } = {}
): Promise<Response> {
  const headers: Record<string, string> = {};
  const token = localStorage.getItem(TOKEN_KEY);
  if (token) headers.Authorization = `Bearer ${token}`;
  if (options.body !== undefined) headers["Content-Type"] = "application/json";

  const res = await fetch(`${API}${path}`, {
    method: options.method ?? "GET",
    headers,
    body: options.body === undefined ? undefined : JSON.stringify(options.body),
  });
  if (!res.ok) {
    const detail = await res
      .json()
      .then((data) => data.detail)
      .catch(() => null);
    throw new ApiError(
      res.status,
      typeof detail === "string" ? detail : `Request failed (${res.status})`
    );
  }
  return res;
}

export async function listConversations(): Promise<Conversation[]> {
  return (await request("/api/conversations")).json();
}

export async function createConversation(): Promise<string> {
  const res = await request("/api/conversations", { method: "POST" });
  return (await res.json()).id;
}

export async function renameConversation(id: string, title: string): Promise<string> {
  const res = await request(`/api/conversations/${id}`, {
    method: "PATCH",
    body: { title },
  });
  return (await res.json()).title;
}

export async function deleteConversation(id: string) {
  await request(`/api/conversations/${id}`, { method: "DELETE" });
}

export async function loadChat(id: string): Promise<ChatState> {
  return (await request(`/api/chat/${id}`)).json();
}

export async function stopChat(id: string): Promise<boolean> {
  const res = await request(`/api/chat/${id}/stop`, { method: "POST" });
  return (await res.json()).stopped;
}

export async function extractMemories(id: string) {
  await request(`/api/conversations/${id}/memories`, { method: "POST" });
}

export async function downloadFile(file: GeneratedFile) {
  // Fetched rather than linked, because the request needs the auth header.
  const res = await request(
    `/api/files/${file.kind}/${encodeURIComponent(file.name)}`
  );
  const url = URL.createObjectURL(await res.blob());
  const link = document.createElement("a");
  link.href = url;
  link.download = file.name;
  document.body.appendChild(link);
  link.click();
  link.remove();
  setTimeout(() => URL.revokeObjectURL(url), 10_000);
}

// ---------------------------------------------------------- Streaming

async function* streamEvents(
  path: string,
  body: unknown
): AsyncGenerator<StreamEvent> {
  const res = await request(path, { method: "POST", body });
  if (!res.body) throw new Error("Empty response");

  const reader = res.body.getReader();
  const decoder = new TextDecoder();
  let buffer = "";

  while (true) {
    const { done, value } = await reader.read();
    if (done) return;

    buffer += decoder.decode(value, { stream: true });
    const lines = buffer.split("\n");
    buffer = lines.pop() || "";

    for (const line of lines) {
      if (!line.startsWith("data: ")) continue;
      try {
        yield JSON.parse(line.slice(6));
      } catch {
        // Skip malformed JSON
      }
    }
  }
}

/** The run keeps going on the server even if this page goes away. */
export function streamMessage(id: string, message: string) {
  return streamEvents(`/api/chat/${id}/stream`, { message, keep_running: true });
}

export function streamApproval(id: string, approved: boolean) {
  return streamEvents(`/api/approve/${id}/stream`, { approved });
}
