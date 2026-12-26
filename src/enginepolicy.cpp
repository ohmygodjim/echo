// See enginepolicy.h: this is the place the engine test results settle.
#include "enginepolicy.h"

#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QSet>
#include <QStringDecoder>
#include <QStringList>

#include <algorithm>

namespace {

// Stricter than both Qt's parser and the daemon's (rapidjson), so that what
// passes here is read the same way by both. Collects the top level's keys.
class Strict {
public:
    static bool object(const QByteArray &json, QStringList *keys) {
        QStringDecoder utf8(QStringConverter::Utf8, QStringConverter::Flag::Stateless);
        const QString decoded = utf8.decode(json);
        if (utf8.hasError() || json.contains('\0'))
            return false;
        Strict s{json, 0};
        s.space();
        if (s.peek() != '{' || !s.container(0, keys))
            return false;
        s.space();
        return s.at == json.size();
    }

    const QByteArray &in;
    qsizetype at;

private:
    char peek() const { return at < in.size() ? in[at] : '\0'; }
    bool take(char c) {
        if (peek() != c)
            return false;
        ++at;
        return true;
    }
    void space() {
        while (peek() == ' ' || peek() == '\t' || peek() == '\n' || peek() == '\r')
            ++at;
    }
    bool digits() {
        const qsizetype from = at;
        while (peek() >= '0' && peek() <= '9')
            ++at;
        return at > from;
    }
    int hex4() {
        bool ok = false;
        const QByteArray four = in.mid(at, 4);
        const int value = four.size() == 4 && !four.startsWith('+') && !four.startsWith('-') && four.trimmed() == four
            ? four.toInt(&ok, 16)
            : 0;
        at += 4;
        return ok ? value : -1;
    }
    bool string(QString *decoded) {
        const qsizetype from = at;
        if (!take('"'))
            return false;
        while (at < in.size()) {
            const uchar c = uchar(in[at++]);
            if (c == '"') {
                if (decoded)
                    *decoded = QJsonDocument::fromJson('[' + in.mid(from, at - from) + ']').array().at(0).toString();
                return true;
            }
            if (c < 0x20)
                return false;
            if (c != '\\')
                continue;
            const char escaped = peek();
            ++at;
            if (escaped == 'u') {
                const int unit = hex4();
                if (unit <= 0 || (unit >= 0xdc00 && unit <= 0xdfff))
                    return false;
                if (unit >= 0xd800 && unit <= 0xdbff) {
                    if (!take('\\') || !take('u'))
                        return false;
                    const int low = hex4();
                    if (low < 0xdc00 || low > 0xdfff)
                        return false;
                }
            } else if (!QByteArray("\"\\/bfnrt").contains(escaped)) {
                return false;
            }
        }
        return false;
    }
    bool number() {
        const qsizetype from = at;
        take('-');
        if (!take('0') && !digits())
            return false;
        if (take('.') && !digits())
            return false;
        if (take('e') || take('E')) {
            if (!take('+'))
                take('-');
            const qsizetype exponent = at;
            if (!digits() || at - exponent > 2)
                return false;
        }
        return at - from <= 32;
    }
    bool value(int depth) {
        space();
        if (peek() == '{' || peek() == '[')
            return container(depth, nullptr);
        if (peek() == '"')
            return string(nullptr);
        for (const char *word : {"true", "false", "null"})
            if (in.mid(at, qstrlen(word)) == word) {
                at += qstrlen(word);
                return true;
            }
        return number();
    }
    bool container(int depth, QStringList *keys) {
        if (depth > 16)
            return false;
        const bool map = in[at++] == '{';
        const char close = map ? '}' : ']';
        space();
        if (take(close))
            return true;
        for (;;) {
            if (map) {
                space();
                QString key;
                if (!string(keys ? &key : nullptr))
                    return false;
                if (keys)
                    *keys << key;
                space();
                if (!take(':'))
                    return false;
            }
            if (!value(depth + 1))
                return false;
            space();
            if (take(close))
                return true;
            if (!take(','))
                return false;
        }
    }
};

// The same setting however it is spelled.
QString plain(const QString &key) {
    return key.toLower().remove('-').remove('_');
}

struct Rule {
    const char *key; // as written here, with "-"
    bool required;   // the daemon's own default is not good enough
    std::function<bool(const QJsonValue &)> safe;
};

QList<Rule> rules(const QString &bindV4, const QString &bindV6) {
    const auto is = [](const QJsonValue &wanted) {
        return [wanted](const QJsonValue &value) { return value == wanted; };
    };
    return {
        {"rpc-enabled", false, is(true)},
        // A Unix socket, and one the daemon will take: a path too long for the
        // kernel makes it listen on 0.0.0.0 instead.
        {"rpc-bind-address", true,
         [](const QJsonValue &value) {
             const QString address = value.toString();
             return address.startsWith("unix:/") && QFile::encodeName(address.mid(5)).size() <= 107;
         }},
        {"rpc-socket-mode", true, is("0600")},
        {"rpc-authentication-required", false, is(false)},
        {"rpc-url", false, is("/transmission/")},
        {"bind-address-ipv4", true, is(bindV4)},
        {"bind-address-ipv6", true, is(bindV6)},
        {"lpd-enabled", true, is(false)},
        {"port-forwarding-enabled", true, is(false)},
        // Would tell trackers an address of someone's choosing, send traffic by
        // way of another program, run one, or add torrents past Echo's checks.
        {"announce-ip-enabled", false, is(false)},
        {"proxy-url", false, [](const QJsonValue &value) { return value.isNull() || value == QJsonValue(""); }},
        {"script-torrent-added-enabled", false, is(false)},
        {"script-torrent-done-enabled", false, is(false)},
        {"script-torrent-done-seeding-enabled", false, is(false)},
        {"watch-dir-enabled", false, is(false)},
    };
}

QString underscored(const char *key) {
    return QString(key).replace('-', '_');
}

} // namespace

namespace EnginePolicy {

QJsonObject initialSettings(const QString &socketPath, const QString &downloadDir, const QString &bindV4,
                            const QString &bindV6, int peerPort) {
    return {
        {"rpc-enabled", true},
        {"rpc-bind-address", "unix:" + socketPath},
        {"rpc-socket-mode", "0600"},
        {"rpc-authentication-required", false},
        {"bind-address-ipv4", bindV4},
        {"bind-address-ipv6", bindV6},
        {"peer-port", peerPort},
        {"peer-port-random-on-start", false},
        {"lpd-enabled", false},
        {"port-forwarding-enabled", false},
        {"download-dir", downloadDir},
        {"incomplete-dir-enabled", false},
        {"preallocation", kPreallocation},
        {"rename-partial-files", true},
        {"trash-original-torrent-files", false},
        {"watch-dir-enabled", false},
    };
}

QString unsafeSetting(const QByteArray &json, const QString &bindV4, const QString &bindV6) {
    QStringList keys;
    if (json.size() > (1 << 20) || !Strict::object(json, &keys))
        return "settings.json";
    QHash<QString, QString> spelled; // by the plain name
    for (const QString &key : std::as_const(keys)) {
        if (spelled.contains(plain(key)))
            return key;
        spelled.insert(plain(key), key);
    }
    const QJsonObject settings = QJsonDocument::fromJson(json).object();
    if (settings.size() != keys.size())
        return "settings.json";
    for (const Rule &rule : rules(bindV4, bindV6)) {
        const QString found = spelled.value(plain(rule.key));
        if (found.isNull()) {
            if (rule.required)
                return rule.key;
        } else if ((found != rule.key && found != underscored(rule.key)) || !rule.safe(settings.value(found))) {
            return rule.key;
        }
    }
    return {};
}

QByteArray repairedSettings(const QByteArray &json, const QString &socketPath, const QString &downloadDir,
                            const QString &bindV4, const QString &bindV6, int peerPort) {
    const QJsonObject first = initialSettings(socketPath, downloadDir, bindV4, bindV6, peerPort);
    QStringList keys;
    if (json.size() > (1 << 20) || !Strict::object(json, &keys))
        return QJsonDocument(first).toJson();
    const QJsonObject had = QJsonDocument::fromJson(json).object();
    QSet<QString> safety, taken;
    for (const Rule &rule : rules(bindV4, bindV6))
        safety << plain(rule.key);
    // Of two spellings the daemon takes the one with "_".
    keys = had.keys();
    std::stable_partition(keys.begin(), keys.end(), [](const QString &key) { return key.contains('_'); });
    QJsonObject settings;
    for (const QString &key : std::as_const(keys)) {
        if (safety.contains(plain(key)) || taken.contains(plain(key)))
            continue;
        taken << plain(key);
        settings.insert(key, had.value(key));
    }
    for (auto it = first.begin(); it != first.end(); ++it)
        if (!taken.contains(plain(it.key())))
            settings.insert(it.key(), it.value());
    return QJsonDocument(settings).toJson();
}

} // namespace EnginePolicy
