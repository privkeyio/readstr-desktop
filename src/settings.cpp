#include "settings.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>

#include <algorithm>

#include "library.h"
#include "paths.h"
#include "smallfile.h"

Settings::Settings(QObject *parent) : Settings(Paths::settingsFile(), parent) {}

Settings::Settings(const QString &path, QObject *parent) : QObject(parent), m_path(path) {
    QString error;
    if (!read(&m_values, &error))
        setError(error, true);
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
    return QJsonValue(QJsonValue::Undefined);
}

QJsonValue Settings::value(const QString &key) const {
    const QJsonValue fallback = defaultValue(key);
    const QJsonValue stored = m_values.value(key);
    return stored.type() == fallback.type() ? stored : fallback;
}

QJsonObject Settings::all() const {
    QJsonObject known;
    known.insert(QLatin1String(loadRemoteImagesKey), loadRemoteImages());
    known.insert(QLatin1String(feedRemoteImagesKey), feedRemoteImages());
    known.insert(QLatin1String(showSourcesKey), showSources());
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

bool Settings::read(QJsonObject *values, QString *error) const {
    if (m_path.isEmpty() || !QFileInfo::exists(m_path)) {
        *values = {};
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
    // As at the start, a file that cannot be read is the defaults.
    const bool readable = read(&values, &error);
    apply(readable ? values : QJsonObject());
    // A failed write's error stays until a write succeeds, and comes back
    // once a file that could not be read in the meantime reads again.
    if (!readable)
        setError(error, true);
    else
        setError(m_unsaved.isEmpty() && m_unsavedFeeds.isEmpty() ? QString() : m_saveError);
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
    m_values = withUnsaved(values);
    if (loadRemoteImages() != loadedRemoteImages)
        emit loadRemoteImagesChanged();
    if (feedRemoteImages() != feedsBefore)
        emit feedRemoteImagesChanged();
    if (showSources() != shownSources)
        emit showSourcesChanged();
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
    // From the file as it is now, so what was changed elsewhere since it
    // was last read is neither lost nor written back over. A file that
    // cannot be read is replaced with what this session holds, unless it is
    // to be kept.
    QJsonObject values = m_values;
    QString error;
    if (!read(&values, &error) && layoutOnly) {
        m_unsaved.insert(key, value);
        reload();
        return true;
    }
    error.clear();
    // A value whose write failed is written again even when it is asked
    // for again unchanged, so a retry once the problem is mended saves it
    // and clears the error; only one the file already holds is skipped.
    const bool feedsUnsaved = key == QLatin1String(feedRemoteImagesKey) && !m_unsavedFeeds.isEmpty();
    const bool pending = m_unsaved.contains(key) || feedsUnsaved;
    // What this session could not save is the value it holds. A change of
    // layout leaves it unsaved, as it may be older than the file's.
    QJsonObject merged = layoutOnly ? values : withUnsaved(values);
    // One feed's entry is set or removed in the feeds as they are now, the
    // others left as they are, even those this version cannot use.
    bool feedChanged = false;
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
    if (values.value(key) == next && !pending) {
        apply(values);
        return false;
    }
    merged.insert(key, next);
    // Compact, so that a file of large unknown keys which reads now is not
    // pushed past the read limit by indentation; one that would still not
    // read again is left as it is.
    const QByteArray data = QJsonDocument(merged).toJson(QJsonDocument::Compact);
    const QString directory = QFileInfo(m_path).absolutePath();
    // The directory holds the library's settings and, beside them, the
    // user's other private files, so only they may list it.
    if (m_path.isEmpty())
        error = QStringLiteral("no config directory: READSTR_HOME must be an absolute path, or unset it and set "
                               "XDG_CONFIG_HOME");
    else if (data.size() > maxSmallFileSize)
        error = QStringLiteral("cannot write %1: the settings would come to %2 bytes, more than the %3 that can be "
                               "read back")
                    .arg(m_path)
                    .arg(data.size())
                    .arg(maxSmallFileSize);
    else if (!QDir().mkpath(directory)
             || !QFile::setPermissions(directory,
                                       QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner))
        error = QStringLiteral("cannot create %1").arg(directory);
    else
        Library::writePrivately(m_path, data, &error);
    if (error.isEmpty() && layoutOnly) {
        m_unsaved.remove(key);
        if (!m_unsaved.isEmpty() || !m_unsavedFeeds.isEmpty())
            error = m_saveError;
    } else if (error.isEmpty()) {
        m_unsaved = {};
        m_unsavedFeeds = {};
    } else if (feedUrl.isEmpty()) {
        m_unsaved.insert(key, value);
        // Every feed's choice replaced, so none of the earlier ones is
        // laid over it.
        if (key == QLatin1String(feedRemoteImagesKey))
            m_unsavedFeeds = {};
    } else if (feedChanged) {
        // Kept as this one feed's change, a removal as null, rather than as
        // the whole object, which would hide what is changed elsewhere for
        // the other feeds.
        m_unsavedFeeds.insert(feedUrl, value.isUndefined() ? QJsonValue(QJsonValue::Null) : value);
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
