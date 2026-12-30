import QtQuick
import Rill

// Offers a restart into a new version, or says why Rill did not install it. After an update, offers its changes.
Banner {
    id: banner
    property var updates: App.updates            // null for a copy that something else updates
    property var whatsNew: App.whatsNew
    property string offer: ""                    // what the action does: restart, install, download or changes
    property string offered: ""                  // its version. During a check, updates.version may be a newer one.
    property string dismissedOffer: ""
    property var notes: []                       // the changes in the offered version
    signal changesRequested(var changes)
    warning: offer === "download" && updates !== null && updates.status === "failed"
    function refresh() {
        const status = updates ? updates.status : ""
        if (status === "checking") return                          // a check leaves the last answer in place
        offer = status === "ready" ? "restart" : status === "failed" ? "download"
              : status === "available" ? (updates.canInstall ? "install" : "download") : ""
        offered = updates ? updates.version : ""
        if (!offer || offer + offered === dismissedOffer) {
            offer = whatsNew.sinceUpdate.length ? "changes" : ""
            if (offer) show("Rill was updated to " + whatsNew.version, "What's new")
            else hide()
            return
        }
        const name = "Rill " + offered
        notes = [...updates.notes]                                 // a list from C++ would follow the property
        const more = notes.length ? "What's new" : ""
        if (updates.restarting) show("Rill restarts when the feeds are up to date", "")
        else if (offer === "restart") show(name + " is ready", "Restart to update", more)
        else if (status === "failed") show(name + " could not be installed", "Open downloads", more)
        else if (offer === "install") show(name + " is available", "Install", more)
        else show(name + " is available, but Rill can't replace itself here", "Open downloads", more)
    }
    function dismiss() {
        if (offer === "changes") whatsNew.seen()
        else dismissedOffer = offer + offered
        refresh()
    }
    onUpdatesChanged: refresh()
    Component.onCompleted: refresh()
    onDismissed: dismiss()
    onMoreTriggered: changesRequested(notes)
    onActionTriggered: {
        if (offer === "restart") updates.restart()
        else if (offer === "install") updates.install()
        else if (offer === "changes") { const changes = [...whatsNew.sinceUpdate]; hide(); dismiss(); changesRequested(changes) }
        else { updates.openDownloads(); hide(); dismiss() }
    }
    Connections { target: banner.updates; function onChanged() { banner.refresh() } }
}
