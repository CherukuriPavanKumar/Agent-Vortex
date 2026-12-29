"use client";

import { useEffect, useRef, useState } from "react";
import {
  MessageSquare,
  PanelLeftClose,
  Pencil,
  Plus,
  Search,
  Trash2,
} from "lucide-react";
import type { Conversation } from "@/lib/api";
import { VortexMark } from "./VortexMark";
import styles from "./Sidebar.module.css";

function RenameForm({
  title,
  onSave,
  onCancel,
}: {
  title: string;
  onSave: (title: string) => void;
  onCancel: () => void;
}) {
  const [value, setValue] = useState(title);
  const inputRef = useRef<HTMLInputElement>(null);
  const settled = useRef(false); // Enter and Escape also cause a blur

  useEffect(() => inputRef.current?.select(), []);

  const finish = (save: boolean) => {
    if (settled.current) return;
    settled.current = true;
    const next = value.trim();
    if (save && next && next !== title) onSave(next);
    else onCancel();
  };

  return (
    <form
      className={styles.renameForm}
      onSubmit={(e) => {
        e.preventDefault();
        finish(true);
      }}
    >
      <input
        ref={inputRef}
        autoFocus
        aria-label="Thread name"
        maxLength={120}
        value={value}
        onChange={(e) => setValue(e.target.value)}
        onBlur={() => finish(true)}
        onKeyDown={(e) => {
          if (e.key === "Escape") finish(false);
        }}
      />
    </form>
  );
}

export function Sidebar({
  desktopOpen,
  mobileOpen,
  conversations,
  activeId,
  onClose,
  onNew,
  onSelect,
  onRename,
  onDelete,
}: {
  desktopOpen: boolean;
  mobileOpen: boolean;
  conversations: Conversation[];
  activeId: string | null;
  onClose: () => void;
  onNew: () => void;
  onSelect: (id: string) => void;
  onRename: (id: string, title: string) => Promise<void>;
  onDelete: (id: string) => Promise<void>;
}) {
  const [query, setQuery] = useState("");
  const [renamingId, setRenamingId] = useState<string | null>(null);
  const [toDelete, setToDelete] = useState<Conversation | null>(null);
  const [deleting, setDeleting] = useState(false);
  const [error, setError] = useState("");
  const dialogRef = useRef<HTMLDialogElement>(null);

  const needle = query.trim().toLowerCase();
  const visible = needle
    ? conversations.filter((c) => c.title.toLowerCase().includes(needle))
    : conversations;

  const rename = async (id: string, title: string) => {
    setRenamingId(null);
    setError("");
    try {
      await onRename(id, title);
    } catch {
      setError("Couldn't rename the thread");
    }
  };

  const askDelete = (conversation: Conversation) => {
    setToDelete(conversation);
    setError("");
    dialogRef.current?.showModal();
  };

  const confirmDelete = async () => {
    if (!toDelete) return;
    setDeleting(true);
    try {
      await onDelete(toDelete.id);
    } catch {
      setError("Couldn't delete the thread");
    }
    setDeleting(false);
    dialogRef.current?.close();
  };

  return (
    <aside
      aria-label="Conversations"
      className={`${styles.sidebar} ${desktopOpen ? "" : styles.desktopClosed} ${
        mobileOpen ? "" : styles.mobileClosed
      }`}
    >
      <div className={styles.header}>
        <div className={styles.brand}>
          <VortexMark size={18} />
          <span>AgentVortex</span>
        </div>
        <button
          type="button"
          className={styles.iconButton}
          onClick={onClose}
          aria-label="Close sidebar"
        >
          <PanelLeftClose size={16} strokeWidth={1.5} aria-hidden="true" />
        </button>
      </div>

      <div className={styles.controls}>
        <button type="button" className={styles.newButton} onClick={onNew}>
          <Plus size={16} strokeWidth={1.5} aria-hidden="true" />
          <span>New thread</span>
        </button>
        <div className={styles.search}>
          <Search size={14} strokeWidth={1.75} aria-hidden="true" />
          <input
            type="search"
            placeholder="Search threads"
            aria-label="Search threads by name"
            value={query}
            onChange={(e) => setQuery(e.target.value)}
          />
        </div>
      </div>

      <div className={styles.sectionHeader}>
        <span>Threads</span>
        <span className={styles.count}>{visible.length}</span>
      </div>

      {error && (
        <p role="alert" className={styles.error}>
          {error}
        </p>
      )}

      <nav aria-label="Conversation history" className={styles.nav}>
        {visible.map((conversation) => {
          const isActive = conversation.id === activeId;
          if (conversation.id === renamingId) {
            return (
              <RenameForm
                key={conversation.id}
                title={conversation.title}
                onSave={(title) => rename(conversation.id, title)}
                onCancel={() => setRenamingId(null)}
              />
            );
          }
          return (
            <div
              key={conversation.id}
              className={`${styles.item} ${isActive ? styles.itemActive : ""}`}
            >
              <button
                type="button"
                className={styles.itemMain}
                onClick={() => onSelect(conversation.id)}
                aria-current={isActive ? "page" : undefined}
              >
                <span className={styles.itemIcon} aria-hidden="true">
                  {isActive ? (
                    <span className={styles.activeDot} />
                  ) : (
                    <MessageSquare size={16} strokeWidth={1.5} />
                  )}
                </span>
                <span className={styles.itemTitle}>{conversation.title}</span>
              </button>
              <span className={styles.itemActions}>
                <button
                  type="button"
                  onClick={() => setRenamingId(conversation.id)}
                  aria-label={`Rename ${conversation.title}`}
                  title="Rename"
                >
                  <Pencil size={14} strokeWidth={1.5} aria-hidden="true" />
                </button>
                <button
                  type="button"
                  onClick={() => askDelete(conversation)}
                  aria-label={`Delete ${conversation.title}`}
                  title="Delete"
                >
                  <Trash2 size={14} strokeWidth={1.5} aria-hidden="true" />
                </button>
              </span>
            </div>
          );
        })}

        {visible.length === 0 && (
          <p className={styles.empty}>
            {needle ? "No threads match" : "No threads recorded"}
          </p>
        )}
      </nav>

      <dialog
        ref={dialogRef}
        className={styles.dialog}
        aria-labelledby="delete-title"
        onClose={() => setToDelete(null)}
      >
        <h2 id="delete-title">Delete this thread?</h2>
        <p>
          “{toDelete?.title}” and its messages will be permanently deleted. Files it
          created and things AgentVortex remembers about you are kept.
        </p>
        <div className={styles.dialogActions}>
          <button
            type="button"
            className={styles.cancelButton}
            onClick={() => dialogRef.current?.close()}
          >
            Cancel
          </button>
          <button
            type="button"
            className={styles.deleteButton}
            onClick={confirmDelete}
            disabled={deleting}
          >
            {deleting ? "Deleting" : "Delete"}
          </button>
        </div>
      </dialog>
    </aside>
  );
}
