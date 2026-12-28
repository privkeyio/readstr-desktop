#pragma once

#include <QFile>
#include <QFileSystemWatcher>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QString>
#include <QTimer>

#include <optional>

// The user's preferences, one JSON object in Paths::settingsFile()
// (settings.json), shown to QML as properties. A missing file is the
// defaults. So is one that cannot be read or is not a JSON object, with the
// reason in error(), such as one in a directory that may not be searched or a
// link to a file that is gone; it is left as it is until a setting changes. A
// value of the wrong type reads as its default. Not so for markAsRead, as
// marking an article read may publish it: a value it does not take reads as
// never, and so does a file that cannot be read at the start, while one that
// no longer can leaves it as it was last known. Keys this version does not
// know are kept, so an older Readstr never drops a newer one's.
//
// Every change is written at once: beside the file and renamed over it, so a
// crash never leaves half of it, mode 0600 in a 0700 directory. The file is
// read again first and only the changed key is set in it, so a change made
// meanwhile elsewhere (`readstr settings set`, another window) is kept. A
// failed write keeps the change for this session and says why in error(). The
// reading and the write hold a lock on an empty file beside it, so that two
// changes at once are both kept; one that cannot have the lock is a failed
// write.
//
// A choice about remote images or marking as read whose write failed is
// written with the next change to a setting other than the window's layout
// (the sources pane, and what the article list shows and how it is sorted),
// unless the file has another value for it by then: that is a newer choice,
// made elsewhere, and the unsaved one is dropped. Never, for either, is
// dropped only for another choice, not for an entry removed. If the file
// could not be read when the write failed, there is no earlier value to
// compare with, so never in it, or what reads as never, wins, even if it is
// older. The same value saved again elsewhere leaves the file as it was and
// cannot be told apart, so the older unsaved choice can still be written over
// it; restarting Readstr after a save error avoids that.
//
// The file, and the directory it is renamed into, are watched, so a change
// made elsewhere is read as it lands and each setting it changes is
// signalled: turning remote images off from the CLI takes effect in a
// running window.
//
// A new setting is a property whose getter reads value() and whose setter
// calls change(), which writes the file and says whether it changed.
class Settings : public QObject {
    Q_OBJECT
    // Off by default: no article image is fetched unless the user asks.
    Q_PROPERTY(bool loadRemoteImages READ loadRemoteImages WRITE setLoadRemoteImages NOTIFY loadRemoteImagesChanged)
    // Each feed's own choice, by its URL: true to always load its articles'
    // images, false to never; a feed not in it follows loadRemoteImages.
    // An entry that is not true or false is left out, and kept in the file.
    Q_PROPERTY(QJsonObject feedRemoteImages READ feedRemoteImages NOTIFY feedRemoteImagesChanged)
    // Whether the window shows its sources pane; on by default.
    Q_PROPERTY(bool showSources READ showSources WRITE setShowSources NOTIFY showSourcesChanged)
    // Which articles the lists show ("all", "unread", or "read"), and which
    // come first ("newest" or "oldest"), for every source but a saved view,
    // which has its own, and Unread. A name this version does not know reads
    // as the first.
    Q_PROPERTY(QString showArticles READ showArticles WRITE setShowArticles NOTIFY showArticlesChanged)
    Q_PROPERTY(QString sortArticles READ sortArticles WRITE setSortArticles NOTIFY sortArticlesChanged)
    // When opening an article marks it read: "on-open", "after-10s" while it
    // stays open, or "never", named as in the web app. A name this version
    // does not know reads as "never".
    Q_PROPERTY(QString markAsRead READ markAsRead WRITE setMarkAsRead NOTIFY markAsReadChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)

public:
    // Reads Paths::settingsFile().
    explicit Settings(QObject *parent = nullptr);
    // Reads `path`; an empty one is no file, which nothing can be saved to.
    explicit Settings(const QString &path, QObject *parent = nullptr);

    QString path() const { return m_path; }
    QString error() const { return m_error; }
    // Whether error() is that the file could not be read, rather than that
    // a change could not be saved.
    bool unreadable() const { return m_unreadable; }

    bool loadRemoteImages() const { return value(loadRemoteImagesKey).toBool(false); }
    void setLoadRemoteImages(bool on);

    QJsonObject feedRemoteImages() const;
    // Whether the articles of the feed at `feedUrl` load their images: its
    // own choice, else loadRemoteImages().
    bool loadRemoteImagesFor(const QString &feedUrl) const;
    Q_INVOKABLE void setFeedRemoteImages(const QString &feedUrl, bool load);
    // Back to following loadRemoteImages.
    Q_INVOKABLE void clearFeedRemoteImages(const QString &feedUrl);
    // Clears it for a feed unsubscribed from, returning the choice it
    // cleared: the file's as it is now, under what this session could not
    // save, which may be newer than what feedRemoteImages() last read. A
    // feed set to never stays so, and nothing is returned: gone from here,
    // that choice could be lost before an undo has the feed back.
    std::optional<bool> takeFeedRemoteImages(const QString &feedUrl);
    // Puts back what takeFeedRemoteImages() returned, unless the feed was
    // set to never since.
    void restoreFeedRemoteImages(const QString &feedUrl, bool load);
    // Why the last change to the feed's own choice could not be saved, if
    // it is still unsaved, so that what changed it can say so.
    QString feedSaveError(const QString &feedUrl) const {
        return m_unsavedFeeds.contains(feedUrl) ? m_saveError : QString();
    }

    bool showSources() const { return value(showSourcesKey).toBool(true); }
    // While the file cannot be read, a change holds for this session and is
    // written with the next one that can be: showing or hiding the pane is
    // no reason to replace the file, and every other setting in it. Nor is
    // it one to write the other changes this session could not save, which
    // wait for another setting to change.
    void setShowSources(bool on);

    QString showArticles() const { return value(showArticlesKey).toString(); }
    QString sortArticles() const { return value(sortArticlesKey).toString(); }
    QString markAsRead() const { return value(markAsReadKey).toString(); }
    // Each does nothing for a name that is not one of choices(). The first
    // two are saved as setShowSources() saves.
    void setShowArticles(const QString &show);
    void setSortArticles(const QString &sort);
    void setMarkAsRead(const QString &when);
    // The names a setting takes, its default first; none for one that takes
    // no name.
    static QStringList choices(const QString &key);

    static constexpr char loadRemoteImagesKey[] = "loadRemoteImages";
    static constexpr char feedRemoteImagesKey[] = "feedRemoteImages";
    static constexpr char showSourcesKey[] = "showSources";
    static constexpr char showArticlesKey[] = "showArticles";
    static constexpr char sortArticlesKey[] = "sortArticles";
    static constexpr char markAsReadKey[] = "markAsRead";

    // The settings as the file holds them, every known one with its value
    // or its default, for the CLI.
    QJsonObject all() const;
    // Sets a known setting from the CLI; false, with the reason in `error`,
    // for an unknown key or a value of the wrong type, or when it cannot be
    // saved.
    bool set(const QString &key, const QJsonValue &value, QString *error);

signals:
    void loadRemoteImagesChanged();
    void feedRemoteImagesChanged();
    void showSourcesChanged();
    void showArticlesChanged();
    void sortArticlesChanged();
    void markAsReadChanged();
    void errorChanged();

private:
    // A known setting's default, or undefined for an unknown key.
    static QJsonValue defaultValue(const QString &key);
    // The stored value when it has its default's type, and is one of its
    // choices() when it has any, else the default, or never for a
    // markAsRead that is there but of no use.
    QJsonValue value(const QString &key) const;
    // Stores and saves `value`; false when it was already the value. With
    // a `feedUrl`, `key` is feedRemoteImagesKey and `value` that one feed's
    // entry, or undefined to remove it, set in the feeds as the file holds
    // them now, so that the entries changed elsewhere meanwhile are kept;
    // what that entry was before goes into `previous`. With `keepNever`, an
    // entry that is false stays. With `layoutOnly`, `value` alone is
    // written, the other unsaved changes staying so, and a file that cannot
    // be read is left as it is, with `value` held for the session.
    bool change(const QString &key, const QJsonValue &value, const QString &feedUrl = QString(),
                QJsonValue *previous = nullptr, bool keepNever = false, bool layoutOnly = false);
    // Sets, or with an undefined `load` removes, one feed's entry, and
    // returns what it was.
    QJsonValue changeFeedRemoteImages(const QString &feedUrl, const QJsonValue &load, bool keepNever = false);
    // The file's settings into `values`, an empty object when there is no
    // file, which sets `missing`; false, with the reason in `error`, when it
    // cannot be read.
    bool read(QJsonObject *values, QString *error, bool *missing = nullptr) const;
    // Makes the config directory and opens `file` in it, locked against
    // every other Settings until closed; false, with the reason in `error`,
    // when it cannot, or another holds the lock for too long.
    bool lock(QFile *file, QString *error) const;
    // Reads the file again, after a change made elsewhere.
    void reload();
    // `values` with the changes this session could not save on top.
    QJsonObject withUnsaved(QJsonObject values) const;
    // Drops the unsaved choices about remote images or marking as read that
    // `file`, just read, has a newer one for; whether there were any.
    bool dropOutdatedUnsaved(const QJsonObject &file);
    // Why what is still unsaved is; empty when nothing is.
    QString unsavedError() const {
        return m_unsaved.isEmpty() && m_unsavedFeeds.isEmpty() ? QString() : m_saveError;
    }
    // Takes `values`, with the changes this session could not save on top,
    // and signals each known setting whose value that changes.
    void apply(const QJsonObject &values);
    // Watches the file, its directory, or while there is none the
    // directory above it; a file replaced by a rename is a new one to
    // watch.
    void watch();
    void setError(const QString &error, bool unreadable = false);

    QString m_path;
    QJsonObject m_values;
    // The changes whose write failed, or that a change of layout held back,
    // kept for the session over what the file says.
    QJsonObject m_unsaved;
    // Likewise each feed's entry in feedRemoteImages, by its URL, null for
    // one removed, laid over the file's feeds rather than replacing them.
    QJsonObject m_unsavedFeeds;
    // What the file held for each of them when its write failed, null for
    // nothing; one not in here is not known.
    QJsonObject m_unsavedFrom;
    QJsonObject m_unsavedFeedsFrom;
    // Why m_unsaved or m_unsavedFeeds could not be written, kept so that it
    // is the error again once a file that was unreadable meanwhile reads
    // again.
    QString m_saveError;
    QString m_error;
    bool m_unreadable = false;
    QFileSystemWatcher m_watcher;
    // Gathers the several events one write makes into one reading.
    QTimer m_reload;
};
