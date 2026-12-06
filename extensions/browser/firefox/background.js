"use strict";

const HOST_NAME = "com.cpdm.host";
const DEFAULTS = {
  rpcUrl: "http://127.0.0.1:6800/jsonrpc",
  token: "",
  outputDir: "",
  defaultSegments: 0,
  defaultPriority: 0
};

function getConfig() {
  return new Promise((resolve) => chrome.storage.local.get(DEFAULTS, resolve));
}

function setConfig(values) {
  return new Promise((resolve) => chrome.storage.local.set(values, resolve));
}

function nativeCall(method, params) {
  return new Promise((resolve, reject) => {
    getConfig().then((config) => {
      const message = {
        method,
        params: params || {},
        rpcUrl: config.rpcUrl,
        token: config.token
      };
      chrome.runtime.sendNativeMessage(HOST_NAME, message, (response) => {
        if (chrome.runtime.lastError) {
          reject(new Error(chrome.runtime.lastError.message));
          return;
        }
        if (!response) {
          reject(new Error("CPDM native host returned no response"));
          return;
        }
        if (!response.ok) {
          const detail = response.error ? response.error.message : "unknown error";
          reject(new Error(detail));
          return;
        }
        resolve(response.result);
      });
    }).catch(reject);
  });
}

async function addDownload(url, extra) {
  if (!url) {
    throw new Error("missing URL");
  }
  const config = await getConfig();
  const options = Object.assign({}, extra || {});
  if (config.outputDir && !options.outputDir) {
    options.outputDir = config.outputDir;
  }
  if (Number(config.defaultSegments) > 0 && !options.maxSegments) {
    options.maxSegments = Number(config.defaultSegments);
  }
  if (Number(config.defaultPriority) !== 0 && !options.priority) {
    options.priority = Number(config.defaultPriority);
  }
  return nativeCall("cpdm.add", { url, options });
}

chrome.runtime.onInstalled.addListener(() => {
  chrome.contextMenus.create({
    id: "cpdm-download-link",
    title: "Download with CPDM",
    contexts: ["link"]
  });
});

chrome.contextMenus.onClicked.addListener((info) => {
  if (info.menuItemId === "cpdm-download-link" && info.linkUrl) {
    addDownload(info.linkUrl).catch((error) => console.error("CPDM:", error.message));
  }
});

chrome.runtime.onMessage.addListener((message, sender, sendResponse) => {
  (async () => {
    try {
      switch (message && message.type) {
        case "add":
          sendResponse({ ok: true, result: await addDownload(message.url, message.options) });
          break;
        case "stats":
          sendResponse({ ok: true, result: await nativeCall("cpdm.getGlobalStats", {}) });
          break;
        case "list":
          sendResponse({
            ok: true,
            result: await nativeCall("cpdm.list", { limit: message.limit || 20 })
          });
          break;
        case "pause":
        case "resume":
        case "cancel":
          sendResponse({
            ok: true,
            result: await nativeCall("cpdm." + message.type, { taskId: String(message.taskId) })
          });
          break;
        case "remove":
          sendResponse({
            ok: true,
            result: await nativeCall("cpdm.remove", {
              taskId: String(message.taskId),
              deleteFiles: Boolean(message.deleteFiles)
            })
          });
          break;
        case "config.get":
          sendResponse({ ok: true, result: await getConfig() });
          break;
        case "config.set":
          await setConfig(message.values || {});
          sendResponse({ ok: true, result: await getConfig() });
          break;
        case "ping":
          sendResponse({ ok: true, result: await nativeCall("cpdm.ping", {}) });
          break;
        default:
          sendResponse({ ok: false, error: "unknown message type" });
      }
    } catch (error) {
      sendResponse({ ok: false, error: error.message });
    }
  })();
  return true;
});
