#include "backend.h"

#include "fakebackend.h"
#include "rootside.h"
#include "rpcbackend.h"

QString Backend::validateInterface(const QString &interface) const {
    // By the name alone; the real backend also looks at what holds it.
    return RootSide::interfaceProblem(interface, QString());
}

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
