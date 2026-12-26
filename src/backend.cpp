#include "backend.h"

#include "fakebackend.h"
#include "rpcbackend.h"

std::unique_ptr<Backend> createBackend(QString *error, bool commandLine) {
    const QString scenario = qEnvironmentVariable("ECHO_APP_FAKE");
    if (scenario.isEmpty())
        return std::make_unique<RpcBackend>(RpcOptions::fromEnvironment(commandLine));
    if (!FakeBackend::scenarios().contains(scenario)) {
        *error = QString("ECHO_APP_FAKE must be one of: %1").arg(FakeBackend::scenarios().join(", "));
        return nullptr;
    }
    return std::make_unique<FakeBackend>(scenario);
}
