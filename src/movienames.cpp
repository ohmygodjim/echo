#include "movienames.h"

#include <QDate>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

namespace MovieNames {

bool validFolderName(const QString &name) {
    if (name.trimmed().isEmpty() || name == "." || name == ".." || name.startsWith(' ')
        || name.endsWith(' ') || name.endsWith('.') || name.toUtf8().size() > 255)
        return false;
    static const QString forbidden = "\"*/:<>?\\|";
    // Nothing unseen: no control characters, and nothing that only changes how
    // the rest is shown, such as what turns the reading direction round. The
    // two joiners stay, which some languages need to spell ordinary words.
    for (const char32_t c : name.toUcs4()) {
        const QChar::Category kind = QChar::category(c);
        if (kind == QChar::Other_Control || kind == QChar::Separator_Line || kind == QChar::Separator_Paragraph
            || (kind == QChar::Other_Format && c != 0x200c && c != 0x200d))
            return false;
        if (c < 0x80 && forbidden.contains(QChar(char16_t(c))))
            return false;
    }
    return true;
}


namespace {

// A name written all in small letters was never given its capitals, so they are
// put in. One with any capital is as somebody wrote it, and stays.
bool uncased(const QString &text) {
    return std::none_of(text.cbegin(), text.cend(), [](QChar c) { return c.isUpper() || c.isTitleCase(); });
}

// English title case: every word, and each part of a hyphenated one, but the
// small words stay small unless first, last or after a dash.
QString titleCase(const QString &text) {
    static const QSet<QString> small{"a",  "an", "and", "as", "at", "but",  "by", "for", "from", "in",
                                     "nor", "of", "on",  "or", "so", "the", "to", "vs",  "via",  "with"};
    static const QSet<QString> numerals{"ii", "iii", "iv", "vi", "vii", "viii", "ix"};
    QStringList words = text.split(' ', Qt::SkipEmptyParts);
    for (qsizetype i = 0; i < words.size(); ++i) {
        const bool edge = i == 0 || i == words.size() - 1 || words[i - 1] == "-";
        if (!edge && small.contains(words[i]))
            continue;
        if (numerals.contains(words[i])) {
            words[i] = words[i].toUpper();
            continue;
        }
        bool start = true;
        for (QChar &c : words[i]) {
            if (start && c.isLetterOrNumber()) {
                c = c.toUpper();
                start = false;
            } else if (c == '-' || c == '.') {
                start = true;
            }
        }
    }
    return words.join(' ');
}

} // namespace

Parsed parse(const QString &releaseName, int thisYear) {
    QString name = releaseName;
    static const QRegularExpression extension("\\.(mkv|mp4|m4v|avi|mov|ts|m2ts)$",
                                              QRegularExpression::CaseInsensitiveOption);
    name.remove(extension);
    // A site's address or a group's tag in front.
    static const QRegularExpression site("^\\s*(?:www\\.\\S+?|\\S+\\.(?:com|org|net))\\s*[-_]+\\s*",
                                         QRegularExpression::CaseInsensitiveOption);
    name.remove(site);
    // "[REC] 2" is a title, "[Group] Some Film" is not.
    static const QRegularExpression group("^\\s*\\[[^\\]]*\\][\\s._-]*(?=\\p{L}\\p{L})",
                                          QRegularExpression::UseUnicodePropertiesOption);
    name.remove(group);

    static const QRegularExpression tag(
        "(?<=[\\s._\\-\\[({])(?:2160p|1080[pi]|720p|576p|480p|4k|uhd|blu-?ray|bdrip|brrip|web-?dl|web-?rip|hdtv"
        "|dvd-?rip|dvdscr|hdrip|hdcam|camrip|remux|x26[45]|h\\.?26[45]|hevc|xvid)(?![\\p{L}\\p{N}])",
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    const QRegularExpressionMatch firstTag = tag.match(name);
    const qsizetype tags = firstTag.hasMatch() ? firstTag.capturedStart() : name.size();

    Parsed result;
    qsizetype end = -1; // where the title stops
    // A year in brackets first: the last "(yyyy)".
    static const QRegularExpression bracketed("[\\s._]*[(\\[]((?:19|20)\\d\\d)[)\\]]");
    static const QRegularExpression plain("(?<=[\\s._\\-])((?:19|20)\\d\\d)(?=$|[\\s._\\-\\[\\](){}])");
    for (const QRegularExpression *pattern : {&bracketed, &plain}) {
        for (auto it = pattern->globalMatch(name); it.hasNext();) {
            const QRegularExpressionMatch match = it.next();
            const int year = match.captured(1).toInt();
            if (year > thisYear + 1 || match.capturedStart() <= 0 || (pattern == &plain && match.capturedStart() > tags))
                continue;
            result.year = year;
            end = match.capturedStart();
        }
        if (result.year)
            break;
    }
    static const QRegularExpression range("(?:19|20)\\d\\d\\s*[-–]\\s*(?:19|20)\\d\\d");
    result.range = range.match(name).hasMatch();

    QString head = name.left(result.year ? end : tags);
    const bool plainCase = uncased(head);
    // Hyphens stand for spaces only where they are all that parts the words,
    // and there are two or more: "night-of-the-living-dead". One alone may as
    // well belong to the title ("spider-man"), so it stays.
    static const QRegularExpression trailing("[\\s._\\-\\[({]+$");
    const QString words = QString(head).remove(trailing);
    static const QRegularExpression other("[\\s._]");
    if (plainCase && words.count('-') >= 2 && !words.contains(other))
        head = QString(words).replace('-', ' '); // without what parted it from the year
    if (!head.contains(' ')) {
        head.replace('.', ' ');
        // With "(yyyy)" the name is taken as tidied already: underscores stay.
        if (plainCase || !(result.year && bracketed.match(name).hasMatch()))
            head.replace('_', ' ');
    }
    head.replace(QRegularExpression(":\\s*"), " - ");
    head.replace(QRegularExpression("[\"*/<>?\\\\|\\x00-\\x1f\\x7f-\\x{9f}\\x{2028}\\x{2029}]"), " ");
    // Direction overrides and the like make a name read as another.
    head.remove(QRegularExpression("\\p{Cf}"));
    head = head.simplified();
    while (head.toUtf8().size() > 200)
        head.chop(1);
    static const QString loose = " -([{";
    while (!head.isEmpty() && (loose.contains(head.back()) || (head.back() == '.' && !head.contains(' '))))
        head.chop(1);
    while (head.startsWith(' ') || head.startsWith("- "))
        head.remove(0, 1);
    // Some titles end in a year. Where that is the only year, and not in
    // brackets, it is no release year.
    static const QStringList ending{"wonderwoman1984", "deathrace2000", "bladerunner2049", "cherry2000", "dracula2000",
                                    "draculaad1972", "fantasia2000", "summerof1984", "classof1984", "classof1999",
                                    "airport1975", "airport1977"};
    if (result.year && !bracketed.match(name).hasMatch()) {
        static const QRegularExpression between("[^\\p{L}\\p{N}]+", QRegularExpression::UseUnicodePropertiesOption);
        const QString whole = head + " " + QString::number(result.year);
        if (ending.contains(whole.toLower().remove(between))) {
            head = whole;
            result.year = 0;
        }
    }
    result.title = plainCase ? titleCase(head) : head;
    return result;
}

QString title(const QString &torrentName) {
    const Parsed parsed = parse(torrentName, QDate::currentDate().year());
    QString head = parsed.title;
    while (head.endsWith('.'))
        head.chop(1);
    if (head.isEmpty())
        head = "Film";
    return parsed.year ? head + " (" + QString::number(parsed.year) + ")" : head;
}

QString tags(int width, int height, const QString &colorTransfer, bool dolbyVision) {
    if (width <= 0)
        return {};
    // By width first: scope films (3840x1600) are still 2160p.
    QString resolution;
    if (width >= 3200 || height >= 1800)
        resolution = "2160p";
    else if (width >= 1700 || height >= 1000)
        resolution = "1080p";
    else if (width >= 1200 || height >= 700)
        resolution = "720p";
    else
        resolution = QString::number(height) + "p";
    QString result = "(" + resolution + ")";
    if (dolbyVision)
        result += " (DV)";
    else if (colorTransfer == "smpte2084" || colorTransfer == "arib-std-b67")
        result += " (HDR)";
    return result;
}

QString tagsFromProbe(const QByteArray &json) {
    const QJsonObject stream = QJsonDocument::fromJson(json).object().value("streams").toArray().at(0).toObject();
    bool dolbyVision = false;
    for (const QJsonValue &data : stream.value("side_data_list").toArray())
        if (data.toObject().value("side_data_type").toString().contains("DOVI", Qt::CaseInsensitive))
            dolbyVision = true;
    return tags(stream.value("width").toInt(), stream.value("height").toInt(),
                stream.value("color_transfer").toString(), dolbyVision);
}

Video inspect(const QString &file, const QString &sandbox) {
    // Opened here, so that what is probed is this file and never a link's.
    const int fd = ::open(QFile::encodeName(file).constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat info {};
    if (fd < 0 || ::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) {
        if (fd >= 0)
            ::close(fd);
        return {};
    }
    QProcess ffprobe;
    ffprobe.setChildProcessModifier([fd] {
        ::fcntl(fd, F_SETFD, 0); // bwrap takes it
        const rlimit memory{rlim_t(2) << 30, rlim_t(2) << 30}, cpu{20, 20}, none{0, 0};
        ::setrlimit(RLIMIT_AS, &memory);
        ::setrlimit(RLIMIT_CPU, &cpu);
        ::setrlimit(RLIMIT_CORE, &none);
        ::setrlimit(RLIMIT_FSIZE, &none);
    });
    // The containers films come in: none that names other files (concat, HLS,
    // playlists). "mpeg" is a DVD's VOB.
    ffprobe.start(sandbox, {"--unshare-all", "--die-with-parent", "--new-session", "--clearenv",
                            "--ro-bind", "/usr", "/usr", "--symlink", "usr/lib", "/lib", "--symlink", "usr/lib64",
                            "/lib64", "--dev", "/dev", "--ro-bind-fd", QString::number(fd), "/film", "--",
                            "/usr/bin/ffprobe", "-v", "error", "-protocol_whitelist", "file", "-format_whitelist",
                            "matroska,webm,mov,mp4,avi,mpegts,mpeg", "-select_streams", "v:0", "-show_entries",
                            "format=duration:stream=width,height,color_transfer:stream_side_data=side_data_type",
                            "-of", "json", "-i", "file:/film"});
    ::close(fd); // the child has its own
    if (!ffprobe.waitForFinished(30000)) {
        ffprobe.kill();
        ffprobe.waitForFinished(1000);
        return {};
    }
    if (ffprobe.exitStatus() != QProcess::NormalExit || ffprobe.exitCode() != 0)
        return {};
    const QByteArray json = ffprobe.readAllStandardOutput();
    const QString found = tagsFromProbe(json);
    const QString duration = QJsonDocument::fromJson(json).object().value("format").toObject().value("duration").toString();
    return {!found.isEmpty(), found, duration.toDouble()};
}

QString probe(const QString &file) {
    return inspect(file).tags;
}

bool isVideo(const QString &fileName) {
    static const QRegularExpression video("\\.(mkv|mp4|m4v|avi|mov|ts|m2ts)$",
                                          QRegularExpression::CaseInsensitiveOption);
    return video.match(fileName).hasMatch();
}

QString collision(const QStringList &names, const QString &name) {
    for (const QString &other : names)
        if (other.compare(name, Qt::CaseInsensitive) == 0)
            return other;
    return {};
}

} // namespace MovieNames
