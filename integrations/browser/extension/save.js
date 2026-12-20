// What the popup says, from the tab's address and the host's reply (docs/browser.md). No browser APIs here.
"use strict";

const RillSave = (() => {
    const host = "org.rill.browser_host";
    const guide = "See “Save tabs from the browser” in Rill's docs/browser.md.";

    // Rill saves http and https pages only. The address is sent as the browser gives it.
    function isWebUrl(url) {
        if (typeof url !== "string") return false;
        try {
            const parsed = new URL(url);
            return (parsed.protocol === "http:" || parsed.protocol === "https:") && parsed.hostname !== "";
        } catch (e) {
            return false;
        }
    }

    const notWeb = {
        state: "error",
        title: "Rill can't save this page",
        detail: "Only web pages (http and https) can be saved to Read Later.",
    };

    function describeReply(reply) {
        if (reply && typeof reply === "object" && typeof reply.version === "number" && reply.version > 1)
            return {state: "error", title: "This extension is older than Rill", detail: "Load the extension again from Rill's folder. " + guide};
        if (!reply || typeof reply !== "object" || reply.version !== 1)
            return {state: "error", title: "Rill's browser host is out of date", detail: "Update Rill, then save again."};
        const detail = typeof reply.detail === "string" ? reply.detail : "";
        if (reply.ok === true) {
            if (reply.extracted === true)
                return {state: "saved", title: "Saved to Read Later", detail: detail || "Its text is in Rill, also offline."};
            return {state: "link", title: "Saved the link to Read Later", detail: detail || "Rill could not get the page's text."};
        }
        switch (reply.error) {
        case "not-web":
            return notWeb;
        case "no-rill":
            return {state: "error", title: "Rill wasn't found",
                    detail: (detail ? `Not at ${detail}. ` : "") + "If Rill or its AppImage moved or was updated, register the host again. " + guide};
        case "unsupported":
            return {state: "error", title: "This Rill is too old to save tabs", detail: "Update Rill. " + detail};
        case "timeout":
            return {state: "error", title: "Rill took too long", detail: "The save may still finish: check Read Later in Rill. " + detail};
        case "failed":
            return {state: "error", title: "Rill couldn't save this page", detail: detail || "Rill gave no reason."};
        default:
            return {state: "error", title: "Rill's browser host didn't understand", detail: detail || "Update Rill and this extension."};
        }
    }

    // sendNativeMessage failed: the host is missing, refuses this extension, or stopped without replying.
    function describeError(error) {
        const message = String(error && error.message ? error.message : error);
        if (/not found|no such native application/i.test(message))
            return {state: "error", title: "Rill's browser host isn't installed", detail: "Install Rill's package, or run Rill's install.sh. " + guide};
        if (/forbidden|not allowed|permission/i.test(message))
            return {state: "error", title: "Rill's browser host doesn't accept this extension", detail: "Run Rill's install.sh again. " + guide};
        return {state: "error", title: "Rill's browser host stopped",
                detail: `${message} If Rill or its AppImage moved or was updated, register the host again. ${guide}`};
    }

    return {host, isWebUrl, notWeb, describeReply, describeError};
})();
