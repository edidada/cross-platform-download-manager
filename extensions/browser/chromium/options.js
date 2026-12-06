"use strict";

const fields = ["rpcUrl", "token", "outputDir", "defaultSegments", "defaultPriority"];
const status = document.getElementById("status");

function send(message) {
  return new Promise((resolve) => chrome.runtime.sendMessage(message, resolve));
}

function show(text, isError) {
  status.textContent = text;
  status.className = isError ? "error" : "";
}

async function load() {
  const response = await send({ type: "config.get" });
  if (!response || !response.ok) {
    show("Cannot read extension settings", true);
    return;
  }
  for (const name of fields) {
    const element = document.getElementById(name);
    if (element) {
      element.value = response.result[name] || "";
    }
  }
}

document.getElementById("save").addEventListener("click", async () => {
  const values = {};
  for (const name of fields) {
    const element = document.getElementById(name);
    if (!element) continue;
    values[name] = name === "defaultSegments" || name === "defaultPriority"
      ? Number(element.value || 0)
      : element.value.trim();
  }
  const response = await send({ type: "config.set", values });
  show(response && response.ok ? "Saved" : "Failed to save", !(response && response.ok));
});

document.getElementById("test").addEventListener("click", async () => {
  show("Contacting CPDM...");
  const response = await send({ type: "stats" });
  if (response && response.ok) {
    show("Connected: " + response.result.tasks + " task(s)");
  } else {
    show(response && response.error ? response.error : "connection failed", true);
  }
});

load();
