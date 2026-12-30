#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QList>
#include <QString>
#include <QUrl>
#include <functional>
#include <optional>

class QXmlStreamReader;

// Feed bodies are untrusted input. Titles, summaries, and authors come out as
// plain text; `content` keeps the feed's HTML as it was, so the window shows
// it only through Sanitizer::toRichText, never as raw rich text.
struct ParsedItem {
    QString guid;
    QString title;
    QString url;
    QString author;
    QString summary;
    QString content;
    // Invalid when the feed gives no date that can be read.
    QDateTime published;
    // Set for a Nostr replaceable event ("30023:<pubkey>:<d>"): versions with
    // the same address are one article, and the highest `revision` (the
    // event's created_at) wins.
    QString address;
    qint64 revision = 0;
    // A Nostr video's (NIP-71): what plays it, its still, and its length in
    // seconds (negative when unknown). The URLs are http(s) only.
    QString mediaUrl;
    QString thumbnailUrl;
    double duration = -1;
    // The whole title of an item keyed by it (fallbackGuid()), when `title`
    // is cut: Store::saveItems() works out from it the keys an older readstr
    // gave the item. It is not stored.
    QString keyTitle = {};
    // The guid a readstr older than migration 24 gave the item, when it
    // differs, as it read the bytes from 0x80 to 0x9F of a feed in Latin-1 as
    // control characters: Store::saveItems() finds the item's row by it. It
    // is not stored.
    QString olderGuid = {};
    // The key migration 15 gave the item's row in place of olderGuid, when
    // its title as read then holds an entity's name literally: that title
    // with the name decoded, and the content as read then. It is not stored.
    QString olderDecodedGuid = {};
};

struct ParsedFeed {
    QString title;
    QString siteUrl;
    QString description;
    QList<ParsedItem> items;
};

// RSS 0.9x/1.0/2.0, Atom, and JSON Feed. Documents larger than maxBytes are
// refused, items beyond maxItems are dropped, and an XML document whose DTD
// declares entities is refused rather than expanded (billion laughs); external
// entities are never fetched.
namespace FeedParser {
inline constexpr qint64 maxBytes = 10 * 1024 * 1024;
inline constexpr int maxItems = 1000;
inline constexpr int maxSummaryLength = 500;
// Qt lays out a run of text with no break in it in time that grows with its
// square, so a title of megabytes would freeze the reader.
inline constexpr int maxTitleLength = 1000;
// Longer than a title's, as one author field can name every author of a paper
// and the rules and the search look for each; it shows on a single line.
inline constexpr int maxAuthorLength = 4000;

// `base` is the URL the document came from, used to resolve relative links.
std::optional<ParsedFeed> parse(const QByteArray &data, const QUrl &base, QString *error = nullptr);
// RFC 822/2822 (RSS) and RFC 3339 (Atom, JSON Feed) dates, returned in UTC.
QDateTime parseDate(const QString &text);
// Whether an inline tag (b, em, a, span, and the like) parts the words on
// either side of it. Display text keeps the space every tag leaves; the
// search index joins them, as the reader shows "pro<em>gram</em>ming" as one
// word. Block, line-break, and unknown tags part words either way.
enum class InlineTags { Separate, Join };
// Drops tags, comments, scripts, and styles, decodes entities, and collapses
// whitespace.
QString plainText(const QString &html, InlineTags inlineTags = InlineTags::Separate);
// Decodes character references (&amp;, &#38;, &#x26;), HTML 4's Latin-1 named
// entities (&eacute;, &Uuml;), and a few common others (&mdash;, &hellip;);
// anything else is left as written. A numeric reference from &#128; to &#159;
// reads as HTML reads it (windows1252Reference()).
QString decodeEntities(const QString &text);
// Replaces each reference decodeEntities() would decode, in order, with what
// `replacement` gives for it as written, "&" to ";".
QString replaceReferences(const QString &text, const std::function<QString(const QString &reference)> &replacement);
// Decodes only the named entities decodeEntities() learned along with the
// rest of HTML 4's Latin-1 names (&eacute;, &Uuml;, &shy;, and the like),
// leaving every other reference as written. Text stored before then holds
// these as the feed wrote them, and Store::migrate() decodes them there.
QString decodeAddedLatin1Entities(const QString &text);
// Decodes only the numeric references from &#128; to &#159; (&#x80; to
// &#x9F;), each to the C1 control character it names, as decodeEntities() did
// before it read them as Windows-1252, leaving every other reference as
// written. Store::migrate() reads with it the text a readstr made then.
QString decodeC1References(const QString &text);
// The character HTML reads a numeric character reference to `code` as. One
// from 0x80 to 0x9F is the Windows-1252 character with that byte ("&#146;"
// is ’), save the five bytes Windows-1252 leaves undefined, which stay the
// C1 control characters they name; any other code is itself.
char32_t windows1252Reference(char32_t code);
// The key of an item with no guid, id, or link: a SHA-256 of its title and
// content, so the same item read again finds its row.
QString fallbackGuid(const QString &title, const QString &content);
// Shortens plain text to at most maxSummaryLength characters, at a word
// when one ends past the halfway point, with an ellipsis. It takes text that
// is already plain, so a literal '<' in a text field survives.
QString summarize(QString text);
// The first maxLength characters of the text at most, never ending inside a
// surrogate pair, nor, as far as Qt tells, inside what reads as one character
// (an emoji sequence, a letter and its marks) unless that is itself too long
// to leave out. Qt can miss an emoji sequence in text with some scripts, such
// as Devanagari or Thai, which then ends in part of one.
QString limited(const QString &text, int maxLength);
// A feed's or category's name as shown: cleaned (cleanText()) and cut to
// maxTitleLength, as one from OPML is stored as the file had it, at any
// length. It is cut first too, so what is not shown is not cleaned.
QString shownTitle(const QString &text);
// Bidirectional formatting characters (embeddings, overrides, isolates, and
// marks), which can make text read differently than it is.
bool isBidiFormat(QChar character);
// Whether a character carries no text and parts the words on either side of
// it, as a space does: a control character, or U+FFFE, a byte-order mark
// read in the wrong byte order. cleanText() makes each a space, and the
// sanitizer shows each as one.
bool readsAsSpace(QChar character);
// Control characters and U+FFFE become spaces, bidirectional formatting
// characters go, and whitespace collapses, as for every text field a feed
// gives. The sanitizer drops the embeddings, overrides and isolates from an
// article's text and image labels but keeps the direction marks, which
// right-to-left prose relies on, and leaves the rest of its text as it is.
QString cleanText(const QString &text);
// True when the reader sits on a DTD that declares entities, which
// QXmlStreamReader would expand. Every XML reader here refuses such documents.
bool declaresEntities(const QXmlStreamReader &xml);
}
