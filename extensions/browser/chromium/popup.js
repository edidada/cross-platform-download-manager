"use strict";

const status = document.getElementById("status");
const summary = document.getElementById("summary");
const tasks = document.getElementById("tasks");
const urlInput = document.getElementById("url");

function setStatus(text, isError) {
  status.textContent = text || "";
  status.className = "status" + (isError ? " error" : "");
}

function send(message) {
  return new Promise((resolve) => chrome.runtime.sendMessage(message, resolve));
}

function formatBytes(value) {
  if (!value) return "0 B";
  const units = ["B", "KiB", "MiB", "GiB", "TiB"];
  let size = Number(value);
  let unit = 0;
  while (size >= 1024 && unit < units.length - 1) {
    size /= 1024;
    unit += 1;
  }
  return size.toFixed(size < 10 ? 2 : 1) + " " + units[unit];
}

async function refresh() {
  const stats = await send({ type: "stats" });
  if (!stats || !stats.ok) {
    summary.textContent = stats && stats.error ? stats.error : "daemon unavailable";
    return;
  }
  summary.textContent =
    "Active: " + stats.result.activeTasks +
    "  Speed: " + formatBytes(stats.result.speedBps) + "/s";
  const list = await send({ type: "list", limit: 6 });
  tasks.textContent = "";
  if (!list || !list.ok) return;
  for (const task of list.result.items) {
    const row = document.createElement("tr");
    const name = document.createElement("td");
    const percent = Math.round((task.progress || 0) * 100);
    const label = task.finalPath ? String(task.finalPath).split(/[\\/]/).pop() : task.url;
    name.textContent = label;
    const progress = document.createElement("td");
    const bar = document.createElement("div");
    bar.className = "bar";
    const fill = document.createElement("span");
    fill.style.width = percent + "%";
    bar.appendChild(fill);
    progress.appendChild(bar);
    const state = document.createElement("td");
    state.textContent = task.state;
    row.appendChild(name);
    row.appendChild(progress);
    row.appendChild(state);
    tasks.appendChild(row);
  }
}

document.getElementById("add").addEventListener("click", async () => {
  setStatus("Sending...");
  const response = await send({ type: "add", url: urlInput.value.trim() });
  if (response && response.ok) {
    setStatus("Task " + response.result.taskId + " queued");
    urlInput.value = "";
    refresh();
  } else {
    setStatus(response && response.error ? response.error : "failed", true);
  }
});

document.getElementById("options").addEventListener("click", () => {
  chrome.runtime.openOptionsPage();
});

document.getElementById("refresh").addEventListener("click", refresh);

urlInput.addEventListener("keydown", (event) => {
  if (event.key === "Enter") {
    document.getElementById("add").click();
  }
});

refresh();
