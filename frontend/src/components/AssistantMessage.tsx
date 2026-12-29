"use client";

import { memo, useState } from "react";
import ReactMarkdown from "react-markdown";
import remarkGfm from "remark-gfm";
import {
  AlertCircle,
  Check,
  ChevronRight,
  CircleSlash,
  Copy,
  Download,
  FileSpreadsheet,
  FileText,
  LoaderCircle,
} from "lucide-react";
import { ApiError, downloadFile, type GeneratedFile, type Step } from "@/lib/api";
import { VortexMark } from "./VortexMark";
import styles from "./AssistantMessage.module.css";

const TOOL_LABELS: Record<string, string> = {
  terminal_tool: "Run command",
  generate_pdf: "Create PDF",
  generate_excel: "Create spreadsheet",
  web_search: "Search the web",
  browser_navigate: "Open page",
  browser_read: "Read page",
  browser_interaction: "Interact with page",
  browser_tabs: "Manage browser tabs",
  gmail_read: "Read Gmail",
  gmail_send: "Send email",
  calendar_read: "Check calendar",
  calendar_write: "Add calendar event",
  whatsapp_send_message: "Send WhatsApp message",
  whatsapp_send_reply: "Reply on WhatsApp",
  whatsapp_send_reaction: "React on WhatsApp",
  whatsapp_send_file: "Send file on WhatsApp",
  whatsapp_list_chats: "List WhatsApp chats",
  whatsapp_read_messages: "Read WhatsApp messages",
  whatsapp_search_contacts: "Search WhatsApp contacts",
  whatsapp_get_status: "Check WhatsApp connection",
  whatsapp_mark_chat_read: "Mark WhatsApp chat as read",
  whatsapp_create_group: "Create WhatsApp group",
};

const STATUS_LABELS: Record<Step["status"], string> = {
  running: "running",
  done: "finished",
  error: "failed",
  stopped: "stopped",
};

function StepIcon({ status }: { status: Step["status"] }) {
  const props = { size: 14, strokeWidth: 1.75, "aria-hidden": true } as const;
  if (status === "running") return <LoaderCircle {...props} />;
  if (status === "error") return <AlertCircle {...props} />;
  if (status === "stopped") return <CircleSlash {...props} />;
  return <Check {...props} />;
}

function StepList({ steps }: { steps: Step[] }) {
  return (
    <ul className={styles.stepList}>
      {steps.map((step) => (
        <li key={step.id} className={styles.step}>
          <span className={`${styles.stepIcon} ${styles[`step_${step.status}`]}`}>
            <StepIcon status={step.status} />
          </span>
          <span className={styles.stepName}>
            {TOOL_LABELS[step.name] ?? step.name.replaceAll("_", " ")}
          </span>
          {step.detail && (
            <span className={styles.stepDetail} title={step.detail}>
              {step.detail}
            </span>
          )}
          <span className="visually-hidden">{STATUS_LABELS[step.status]}</span>
        </li>
      ))}
    </ul>
  );
}

function FileCard({ file }: { file: GeneratedFile }) {
  const [state, setState] = useState<"idle" | "busy" | "missing" | "failed">("idle");
  const Icon = file.kind === "excel" ? FileSpreadsheet : FileText;

  const download = async () => {
    setState("busy");
    try {
      await downloadFile(file);
      setState("idle");
    } catch (err) {
      const missing = err instanceof ApiError && err.status === 404;
      setState(missing ? "missing" : "failed");
    }
  };

  return (
    <div className={styles.fileCard}>
      <Icon size={18} strokeWidth={1.5} aria-hidden="true" />
      <div className={styles.fileInfo}>
        <span className={styles.fileName}>{file.name}</span>
        {(state === "missing" || state === "failed") && (
          <span role="alert" className={styles.fileError}>
            {state === "missing"
              ? "This file is no longer on the server"
              : "Download failed. Try again"}
          </span>
        )}
      </div>
      <button
        type="button"
        className={styles.fileButton}
        onClick={download}
        disabled={state === "busy" || state === "missing"}
        aria-label={`Download ${file.name}`}
      >
        <Download size={14} strokeWidth={1.75} aria-hidden="true" />
        <span>{state === "busy" ? "Downloading" : "Download"}</span>
      </button>
    </div>
  );
}

async function copyText(text: string) {
  if (navigator.clipboard) return navigator.clipboard.writeText(text);
  // navigator.clipboard only exists on https or localhost.
  const area = document.createElement("textarea");
  area.value = text;
  area.style.position = "fixed";
  area.style.opacity = "0";
  document.body.appendChild(area);
  area.select();
  const copied = document.execCommand("copy");
  area.remove();
  if (!copied) throw new Error("Copy failed");
}

function CopyButton({ text }: { text: string }) {
  const [state, setState] = useState<"idle" | "copied" | "failed">("idle");

  const copy = async () => {
    try {
      await copyText(text);
      setState("copied");
    } catch {
      setState("failed");
    }
    setTimeout(() => setState("idle"), 2000);
  };

  const Icon = state === "copied" ? Check : Copy;
  return (
    <button type="button" className={styles.copyButton} onClick={copy}>
      <Icon size={14} strokeWidth={1.75} aria-hidden="true" />
      <span aria-live="polite">
        {state === "copied" ? "Copied" : state === "failed" ? "Copy failed" : "Copy"}
      </span>
    </button>
  );
}

/** One assistant turn: the tools it used, its reply and any files it made. */
export const AssistantMessage = memo(function AssistantMessage({
  content,
  steps = [],
  live = false,
  waitingLabel = "Working",
}: {
  content: string;
  steps?: Step[];
  live?: boolean;
  waitingLabel?: string;
}) {
  const files = new Map(
    steps.flatMap(({ file }) => (file ? [[`${file.kind}/${file.name}`, file]] : []))
  );
  const problems = steps.filter((s) => s.status === "error").length;
  const waiting = live && !content && !steps.some((s) => s.status === "running");

  return (
    <div className={styles.message}>
      <div className={styles.meta}>
        <VortexMark size={16} />
        <span>AgentVortex</span>
      </div>

      <div className={styles.body}>
        {steps.length > 0 &&
          (live ? (
            <StepList steps={steps} />
          ) : (
            <details className={styles.steps}>
              <summary>
                <ChevronRight size={14} strokeWidth={1.75} aria-hidden="true" />
                <span>
                  {steps.length === 1 ? "1 step" : `${steps.length} steps`}
                  {problems > 0 && `, ${problems} failed`}
                </span>
              </summary>
              <StepList steps={steps} />
            </details>
          ))}

        {waiting && (
          <div className={styles.waiting} role="status">
            {waitingLabel}
          </div>
        )}

        {content && (
          <div className={styles.markdown}>
            <ReactMarkdown remarkPlugins={[remarkGfm]}>{content}</ReactMarkdown>
            {live && <span className={styles.caret} aria-hidden="true" />}
          </div>
        )}

        {[...files].map(([key, file]) => (
          <FileCard key={key} file={file} />
        ))}

        {!live && content && <CopyButton text={content} />}
      </div>
    </div>
  );
});
