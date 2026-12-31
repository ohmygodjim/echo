// An engine that starts while a drive is away (or another filesystem is in its
// place) mustn't download or check what was running there: the daemon would
// write into the empty mount folder. `echo-torrent engine-check`, which the unit
// runs before the daemon, pauses those torrents in the engine's resume files
// and lists them for the helper (keeper.h), which resumes them once the drive
// is back. It can write nothing but the engine's folder, so the list goes there.
#pragma once

#include <QString>
#include <QStringList>

#include "rpcoptions.h"

namespace Held {

// The list: {"<mount point>": ["<info hash>", ...]}. The engine can write it, so
// the helper takes from it only what the engine could start by itself anyway.
QString listFile(const QString &engineDir);

// Only while no daemon runs. False if a torrent couldn't be paused.
bool hold(const RpcOptions &options);

} // namespace Held
