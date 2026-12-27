#include "settings.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QThread>

#include <algorithm>
#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "library.h"
#include "paths.h"
#include "smallfile.h"

namespace {

// How long a change waits for another process's to be written, on the GUI
// thread: a write takes milliseconds.
constexpr int lockWaitMs = 1000;

// How the window is laid out, which is its own and no reason to replace a file
// that cannot be read.
bool isLayout(const QString &key) {
    return key == QLatin1String(Settings::showSourcesKey) || key == QLatin1String(Settings::showArticlesKey)
           || key == QLatin1String(Settings::sortArticlesKey);
}

// What `values` holds for `key`, null for nothing.
QJsonValue held(const QJsonObject &values, const QString &key) {
    const QJsonValue value = values.value(key);
    return value.isUndefined() ? QJsonValue(QJsonValue::Null) : value;
}

// The choice of `key`, or of a feed's images, that tells others nothing.
QJsonValue privateChoice(const QString &key) {
    return key == QLatin1String(Settings::markAsReadKey) ? QJsonValue(QStringLiteral("never")) : QJsonValue(false);
}

// Whether `value` is one that `key`, or a feed's images, takes.
bool isChoice(const QString &key, const QJsonValue &value) {
    const QStringList names = Settings::choices(key);
    return names.isEmpty() ? value.isBool() : value.isString() && names.contains(value.toString());
}

// Whether `file` holds the private choice of `key`, or for when to mark as
// read a value of no use, which value() reads as it.
bool holdsPrivateChoice(const QJsonObject &file, const QString &key) {
    const QJsonValue value = file.value(key);
    return value == privateChoice(key)
           || (key == QLatin1String(Settings::markAsReadKey) && !value.isUndefined() && !isChoice(key, value));
}

// Drops from `unsaved` each choice that `file` holds another value for than
// `from`, what it held when the choice could not be saved. Where that is not
// known, as the file could not be read, only the private choice is taken for
// the newer one. An unsaved private choice gives way only to another choice:
// an entry that is gone may have been tidied away with its feed.
bool dropOutdated(QJsonObject *unsaved, QJsonObject *from, const QJsonObject &file) {
    bool dropped = false;
    const QStringList keys = unsaved->keys();
    for (const QString &key : keys) {
        if (isLayout(key))
            continue;
        const QJsonValue now = held(file, key);
        const bool differs = from->contains(key) ? now != from->value(key) : holdsPrivateChoice(file, key);
        if (differs && (isChoice(key, now) || unsaved->value(key) != privateChoice(key))) {
            unsaved->remove(key);
            from->remove(key);
            dropped = true;
        } else {
            from->insert(key, now);
        }
    }
    return dropped;
}

}

Settings::Settings(QObject *parent) : Settings(Paths::settingsFile(), parent) {}

Settings::Settings(const QString &path, QObject *parent) : QObject(parent), m_path(path) {
    QString error;
    if (!read(&m_values, &error)) {
        // It may have held never, so nothing is marked read, and published,
        // against that.
        m_values.insert(QLatin1String(markAsReadKey), privateChoice(QLatin1String(markAsReadKey)));
        setError(error, true);
    }
    if (m_path.isEmpty())
        return;
    m_reload.setSingleShot(true);
    m_reload.setInterval(50);
    connect(&m_reload, &QTimer::timeout, this, &Settings::reload);
    const auto changed = [this] { m_reload.start(); };
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, changed);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, changed);
    watch();
}

QJsonValue Settings::defaultValue(const QString &key) {
    if (key == QLatin1String(loadRemoteImagesKey))
        return false;
    if (key == QLatin1String(feedRemoteImagesKey))
        return QJsonObject();
    if (key == QLatin1String(showSourcesKey))
        return true;
    if (const QStringList names = choices(key); !names.isEmpty())
        return names.first();
    return QJsonValue(QJsonValue::Undefined);
}

QStringList Settings::choices(const QString &key) {
    if (key == QLatin1String(showArticlesKey))
        return {QStringLiteral("all"), QStringLiteral("unread"), QStringLiteral("read")};
    if (key == QLatin1String(sortArticlesKey))
        return {QStringLiteral("newest"), QStringLiteral("oldest")};
    if (key == QLatin1String(markAsReadKey))
        return {QStringLiteral("on-open"), QStringLiteral("after-10s"), QStringLiteral("never")};
    return {};
}

QJsonValue Settings::value(const QString &key) const {
    const QJsonValue fallback = defaultValue(key);
    const QJsonValue stored = m_values.value(key);
    const bool usable =
        stored.type() == fallback.type() && (!stored.isString() || choices(key).contains(stored.toString()));
    if (!usable && !stored.isUndefined() && key == QLatin1String(markAsReadKey))
        return privateChoice(key);
    return usable ? stored : fallback;
}

QJsonObject Settings::all() const {
    QJsonObject known;
    known.insert(QLatin1String(loadRemoteImagesKey), loadRemoteImages());
    known.insert(QLatin1String(feedRemoteImagesKey), feedRemoteImages());
    known.insert(QLatin1String(showSourcesKey), showSources());
    known.insert(QLatin1String(showArticlesKey), showArticles());
    known.insert(QLatin1String(sortArticlesKey), sortArticles());
    known.insert(QLatin1String(markAsReadKey), markAsRead());
    return known;
}

QJsonObject Settings::feedRemoteImages() const {
    // Built afresh rather than erased from, which is quadratic in a large
    // object.
    const QJsonObject stored = value(QLatin1String(feedRemoteImagesKey)).toObject();
    QJsonObject feeds;
    for (auto it = stored.constBegin(); it != stored.constEnd(); ++it) {
        if (it->isBool())
            feeds.insert(it.key(), *it);
    }
    return feeds;
}

bool Settings::loadRemoteImagesFor(const QString &feedUrl) const {
    const QJsonValue own = value(QLatin1String(feedRemoteImagesKey)).toObject().value(feedUrl);
    return own.isBool() ? own.toBool() : loadRemoteImages();
}

bool Settings::read(QJsonObject *values, QString *error, bool *missing) const {
    // Missing only where nothing has its name: a link to a file that is gone,
    // or a directory that may not be searched, cannot be read instead, as the
    // file may hold never.
    struct stat status;
    if (m_path.isEmpty()
        || (::lstat(QFile::encodeName(m_path).constData(), &status) != 0 && (errno == ENOENT || errno == ENOTDIR))) {
        *values = {};
        if (missing)
            *missing = true;
        return true;
    }
    const QByteArray data = readSmallFile(m_path);
    QJsonParseError parse;
    const QJsonDocument document = QJsonDocument::fromJson(data, &parse);
    if (data.isEmpty())
        *error = QStringLiteral("cannot read %1: empty, unreadable, or not a regular file of at most 64 KiB").arg(m_path);
    else if (parse.error != QJsonParseError::NoError)
        *error = QStringLiteral("cannot read %1: %2").arg(m_path, parse.errorString());
    else if (!document.isObject())
        *error = QStringLiteral("cannot read %1: not a JSON object").arg(m_path);
    else {
        *values = document.object();
        return true;
    }
    return false;
}

bool Settings::lock(QFile *file, QString *error) const {
    if (m_path.isEmpty()) {
        *error = QStringLiteral("no config directory: READSTR_HOME must be an absolute path, or unset it and set "
                                "XDG_CONFIG_HOME");
        return false;
    }
    // The directory holds the library's settings and, beside them, the
    // user's other private files, so only they may list it.
    const QFileInfo info(m_path);
    const QString directory = info.absolutePath();
    if (!QDir().mkpath(directory)
        || !QFile::setPermissions(directory,
                                  QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner)) {
        *error = QStringLiteral("cannot create %1").arg(directory);
        return false;
    }
    // An empty file that stays, rather than a QLockFile: the kernel lets go
    // of the lock however its holder ends, so there is never a stale one to
    // tell from a slow holder's, and the watched directory is left alone.
    // Not through a symlink, which could have it made elsewhere.
    const QString lockPath = directory + QStringLiteral("/.") + info.fileName() + QStringLiteral(".lock");
    const int fd = ::open(QFile::encodeName(lockPath).constData(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        *error = QStringLiteral("cannot lock %1: %2").arg(m_path, QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }
    struct stat status;
    if (::fstat(fd, &status) != 0 || !S_ISREG(status.st_mode) || status.st_uid != ::getuid()
        || !file->open(fd, QIODevice::ReadWrite, QFileDevice::AutoCloseHandle)) {
        ::close(fd);
        *error = QStringLiteral("cannot lock %1: %2 is not a regular file owned by this user").arg(m_path, lockPath);
        return false;
    }
    // Whatever the umask took away, so that the next change can open it.
    if (::fchmod(fd, 0600) != 0) {
        *error = QStringLiteral("cannot lock %1: %2").arg(m_path, QString::fromLocal8Bit(std::strerror(errno)));
        file->close();
        return false;
    }
    const QDeadlineTimer deadline(lockWaitMs);
    while (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        const int failure = errno;
        const bool busy = failure == EWOULDBLOCK || failure == EINTR;
        if (busy && !deadline.hasExpired()) {
            QThread::msleep(10);
            continue;
        }
        file->close();
        *error = QStringLiteral("cannot lock %1: %2")
                     .arg(m_path, busy ? QStringLiteral("another Readstr is still changing it")
                                       : QString::fromLocal8Bit(std::strerror(failure)));
        return false;
    }
    return true;
}

void Settings::watch() {
    const QString directory = QFileInfo(m_path).absolutePath();
    const QString above = QFileInfo(directory).absolutePath();
    // A write renames a new file over the old one, whose watch goes with
    // it, so the file is watched afresh each time.
    m_watcher.removePath(m_path);
    if (QFileInfo(m_path).isFile())
        m_watcher.addPath(m_path);
    // Until the directory is made, the one above it says when it is.
    const bool hasDirectory = QFileInfo(directory).isDir();
    if (hasDirectory && !m_watcher.directories().contains(directory))
        m_watcher.addPath(directory);
    if (hasDirectory && m_watcher.directories().contains(above))
        m_watcher.removePath(above);
    else if (!hasDirectory && QFileInfo(above).isDir() && !m_watcher.directories().contains(above))
        m_watcher.addPath(above);
}

void Settings::reload() {
    watch();
    QJsonObject values;
    QString error;
    bool missing = false;
    const bool readable = read(&values, &error, &missing);
    if (readable && !missing)
        dropOutdatedUnsaved(values);
    // As at the start, a file that cannot be read is the defaults, but for
    // when to mark as read, which stays as it was last known.
    if (const QString key = QLatin1String(markAsReadKey); !readable && m_values.contains(key))
        values.insert(key, m_values.value(key));
    apply(values);
    // A failed write's error stays until a write succeeds, and comes back
    // once a file that could not be read in the meantime reads again.
    if (!readable)
        setError(error, true);
    else
        setError(unsavedError());
}

bool Settings::dropOutdatedUnsaved(const QJsonObject &file) {
    bool dropped = dropOutdated(&m_unsaved, &m_unsavedFrom, file);
    const QJsonObject feeds = file.value(QLatin1String(feedRemoteImagesKey)).toObject();
    dropped = dropOutdated(&m_unsavedFeeds, &m_unsavedFeedsFrom, feeds) || dropped;
    // So that it is not the reason given for a layout held back later.
    if (m_unsaved.isEmpty() && m_unsavedFeeds.isEmpty())
        m_saveError.clear();
    return dropped;
}

QJsonObject Settings::withUnsaved(QJsonObject values) const {
    for (auto it = m_unsaved.constBegin(); it != m_unsaved.constEnd(); ++it)
        values.insert(it.key(), it.value());
    if (m_unsavedFeeds.isEmpty())
        return values;
    // Only the feeds this session changed, so that the file's choice for
    // every other feed, made elsewhere meanwhile, still holds here and is
    // not written back over.
    const QString key = QLatin1String(feedRemoteImagesKey);
    QJsonObject feeds = values.value(key).toObject();
    for (auto it = m_unsavedFeeds.constBegin(); it != m_unsavedFeeds.constEnd(); ++it) {
        if (it->isNull())
            feeds.remove(it.key());
        else
            feeds.insert(it.key(), *it);
    }
    values.insert(key, feeds);
    return values;
}

void Settings::apply(const QJsonObject &values) {
    const bool loadedRemoteImages = loadRemoteImages();
    const QJsonObject feedsBefore = feedRemoteImages();
    const bool shownSources = showSources();
    const QString shownArticles = showArticles(), sortedArticles = sortArticles(), markedAsRead = markAsRead();
    m_values = withUnsaved(values);
    if (loadRemoteImages() != loadedRemoteImages)
        emit loadRemoteImagesChanged();
    if (feedRemoteImages() != feedsBefore)
        emit feedRemoteImagesChanged();
    if (showSources() != shownSources)
        emit showSourcesChanged();
    if (showArticles() != shownArticles)
        emit showArticlesChanged();
    if (sortArticles() != sortedArticles)
        emit sortArticlesChanged();
    if (markAsRead() != markedAsRead)
        emit markAsReadChanged();
}

void Settings::setError(const QString &error, bool unreadable) {
    m_unreadable = unreadable && !error.isEmpty();
    if (error == m_error)
        return;
    m_error = error;
    emit errorChanged();
}

bool Settings::change(const QString &key, const QJsonValue &value, const QString &feedUrl, QJsonValue *previous,
                      bool keepNever, bool layoutOnly) {
    QFile lockFile;
    QJsonObject values = m_values;
    QJsonObject merged;
    QString error;
    bool readable = false;
    bool missing = false;
    bool dropped = false;
    bool feedChanged = false;
    // Read once to see whether there is anything to change, and if there is
    // again with the file locked, so that no other process's change lands
    // between that reading and the write, to be lost.
    for (;;) {
        // From the file as it is now, so what was changed elsewhere since it
        // was last read is neither lost nor written back over. A file that
        // cannot be read is replaced with what this session holds, or what
        // the first reading found, unless it is to be kept.
        missing = false;
        QString unread;
        readable = read(&values, &unread, &missing);
        if (!readable && layoutOnly) {
            lockFile.close();
            m_unsaved.insert(key, value);
            reload();
            return true;
        }
        if (readable && !missing && dropOutdatedUnsaved(values))
            dropped = true;
        // A value whose write failed is written again even when it is asked
        // for again unchanged, so a retry once the problem is mended saves it
        // and clears the error; only one the file already holds is skipped.
        const bool feedsUnsaved = key == QLatin1String(feedRemoteImagesKey) && !m_unsavedFeeds.isEmpty();
        const bool pending = m_unsaved.contains(key) || feedsUnsaved;
        // What this session could not save is the value it holds. A change of
        // layout leaves it unsaved, for another setting's change to write.
        merged = layoutOnly ? values : withUnsaved(values);
        // One feed's entry is set or removed in the feeds as they are now, the
        // others left as they are, even those this version cannot use.
        QJsonValue next = value;
        if (!feedUrl.isEmpty()) {
            QJsonObject feeds = merged.value(key).toObject();
            const QJsonValue own = feeds.value(feedUrl);
            if (previous)
                *previous = own;
            feedChanged = own != value && !(keepNever && own == QJsonValue(false));
            if (value.isUndefined())
                feeds.remove(feedUrl);
            else
                feeds.insert(feedUrl, value);
            next = feedChanged ? QJsonValue(feeds) : merged.value(key);
        }
        // Nor is when to mark as read, chosen while the file cannot be read:
        // `values` then has it as last known, not as the file does.
        const bool assumed = !readable && key == QLatin1String(markAsReadKey);
        if (values.value(key) == next && !pending && !assumed) {
            // Unlocked before anything hears of it and changes a setting.
            lockFile.close();
            apply(values);
            if (dropped)
                setError(unsavedError());
            return false;
        }
        merged.insert(key, next);
        if (lockFile.isOpen() || !lock(&lockFile, &error))
            break;
    }
    // Compact, so that a file of large unknown keys which reads now is not
    // pushed past the read limit by indentation; one that would still not
    // read again is left as it is.
    const QByteArray data = QJsonDocument(merged).toJson(QJsonDocument::Compact);
    if (error.isEmpty() && data.size() > maxSmallFileSize)
        error = QStringLiteral("cannot write %1: the settings would come to %2 bytes, more than the %3 that can be "
                               "read back")
                    .arg(m_path)
                    .arg(data.size())
                    .arg(maxSmallFileSize);
    else if (error.isEmpty())
        Library::writePrivately(m_path, data, &error);
    lockFile.close();
    // What the file held for a change that could not be saved, to tell a
    // newer choice made there; not known while it, or its directory, could
    // not be read.
    const bool known = readable && (!missing || QFileInfo(QFileInfo(m_path).absolutePath()).isDir());
    const auto keep = [known](QJsonObject *unsaved, QJsonObject *from, const QString &name, const QJsonValue &choice,
                              const QJsonObject &file) {
        unsaved->insert(name, choice);
        if (known)
            from->insert(name, held(file, name));
        else
            from->remove(name);
    };
    if (error.isEmpty() && layoutOnly) {
        m_unsaved.remove(key);
        error = unsavedError();
    } else if (error.isEmpty()) {
        m_unsaved = {};
        m_unsavedFrom = {};
        m_unsavedFeeds = {};
        m_unsavedFeedsFrom = {};
    } else if (feedUrl.isEmpty()) {
        keep(&m_unsaved, &m_unsavedFrom, key, value, values);
        // Every feed's choice replaced, so none of the earlier ones is
        // laid over it.
        if (key == QLatin1String(feedRemoteImagesKey)) {
            m_unsavedFeeds = {};
            m_unsavedFeedsFrom = {};
        }
    } else if (feedChanged) {
        // Kept as this one feed's change, a removal as null, rather than as
        // the whole object, which would hide what is changed elsewhere for
        // the other feeds.
        keep(&m_unsavedFeeds, &m_unsavedFeedsFrom, feedUrl,
             value.isUndefined() ? QJsonValue(QJsonValue::Null) : value, values.value(key).toObject());
    }
    m_saveError = error;
    apply(merged);
    // Saved, a file that could not be read before is replaced and so no
    // longer an error.
    setError(error);
    if (!m_path.isEmpty())
        watch();
    return true;
}

void Settings::setLoadRemoteImages(bool on) { change(QLatin1String(loadRemoteImagesKey), on); }

void Settings::setShowSources(bool on) {
    change(QLatin1String(showSourcesKey), on, QString(), nullptr, false, true);
}

void Settings::setShowArticles(const QString &show) {
    if (choices(QLatin1String(showArticlesKey)).contains(show))
        change(QLatin1String(showArticlesKey), show, QString(), nullptr, false, true);
}

void Settings::setSortArticles(const QString &sort) {
    if (choices(QLatin1String(sortArticlesKey)).contains(sort))
        change(QLatin1String(sortArticlesKey), sort, QString(), nullptr, false, true);
}

void Settings::setMarkAsRead(const QString &when) {
    if (choices(QLatin1String(markAsReadKey)).contains(when))
        change(QLatin1String(markAsReadKey), when);
}

void Settings::setFeedRemoteImages(const QString &feedUrl, bool load) { changeFeedRemoteImages(feedUrl, load); }

void Settings::clearFeedRemoteImages(const QString &feedUrl) {
    changeFeedRemoteImages(feedUrl, QJsonValue(QJsonValue::Undefined));
}

std::optional<bool> Settings::takeFeedRemoteImages(const QString &feedUrl) {
    const QJsonValue own = changeFeedRemoteImages(feedUrl, QJsonValue(QJsonValue::Undefined), true);
    return own.toBool() ? std::optional<bool>(true) : std::nullopt;
}

void Settings::restoreFeedRemoteImages(const QString &feedUrl, bool load) {
    changeFeedRemoteImages(feedUrl, load, true);
}

QJsonValue Settings::changeFeedRemoteImages(const QString &feedUrl, const QJsonValue &load, bool keepNever) {
    if (feedUrl.isEmpty())
        return QJsonValue(QJsonValue::Undefined);
    QJsonValue previous(QJsonValue::Undefined);
    change(QLatin1String(feedRemoteImagesKey), load, feedUrl, &previous, keepNever);
    return previous;
}

bool Settings::set(const QString &key, const QJsonValue &value, QString *error) {
    const QJsonValue fallback = defaultValue(key);
    if (fallback.isUndefined()) {
        *error = QStringLiteral("unknown setting %1").arg(key);
        return false;
    }
    const QStringList names = choices(key);
    if (!names.isEmpty() && !names.contains(value.toString())) {
        *error = QStringLiteral("%1 takes %2").arg(key, names.join(QStringLiteral(" or ")));
        return false;
    }
    // Each feed's choice too, so that a typo is refused rather than saved
    // to be ignored.
    const QJsonObject feeds = value.toObject();
    const bool allBools = std::all_of(feeds.begin(), feeds.end(), [](const QJsonValue &load) {
        return load.isBool();
    });
    if (value.type() != fallback.type() || !allBools) {
        *error = QStringLiteral("%1 takes %2").arg(key, fallback.isBool()
                                                            ? QStringLiteral("true or false")
                                                            : QStringLiteral("a JSON object of feed URLs to true or "
                                                                             "false, such as {} for none"));
        return false;
    }
    if (key == QLatin1String(loadRemoteImagesKey))
        setLoadRemoteImages(value.toBool());
    else
        change(key, value);
    *error = m_error;
    return m_error.isEmpty();
}
