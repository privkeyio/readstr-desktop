#include "articlemodel.h"

#include "feedparser.h"
#include "nip19.h"

ArticleModel::ArticleModel(QObject *parent) : QAbstractListModel(parent) {}

int ArticleModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : int(m_articles.size());
}

QHash<int, QByteArray> ArticleModel::roleNames() const {
    return {{ArticleIdRole, "articleId"}, {FeedIdRole, "feedId"},   {FeedTitleRole, "feedTitle"},
            {TitleRole, "title"},         {UrlRole, "url"},         {AuthorRole, "author"},
            {SummaryRole, "summary"},     {PublishedRole, "published"}, {ReadRole, "read"},
            {StarredRole, "starred"},     {HighlightedRole, "highlighted"},
            {PreviewRole, "preview"}};
}

QVariant ArticleModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() >= m_articles.size())
        return {};
    const Article &article = m_articles.at(index.row());
    switch (role) {
    case ArticleIdRole: return article.id;
    case FeedIdRole: return article.feedId;
    // A feed name from OPML is stored as the file had it, and a Nostr
    // author's npub, their name until the profile comes, is long.
    case FeedTitleRole: return Nip19::shortNpub(FeedParser::shownTitle(article.feedTitle), article.feedUrl);
    // An article saved before the parser cut titles and authors, and not
    // fetched since, has them whole.
    case TitleRole: return FeedParser::limited(article.title, FeedParser::maxTitleLength);
    case UrlRole: return article.url;
    case AuthorRole: return FeedParser::limited(article.author, FeedParser::maxAuthorLength);
    case SummaryRole: return article.summary;
    // An unknown date reaches QML as null rather than an invalid Date.
    case PublishedRole: return article.published.isValid() ? QVariant(article.published) : QVariant();
    case ReadRole: return article.read;
    case StarredRole: return article.starred;
    case HighlightedRole: return article.highlighted;
    case PreviewRole: {
        auto preview = m_previews.constFind(article.id);
        if (preview == m_previews.cend())
            preview = m_previews.insert(article.id, m_previewSource ? m_previewSource(article.id) : QString());
        return *preview;
    }
    default: return {};
    }
}

void ArticleModel::setArticles(const QList<Article> &articles) {
    const bool countChanges = articles.size() != m_articles.size();
    beginResetModel();
    m_articles = articles;
    m_previews.clear();
    endResetModel();
    if (countChanges)
        emit countChanged();
}

int ArticleModel::rowOf(qint64 articleId) const {
    for (qsizetype i = 0; i < m_articles.size(); ++i)
        if (m_articles.at(i).id == articleId)
            return int(i);
    return -1;
}

void ArticleModel::setFlags(int row, bool read, bool starred) {
    if (row < 0 || row >= m_articles.size())
        return;
    Article &article = m_articles[row];
    if (article.read == read && article.starred == starred)
        return;
    article.read = read;
    article.starred = starred;
    emit dataChanged(index(row), index(row), {ReadRole, StarredRole});
}

int ArticleModel::nextUnread(int from) const {
    for (qsizetype i = qMax<qsizetype>(0, qsizetype(from) + 1); i < m_articles.size(); ++i)
        if (!m_articles.at(i).read)
            return int(i);
    return -1;
}
