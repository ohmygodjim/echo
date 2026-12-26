.pragma library

// Why a rename is only offered (names.h).
function text(reason) {
    switch (reason) {
    case "noyear": return qsTr("There is no release year in the name")
    case "collection": return qsTr("The name says it is a collection")
    case "disc": return qsTr("It is a disc folder")
    case "videos": return qsTr("This folder has other videos besides the film")
    case "episode": return qsTr("It could be an episode of a series")
    case "probe": return qsTr("The video couldn't be read")
    case "clash": return qsTr("A folder with this name is already there")
    case "failed": return qsTr("The rename didn't work")
    }
    return ""
}
