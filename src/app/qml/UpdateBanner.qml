import QtQuick
import Rill

// Offers a restart into a new version, or says why Rill did not install it.
Banner {
    id: banner
    property var updates: App.updates            // null for a copy that something else updates
    property string offer: ""                    // what the action does: restart, install or download
    property string dismissedOffer: ""
    warning: updates !== null && updates.status === "failed"
    function refresh() {
        if (!updates || updates.status === "checking") return      // a check leaves the last answer in place
        const status = updates.status, name = "Rill " + updates.version
        offer = status === "ready" ? "restart" : status === "failed" ? "download"
              : status === "available" ? (updates.canInstall ? "install" : "download") : ""
        if (!offer || offer + updates.version === dismissedOffer) { hide(); return }
        if (updates.restarting) show("Rill restarts when the feeds are up to date", "")
        else if (offer === "restart") show(name + " is ready", "Restart to update")
        else if (status === "failed") show(name + " could not be installed", "Open downloads")
        else if (offer === "install") show(name + " is available", "Install")
        else show(name + " is available, but Rill can't replace itself here", "Open downloads")
    }
    onUpdatesChanged: refresh()
    Component.onCompleted: refresh()
    onDismissed: dismissedOffer = offer + updates.version
    onActionTriggered: {
        if (offer === "restart") updates.restart()
        else if (offer === "install") updates.install()
        else { updates.openDownloads(); hide(); dismissedOffer = offer + updates.version }
    }
    Connections { target: banner.updates; function onChanged() { banner.refresh() } }
}
