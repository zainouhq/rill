// Runs only when the toolbar button or its shortcut opens the popup. That click grants activeTab, which
// lets the popup read the address of the tab it was opened on, once. Nothing runs in the background.
"use strict";

const api = globalThis.browser ?? globalThis.chrome;

function show({state, title, detail = ""}) {
    document.title = title;
    document.getElementById("status").className = state;
    document.getElementById("title").textContent = title;
    document.getElementById("detail").textContent = detail;
}

async function save() {
    let tab;
    try {
        [tab] = await api.tabs.query({active: true, currentWindow: true});
    } catch (error) {
        return show({state: "error", title: "Rill can't see this tab", detail: String(error.message ?? error)});
    }
    // Without the activeTab grant (browser pages such as settings) the address is not given at all.
    const url = tab?.url;
    if (!RillSave.isWebUrl(url)) return show(RillSave.notWeb);
    show({state: "busy", title: "Saving to Read Later…", detail: "You can close this: Rill finishes the save."});
    let reply;
    try {
        reply = await api.runtime.sendNativeMessage(RillSave.host, {version: 1, url});
    } catch (error) {
        return show(RillSave.describeError(error));
    }
    show(RillSave.describeReply(reply));
}

save();
