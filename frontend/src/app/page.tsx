"use client";

import { useState, useEffect, useRef, FormEvent } from "react";
import {
  AlertCircle,
  ArrowUp,
  Calendar,
  Check,
  FileText,
  Globe,
  Mail,
  MessageCircle,
  PanelLeftOpen,
  ShieldAlert,
  Square,
  Terminal,
  X,
} from "lucide-react";
import { AssistantMessage } from "@/components/AssistantMessage";
import { Sidebar } from "@/components/Sidebar";
import { VortexMark } from "@/components/VortexMark";
import {
  ApiError,
  clearToken,
  createConversation,
  deleteConversation,
  extractMemories,
  hasToken,
  listConversations,
  loadChat,
  login,
  renameConversation,
  stopChat,
  streamApproval,
  streamMessage,
  type Conversation,
  type Interrupt,
  type Message,
  type Step,
  type StreamEvent,
} from "@/lib/api";
import styles from "./page.module.css";

const POLL_MS = 2000;
const STOPPED_NOTE = "*Stopped before finishing.*";

// The conversation on screen. A new object per visit, so work started
// during an earlier visit can tell that it is no longer being looked at.
type View = { id: string | null };

// The assistant turn in progress.
type LiveTurn = { content: string; steps: Step[]; label: string };

type Phase = "idle" | "loading" | "running";

// ==========================================================
// Static Capabilities & Starters (True to AgentVortex tools)
// ==========================================================

const CAPABILITIES = [
  {
    name: "Browser",
    description: "Navigate live sites, read pages, and extract structured content",
    Icon: Globe,
  },
  {
    name: "WhatsApp",
    description: "Send messages, files, reactions, search contacts, and manage groups",
    Icon: MessageCircle,
  },
  {
    name: "Gmail",
    description: "Search inbox threads and compose email replies",
    Icon: Mail,
  },
  {
    name: "Calendar",
    description: "Check upcoming schedule and create calendar events",
    Icon: Calendar,
  },
  {
    name: "Terminal",
    description: "Inspect files and execute local shell operations",
    Icon: Terminal,
  },
  {
    name: "Documents",
    description: "Generate formatted PDF reports and Excel workbooks",
    Icon: FileText,
  },
] as const;

const STARTER_PROMPTS = [
  "What are my most recent WhatsApp chats",
  "List my Google Calendar events for the next 7 days",
  "Browse https://news.ycombinator.com and summarize the top 5 stories",
] as const;

function formatRiskLabel(level?: string): string {
  const normalized = (level || "low").toLowerCase();
  if (normalized === "high") return "High risk";
  if (normalized === "medium") return "Medium risk";
  return "Low risk";
}

// ==========================================================
// Component
// ==========================================================

export default function Home() {
  // Auth state
  const [authenticated, setAuthenticated] = useState(false);
  const [authChecking, setAuthChecking] = useState(true);
  const [password, setPassword] = useState("");
  const [authError, setAuthError] = useState("");

  // Sidebar state (desktop defaults open; mobile drawer defaults closed)
  const [conversations, setConversations] = useState<Conversation[]>([]);
  const [desktopSidebarOpen, setDesktopSidebarOpen] = useState(true);
  const [mobileDrawerOpen, setMobileDrawerOpen] = useState(false);

  // Chat state
  const [conversationId, setConversationId] = useState<string | null>(null);
  const [messages, setMessages] = useState<Message[]>([]);
  const [input, setInput] = useState("");
  const [phase, setPhase] = useState<Phase>("idle");
  const [stopping, setStopping] = useState(false);
  const [interrupt, setInterrupt] = useState<Interrupt | null>(null);
  const [live, setLive] = useState<LiveTurn | null>(null);

  const viewRef = useRef<View>({ id: null });
  const messagesEndRef = useRef<HTMLDivElement>(null);
  const textareaRef = useRef<HTMLTextAreaElement>(null);
  const formRef = useRef<HTMLFormElement>(null);

  // ----------------------------------------------------------
  // Auto-scroll
  // ----------------------------------------------------------
  useEffect(() => {
    messagesEndRef.current?.scrollIntoView({ behavior: "smooth" });
  }, [messages, live, interrupt]);

  // ----------------------------------------------------------
  // Check existing auth on mount
  // ----------------------------------------------------------
  useEffect(() => {
    const checkAuth = async () => {
      try {
        setConversations(await listConversations());
        setAuthenticated(true);
      } catch (err) {
        // Anything else means the backend is not reachable
        if (err instanceof ApiError && hasToken()) clearToken();
      }
      setAuthChecking(false);
    };
    checkAuth();
  }, []);

  const refreshConversations = async () => {
    try {
      setConversations(await listConversations());
    } catch (err) {
      console.error("Failed to fetch conversations", err);
    }
  };

  // ----------------------------------------------------------
  // Login
  // ----------------------------------------------------------
  const handleLogin = async (e: FormEvent) => {
    e.preventDefault();
    setAuthError("");
    try {
      if (await login(password)) {
        setAuthenticated(true);
        refreshConversations();
      } else {
        setAuthError("Incorrect password");
      }
    } catch {
      setAuthError("Cannot connect to backend");
    }
  };

  // ----------------------------------------------------------
  // Moving between conversations
  // ----------------------------------------------------------
  const openView = (id: string | null): View => {
    const view: View = { id };
    viewRef.current = view;
    setConversationId(id);
    setMessages([]);
    setInterrupt(null);
    setLive(null);
    setStopping(false);
    setPhase("idle");
    return view;
  };

  // Best effort: remember what was learned in the conversation being left.
  // A conversation still running is picked up the next time it is left.
  const rememberCurrent = () => {
    const { id } = viewRef.current;
    if (id && phase !== "running") extractMemories(id).catch(() => {});
  };

  const startNewConversation = async () => {
    try {
      const id = await createConversation();
      rememberCurrent();
      openView(id);
      refreshConversations();
    } catch (err) {
      console.error("Failed to create conversation", err);
      return;
    }
    if (window.innerWidth <= 768) setMobileDrawerOpen(false);
    textareaRef.current?.focus();
  };

  const selectConversation = async (id: string) => {
    if (window.innerWidth <= 768) setMobileDrawerOpen(false);
    if (id === viewRef.current.id) return;

    rememberCurrent();
    const view = openView(id);
    setPhase("loading");
    try {
      await syncChat(view);
    } catch (err) {
      console.error("Failed to load history", err);
      if (viewRef.current !== view) return;
      setPhase("idle");
      setLive(null);
      addReply("Error: Could not load this thread.");
    }
  };

  const handleRename = async (id: string, title: string) => {
    const saved = await renameConversation(id, title);
    setConversations((prev) =>
      prev.map((c) => (c.id === id ? { ...c, title: saved } : c))
    );
  };

  const handleDelete = async (id: string) => {
    await deleteConversation(id);
    setConversations((prev) => prev.filter((c) => c.id !== id));
    if (viewRef.current.id === id) openView(null);
  };

  // ----------------------------------------------------------
  // Showing the state of a conversation
  // ----------------------------------------------------------
  const addReply = (content: string, steps: Step[] = []) => {
    setMessages((prev) => [...prev, { role: "assistant", content, steps }]);
  };

  // Load the conversation from the server. If it is still running (started
  // before a reload, or in another tab), keep checking until it finishes.
  const syncChat = async (view: View) => {
    let wasRunning = false;
    while (view.id) {
      const chat = await loadChat(view.id);
      if (viewRef.current !== view) return;

      const last = chat.messages.at(-1);
      const current = chat.running && last?.role === "assistant" ? last : null;
      setMessages(current ? chat.messages.slice(0, -1) : chat.messages);
      setInterrupt(chat.interrupt);
      setLive(
        chat.running
          ? {
              content: current?.content ?? "",
              steps: current?.steps ?? [],
              label: "Working",
            }
          : null
      );
      setPhase(chat.running ? "running" : "idle");

      if (!chat.running) {
        setStopping(false);
        if (wasRunning) refreshConversations();
        return;
      }
      wasRunning = true;
      await new Promise((resolve) => setTimeout(resolve, POLL_MS));
      if (viewRef.current !== view) return;
    }
  };

  // Show a run as it streams in. Returns false if it could not be followed.
  const followRun = async (
    view: View,
    id: string,
    events: AsyncGenerator<StreamEvent>,
    label: string
  ): Promise<boolean> => {
    let content = "";
    let steps: Step[] = [];
    let finished = false;

    const show = () => setLive({ content, steps, label: steps.length ? "Working" : label });

    const finish = (note: string, unfinished: Step["status"] = "stopped") => {
      finished = true;
      setLive(null);
      setPhase("idle");
      setStopping(false);
      const text = [content, note].filter(Boolean).join("\n\n");
      if (text || steps.length) {
        addReply(
          text,
          steps.map((s) => (s.status === "running" ? { ...s, status: unfinished } : s))
        );
      }
    };

    setPhase("running");
    show();

    try {
      for await (const event of events) {
        if (event.type === "title") {
          setConversations((prev) =>
            prev.map((c) => (c.id === id ? { ...c, title: event.content } : c))
          );
          continue;
        }
        if (finished || viewRef.current !== view) continue;

        switch (event.type) {
          case "token":
            content += event.content;
            show();
            break;
          case "tool":
            steps = [
              ...steps,
              { id: event.id, name: event.name, detail: event.detail, status: "running" },
            ];
            show();
            break;
          case "tool_end":
            steps = steps.map((s) =>
              s.id === event.id
                ? { ...s, status: event.ok ? "done" : "error", file: event.file }
                : s
            );
            show();
            break;
          case "interrupt":
            finish("");
            setInterrupt({
              risk_level: event.risk_level,
              plan: event.plan,
              planned_tools: event.planned_tools,
            });
            break;
          case "done":
            finish(content ? "" : event.content);
            break;
          case "stopped":
            finish(STOPPED_NOTE);
            break;
          case "error":
            finish(`Error: ${event.content}`, "error");
            break;
        }
      }
      if (finished || viewRef.current !== view) return true;
    } catch (err) {
      if (finished || viewRef.current !== view) return true;
      if (err instanceof ApiError && err.status !== 409) {
        finish(`Error: ${err.message}`, "error");
        return false;
      }
    }

    // The connection dropped, or the chat changed elsewhere. The run itself
    // carries on, so catch up from the server.
    try {
      await syncChat(view);
      return true;
    } catch {
      if (viewRef.current === view) {
        finish("Connection error. Check that the backend service is running.", "error");
      }
      return false;
    }
  };

  // ----------------------------------------------------------
  // Send, approve, stop
  // ----------------------------------------------------------
  const sendMessage = async () => {
    const text = input.trim();
    if (!text || phase !== "idle" || interrupt !== null) return;

    const view = viewRef.current;
    setInput("");
    setMessages((prev) => [...prev, { role: "user", content: text }]);
    setPhase("running");

    if (
      textareaRef.current &&
      typeof CSS !== "undefined" &&
      !CSS.supports("field-sizing", "content")
    ) {
      textareaRef.current.style.height = "auto";
    }

    let id = view.id;
    if (!id) {
      try {
        id = await createConversation();
      } catch {
        if (viewRef.current === view) {
          setPhase("idle");
          addReply("Could not start conversation thread.");
        }
        return;
      }
      refreshConversations();
      if (viewRef.current === view) {
        view.id = id;
        setConversationId(id);
      }
    }

    await followRun(view, id, streamMessage(id, text), "Planning execution");
  };

  const handleComposerSubmit = (e: FormEvent) => {
    e.preventDefault();
    sendMessage();
  };

  const handleApprove = async (approved: boolean) => {
    const view = viewRef.current;
    if (!view.id || !interrupt) return;

    const request = interrupt;
    setInterrupt(null);
    const followed = await followRun(
      view,
      view.id,
      streamApproval(view.id, approved),
      approved ? "Starting the approved plan" : "Cancelling the plan"
    );
    // It may never have reached the server, so let the user answer again.
    if (!followed && viewRef.current === view) setInterrupt(request);
  };

  const handleStop = async () => {
    const view = viewRef.current;
    if (!view.id) return;
    setStopping(true);
    try {
      await stopChat(view.id);
      // The run's own stream (or syncChat) shows the result.
    } catch (err) {
      console.error("Failed to stop", err);
      if (viewRef.current === view) setStopping(false);
    }
  };

  // ----------------------------------------------------------
  // IME-safe Enter to submit & auto-resize fallback
  // ----------------------------------------------------------
  const handleKeyDown = (e: React.KeyboardEvent<HTMLTextAreaElement>) => {
    if (e.key === "Enter" && !e.shiftKey) {
      e.preventDefault();
      if (e.nativeEvent.isComposing || e.keyCode === 229) {
        return;
      }
      formRef.current?.requestSubmit();
    }
  };

  const handleInputChange = (e: React.ChangeEvent<HTMLTextAreaElement>) => {
    setInput(e.target.value);
    const el = e.target;
    if (typeof CSS !== "undefined" && !CSS.supports("field-sizing", "content")) {
      el.style.height = "auto";
      el.style.height = `${Math.min(el.scrollHeight, 240)}px`;
    }
  };

  const handleSelectStarter = (promptText: string) => {
    setInput(promptText);
    textareaRef.current?.focus();
  };

  // ==========================================================
  // Auth Screen
  // ==========================================================

  if (authChecking) {
    return (
      <main className={styles.authScreen}>
        <div className={styles.authCard}>
          <div className={styles.authHeader}>
            <div className={styles.authLogoRow}>
              <span className={styles.brandMark}>
                <VortexMark size={18} />
              </span>
              <h1 className={styles.authLogo}>AgentVortex</h1>
            </div>
            <p className={styles.authSubtext}>Connecting to operator service</p>
          </div>
        </div>
      </main>
    );
  }

  if (!authenticated) {
    return (
      <main className={styles.authScreen}>
        <div className={styles.authCard}>
          <div className={styles.authHeader}>
            <div className={styles.authLogoRow}>
              <span className={styles.brandMark}>
                <VortexMark size={18} />
              </span>
              <h1 className={styles.authLogo}>AgentVortex</h1>
            </div>
            <p className={styles.authSubtext}>Operator console</p>
          </div>

          <form className={styles.authForm} onSubmit={handleLogin}>
            <div className={styles.authField}>
              <label htmlFor="auth-password" className={styles.authLabel}>
                Password
              </label>
              <input
                id="auth-password"
                type="password"
                autoComplete="current-password"
                required
                placeholder="Enter password"
                value={password}
                onChange={(e) => setPassword(e.target.value)}
                className={styles.authInput}
                autoFocus
              />
            </div>
            <button type="submit" className={styles.authButton}>
              Unlock
            </button>
          </form>

          {authError && (
            <div role="alert" className={styles.authError}>
              <AlertCircle size={16} strokeWidth={1.5} aria-hidden="true" />
              <span>{authError}</span>
            </div>
          )}
        </div>
      </main>
    );
  }

  // ==========================================================
  // Main App
  // ==========================================================

  const activeTitle = conversationId
    ? conversations.find((c) => c.id === conversationId)?.title || "New thread"
    : "Operator console";

  const riskLevel = (interrupt?.risk_level || "low").toLowerCase();
  const riskClassKey =
    riskLevel === "high"
      ? "high"
      : riskLevel === "medium"
        ? "medium"
        : "low";

  return (
    <div className={styles.appLayout}>
      <a
        href="#chat-input"
        className={`visually-hidden ${styles.skipLink}`}
      >
        Skip to message input
      </a>

      {/* Mobile overlay */}
      {mobileDrawerOpen && (
        <div
          className={styles.mobileOverlay}
          aria-hidden="true"
          onClick={() => setMobileDrawerOpen(false)}
        />
      )}

      <Sidebar
        desktopOpen={desktopSidebarOpen}
        mobileOpen={mobileDrawerOpen}
        conversations={conversations}
        activeId={conversationId}
        onClose={() => {
          if (window.innerWidth <= 768) {
            setMobileDrawerOpen(false);
          } else {
            setDesktopSidebarOpen(false);
          }
        }}
        onNew={startNewConversation}
        onSelect={selectConversation}
        onRename={handleRename}
        onDelete={handleDelete}
      />

      {/* ===== MAIN WORKSPACE ===== */}
      <main id="main-content" className={styles.main}>
        {/* Top bar (56px height synced with sidebarHeader) */}
        <header className={styles.header}>
          <div className={styles.headerLeft}>
            {!desktopSidebarOpen && (
              <button
                type="button"
                className={`${styles.iconButton} ${styles.desktopMenuBtn}`}
                onClick={() => setDesktopSidebarOpen(true)}
                aria-label="Open sidebar"
                aria-expanded={desktopSidebarOpen}
              >
                <PanelLeftOpen size={16} strokeWidth={1.5} aria-hidden="true" />
              </button>
            )}
            {!mobileDrawerOpen && (
              <button
                type="button"
                className={`${styles.iconButton} ${styles.mobileMenuBtn}`}
                onClick={() => setMobileDrawerOpen(true)}
                aria-label="Open sidebar"
                aria-expanded={mobileDrawerOpen}
              >
                <PanelLeftOpen size={16} strokeWidth={1.5} aria-hidden="true" />
              </button>
            )}
            <h1 className={styles.headerTitle}>{activeTitle}</h1>
          </div>

          <div className={styles.statusIndicator}>
            <span
              className={`${styles.statusDot} ${
                interrupt
                  ? styles.statusDotPending
                  : phase === "running"
                    ? styles.statusDotBusy
                    : ""
              }`}
              aria-hidden="true"
            />
            <span>
              {interrupt
                ? "Clearance pending"
                : phase === "running"
                  ? "Executing"
                  : phase === "loading"
                    ? "Loading"
                    : "Ready"}
            </span>
          </div>
        </header>

        {/* Chat Stream */}
        <div className={styles.chatContainer}>
          <div className={styles.messagesList}>
            <div className={styles.messagesInner}>
              {!conversationId && messages.length === 0 && (
                <section
                  className={styles.workspaceOverview}
                  aria-label="Workspace overview"
                >
                  <div className={styles.overviewIntro}>
                    <div className={styles.overviewEyebrow}>
                      <span className={styles.brandMark}>
                        <VortexMark size={16} />
                      </span>
                      <span>Multi-tool LangGraph console</span>
                    </div>
                    <h2 className={styles.overviewTitle}>
                      Personal AI operator console
                    </h2>
                    <p className={styles.overviewSubtitle}>
                      Delegate tasks across web browsing, shell execution,
                      WhatsApp, Gmail, Calendar, and documents with explicit
                      approval before medium or high-risk actions run
                    </p>
                  </div>

                  <div className={styles.capabilitiesGrid}>
                    {CAPABILITIES.map(({ name, description, Icon }) => (
                      <div key={name} className={styles.capabilityCard}>
                        <div className={styles.capabilityHeader}>
                          <span className={styles.capabilityIcon}>
                            <Icon size={16} strokeWidth={1.5} aria-hidden="true" />
                          </span>
                          <span>{name}</span>
                        </div>
                        <p className={styles.capabilityDesc}>{description}</p>
                      </div>
                    ))}
                  </div>

                  <div className={styles.starterSection}>
                    <span className={styles.starterLabel}>
                      Starter instructions
                    </span>
                    <div className={styles.starterList}>
                      {STARTER_PROMPTS.map((promptText) => (
                        <button
                          type="button"
                          key={promptText}
                          className={styles.starterBtn}
                          onClick={() => handleSelectStarter(promptText)}
                        >
                          <span>{promptText}</span>
                        </button>
                      ))}
                    </div>
                  </div>
                </section>
              )}

              {conversationId && messages.length === 0 && phase === "idle" && !interrupt && (
                <div className={styles.emptyThreadState}>
                  <h2 className={styles.emptyThreadTitle}>Empty thread</h2>
                  <p className={styles.emptyThreadSubtitle}>
                    Enter an instruction below to plan and execute a task
                  </p>
                </div>
              )}

              {messages.map((msg, idx) =>
                msg.role === "user" ? (
                  <div
                    key={idx}
                    className={`${styles.messageWrapper} ${styles.wrapperUser}`}
                  >
                    <div className={styles.userBubble}>{msg.content}</div>
                  </div>
                ) : (
                  <AssistantMessage
                    key={idx}
                    content={msg.content}
                    steps={msg.steps}
                  />
                )
              )}

              {live && (
                <AssistantMessage
                  live
                  content={live.content}
                  steps={live.steps}
                  waitingLabel={live.label}
                />
              )}

              {/* Moment: HITL Approval Gate */}
              {interrupt && (
                <section
                  className={styles.interruptCard}
                  aria-label="Execution clearance required"
                >
                  <div className={styles.interruptHeader}>
                    <div className={styles.interruptHeaderTitleGroup}>
                      <span
                        className={`${styles.interruptIcon} ${styles[`interruptIcon_${riskClassKey}`]}`}
                      >
                        <ShieldAlert
                          size={18}
                          strokeWidth={1.5}
                          aria-hidden="true"
                        />
                      </span>
                      <h3>Approval required</h3>
                    </div>
                    <span
                      className={`${styles.riskBadge} ${styles[`risk_${riskClassKey}`]}`}
                    >
                      {formatRiskLabel(interrupt.risk_level)}
                    </span>
                  </div>

                  <div className={styles.interruptBody}>
                    <div className={styles.interruptSection}>
                      <h4 className={styles.interruptSectionLabel}>
                        Execution plan
                      </h4>
                      <ol className={styles.planList}>
                        {interrupt.plan.map((step, i) => (
                          <li key={i} className={styles.planItem}>
                            <span className={styles.planStepIndex}>
                              {String(i + 1).padStart(2, "0")}
                            </span>
                            <span>{step}</span>
                          </li>
                        ))}
                      </ol>
                    </div>

                    <div className={styles.interruptSection}>
                      <h4 className={styles.interruptSectionLabel}>
                        Tools requested
                      </h4>
                      <div className={styles.toolsList}>
                        {interrupt.planned_tools.map((tool, i) => (
                          <span key={i} className={styles.toolBadge}>
                            {tool}
                          </span>
                        ))}
                      </div>
                    </div>
                  </div>

                  <div className={styles.interruptActions}>
                    <button
                      type="button"
                      className={styles.btnDeny}
                      onClick={() => handleApprove(false)}
                    >
                      <X size={16} strokeWidth={1.5} aria-hidden="true" />
                      <span>Deny</span>
                    </button>
                    <button
                      type="button"
                      className={styles.btnApprove}
                      onClick={() => handleApprove(true)}
                    >
                      <Check size={16} strokeWidth={1.5} aria-hidden="true" />
                      <span>Approve and run</span>
                    </button>
                  </div>
                </section>
              )}

              <div ref={messagesEndRef} />
            </div>
          </div>

          {/* Composer */}
          <div className={styles.inputArea}>
            <form
              ref={formRef}
              onSubmit={handleComposerSubmit}
              className={styles.composerForm}
            >
              <div className={styles.inputWrapper}>
                <label htmlFor="chat-input" className="visually-hidden">
                  Message AgentVortex
                </label>
                <textarea
                  ref={textareaRef}
                  id="chat-input"
                  rows={1}
                  placeholder="Message AgentVortex"
                  value={input}
                  onChange={handleInputChange}
                  onKeyDown={handleKeyDown}
                  disabled={phase !== "idle" || interrupt !== null}
                  className={styles.composerTextarea}
                />
                {phase === "running" ? (
                  <button
                    type="button"
                    className={styles.sendButton}
                    onClick={handleStop}
                    disabled={stopping || !conversationId}
                    aria-label={stopping ? "Stopping" : "Stop"}
                    title="Stop"
                  >
                    <Square
                      size={12}
                      strokeWidth={1.5}
                      fill="currentColor"
                      aria-hidden="true"
                    />
                  </button>
                ) : (
                  <button
                    type="submit"
                    className={styles.sendButton}
                    aria-label="Send message"
                    disabled={!input.trim() || phase !== "idle" || interrupt !== null}
                  >
                    <ArrowUp size={16} strokeWidth={1.5} aria-hidden="true" />
                  </button>
                )}
              </div>
              <div className={styles.composerFooter}>
                <span>
                  Medium and high-risk tool calls pause for approval before
                  execution
                </span>
                <div className={styles.shortcutGroup} aria-hidden="true">
                  <span className={styles.shortcutHint}>
                    <kbd className={styles.keycap}>Shift</kbd>
                    <kbd className={styles.keycap}>Enter</kbd>
                    <span>New line</span>
                  </span>
                  <span className={styles.shortcutHint}>
                    <kbd className={styles.keycap}>Enter</kbd>
                    <span>Send</span>
                  </span>
                </div>
              </div>
            </form>
          </div>
        </div>
      </main>
    </div>
  );
}
