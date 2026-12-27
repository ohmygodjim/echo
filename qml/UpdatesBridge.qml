pragma ComponentBehavior: Bound

import QtQuick
import EchoTorrent

// What the update views read, from the C++ `Updates` singleton (src/updater.h).
QtObject {
    id: bridge

    property var backend: Updates
    readonly property bool available: bridge.backend !== null

    // Updates.State, in its order; the views go by name.
    readonly property var stateNames: ["idle", "checking", "available", "building", "ready", "failed"]
    readonly property string state: bridge.backend ? (bridge.stateNames[bridge.backend["state"]] || "idle") : "idle"

    // With the name to show for each.
    readonly property var items: {
        const list = bridge.backend ? bridge.backend["items"] : []
        const named = []
        for (let i = 0; i < list.length; ++i) {
            const item = Object.assign({}, list[i])
            item.name = item.kind === "echo" ? "Echo"
                        : item.kind !== "system" ? qsTr("Echo's engine")
                        : item.latest === "folders" ? qsTr("Echo's folders") : qsTr("Echo's system files")
            named.push(item)
        }
        return named
    }

    // What the updater has to say about where it is: empty when nothing.
    readonly property string statusMessage: bridge.backend ? String(bridge.backend["progressText"]) : ""
    // False until a check has had an answer, so nothing claims to be current.
    readonly property bool checked: bridge.backend ? Boolean(bridge.backend["checked"]) : false
    readonly property bool autoCheck: bridge.backend ? Boolean(bridge.backend["enabled"]) : true
    readonly property bool packaged: bridge.backend ? Boolean(bridge.backend["packaged"]) : false

    function setAutoCheck(value) {
        if (bridge.backend)
            bridge.backend["enabled"] = Boolean(value)
    }

    function check() {
        if (bridge.backend)
            bridge.backend["check"]()
    }

    function install(kind) {
        if (bridge.backend)
            bridge.backend["install"](kind)
    }

    function skip(kind, version) {
        if (bridge.backend)
            bridge.backend["skip"](kind, version)
    }
}
