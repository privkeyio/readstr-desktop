#include "sanitizer.h"

#include <QCoreApplication>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

#include "feedparser.h"
#include "keywordfilter.h"

namespace {
// The bidirectional formatting characters that act on a span of text, not the
// single-position marks (ALM, LRM, RLM).
bool isDirectionOverride(QChar character) {
    const char16_t code = character.unicode();
    return FeedParser::isBidiFormat(character) && code != 0x061C && code != 0x200E && code != 0x200F;
}

// Each of these is emitted as a bare tag (a keeps its checked href).
const QSet<QString> kept{"p", "h1", "h2", "h3", "h4", "h5", "h6", "ul", "ol", "li", "blockquote", "pre",
                         "code", "em", "i", "strong", "b", "s", "sup", "sub", "a", "table", "tr", "td", "th",
                         "dl", "dt", "dd"};
// Tags Qt does not know, spelled as the kept tag that shows them the way a
// browser does: struck through, or in the code font.
const QHash<QString, QString> aliases{
    {"del", "s"}, {"strike", "s"}, {"tt", "code"}, {"kbd", "code"}, {"samp", "code"}};
// HTML's void elements: they never have content or an end tag.
const QSet<QString> voids{"area", "base", "br",   "col",   "embed", "hr",     "img", "input",
                          "link", "meta", "param", "source", "track", "wbr", "keygen"};
// Raw text: nothing inside is markup, up to the matching end tag, and all of
// it goes. An iframe leaves a link to what it embeds.
const QSet<QString> rawDropped{"script", "style", "iframe", "noscript", "noembed", "noframes", "textarea", "title",
                               "xmp"};
// Ordinary markup whose content goes with it. A video's or audio's content
// is what a browser shows when it cannot play it, as the window cannot, so
// it stays. (A ruby's fallback parentheses, rp, go too, but the Writer drops
// them, as their end tag may be left out.)
const QSet<QString> droppedWithContent{"object", "form", "svg", "math", "template", "select", "button",
                                       "canvas", "map", "head", "applet", "frameset", "dialog"};
// Blocks Qt does not get: their text stays, on a line of its own.
const QSet<QString> separating{"div", "section", "article", "header", "footer", "figure", "main", "aside",
                               "nav", "address", "details", "center", "caption", "hgroup", "body", "html"};

// Kept, but only one level deep and within the caps below.
const QSet<QString> tableParts{"table", "tr", "td", "th"};
// Kept tags that do not start a block of their own.
const QSet<QString> inlines{"a", "code", "em", "i", "strong", "b", "s", "sup", "sub"};
// Kept tags Qt indents, at most Sanitizer::maxIndentDepth of them at once.
const QSet<QString> indenting{"blockquote", "ul", "ol", "dd"};

constexpr qsizetype maxAltLength = 200;
// Qt lays out a table inside a table in time exponential in the depth (21
// levels took minutes), and every cell and row costs layout time, so tables
// do not nest and stay this big; what does not fit becomes block text.
constexpr int maxTableRows = 1000;
constexpr int maxTableCells = 32;
// The tags past the limits whose nesting is kept one by one (see skip()).
constexpr int maxSkipped = 4 * Sanitizer::maxDepth;
// A link's address is not text, so the output cap only notices it after the
// fact; one this long is no link anyone follows.
constexpr qsizetype maxUrlLength = 8 * 1024;
// Qt's line layout slows down badly on long runs without a break opportunity
// (a 512K-character word took seconds), so text gets a zero-width space after
// this many characters without one. It shows as nothing.
constexpr int maxRunLength = 80;
// A run that long is one endless cluster (a letter under thousands of
// combining marks): it breaks anyway, inside the cluster.
constexpr int maxClusterRunLength = 2 * maxRunLength;

bool isSpace(QChar character) {
    return character == ' ' || character == '\t' || character == '\n' || character == '\r' || character == '\f';
}

// Spaces, and format characters the filter rules ignore as invisible, are no
// part of a word they read.
bool isWordless(uint point) {
    return QChar::isSpace(point) || (KeywordFilter::isInvisible(point) && QChar::category(point) == QChar::Other_Format);
}

// A break opportunity for Qt's line layout; a no-break space is none.
bool breaksLines(QChar character) {
    return isSpace(character) || (character.isSpace() && character != QChar::Nbsp);
}

// Qt draws a control character that it does not take for a space, and a
// byte-order mark read in the wrong byte order, as a box with its code in
// it, or as whatever glyph a font gives it, which can be nothing at all; so
// a feed could write "cry&#1;pto" for the reader to show "crypto" where the
// filter rules, the search, and saved views read "cry pto". Each is a space
// here, as FeedParser::cleanText() makes it there, so the reader shows the
// gap the rules read whatever the fonts. The sanitizer's text is also what
// the search index and the filter rules read, but their words stay as they
// were: cleanText() read these as spaces already. The tab, line breaks, and
// the others Qt takes for spaces it collapses into one outside a pre, so
// they are left to it here; inside one withPreformattedBreaks() sees to
// them. The interlinear annotation characters (U+FFF9 to U+FFFB) are no
// controls and stay too: with the fonts tried Qt drew a box or a glyph for
// each, though that is up to the font, and the rules read them as
// characters that are no letter, so neither shows a word the other misses.
QString withControlsAsSpaces(QString text) {
    for (QChar &character : text)
        if (FeedParser::readsAsSpace(character) && !character.isSpace())
            character = ' ';
    return text;
}

// Qt lays out U+FFFC, the object replacement character, as an inline object,
// and with no object behind it as nothing at all, so a feed could write
// "cry&#xFFFC;pto" for the reader to show "crypto" where the filter rules,
// the search, and saved views read two words, it being no letter. Each is
// U+FFFD here, as a NUL is, which Qt draws as a glyph, or as a box with no
// font to give one, so the reader shows a mark between the words the rules
// read apart. Both are symbols to the rules and separators to the search's
// tokenizer, so they read the same words as before. A title, and a summary
// in the list, are plain text, where Qt draws U+FFFC as a box already.
QString withObjectsReplaced(QString text) {
    return text.replace(QChar::ObjectReplacementCharacter, QChar::ReplacementCharacter);
}

// Whether Qt starts no line for `text`: blanks it collapses, though not a
// no-break space, and a byte-order mark, which it drops. A pre keeps blanks.
bool isEmptyToQt(QStringView text, bool preformatted) {
    return std::all_of(text.cbegin(), text.cend(), [preformatted](QChar character) {
        return character == QChar::ByteOrderMark
               || (!preformatted && character.isSpace() && character != QChar::Nbsp
                   && character != QChar::ParagraphSeparator);
    });
}

// Inside a pre Qt drops a carriage return and draws a form feed with no
// width at all, so "cry&#13;pto" would show as "crypto" where the rules read
// two words; and how wide it draws a vertical tab or NEL is up to the font.
// A carriage return, alone or before a line feed, is a line feed, as HTML
// makes the line breaks it reads, and the others are spaces. The tab and
// the line feed Qt shows as they are.
QString withPreformattedBreaks(QString text) {
    text.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    for (QChar &character : text)
        if (character == '\r')
            character = '\n';
        else if (character == '\f' || character == '\v' || character == QChar(0x85))
            character = ' ';
    return text;
}

// Where a run without a line break opportunity stands, which goes on from
// one piece of text to the next: its length, the character before the next
// piece, whether that is the first half of a flag, and the blanks in a row
// inside a pre.
struct Run {
    int length = 0;
    char32_t last = 0;
    bool halfFlag = false;
    int blanks = 0;
};

// Unicode's canonical combining class of the viramas.
constexpr unsigned char viramaClass = 9;

bool isRegionalIndicator(char32_t point) {
    return point >= 0x1F1E6 && point <= 0x1F1FF;
}

// The Hangul letters that start a syllable, the vowels and finals that go on
// with one, and the syllables that are one character.
bool isHangulLead(char32_t point) {
    return (point >= 0x1100 && point <= 0x115F) || (point >= 0xA960 && point <= 0xA97C);
}

// Kirat Rai's vowels join by the same rules as Hangul's.
bool isHangulVowel(char32_t point) {
    return (point >= 0x1160 && point <= 0x11A7) || (point >= 0xD7B0 && point <= 0xD7C6)
           || point == 0x16D63 || (point >= 0x16D67 && point <= 0x16D6A);
}

bool isHangulFinal(char32_t point) {
    return (point >= 0x11A8 && point <= 0x11FF) || (point >= 0xD7CB && point <= 0xD7FB);
}

bool isHangulSyllable(char32_t point) {
    return point >= 0xAC00 && point <= 0xD7A3;
}

// Whether `point` goes on with the Hangul syllable `last` is in, by the rules
// of UAX #29 (GB6 to GB8): a lead takes another, a vowel, or a syllable; a
// vowel, or a syllable with no final, takes a vowel or a final; and a final,
// or a syllable with one, takes a final.
bool joinsHangul(char32_t last, char32_t point) {
    if (isHangulLead(last))
        return isHangulLead(point) || isHangulVowel(point) || isHangulSyllable(point);
    // Each lead and vowel pair has 28 syllables, the first with no final.
    if (isHangulVowel(last) || (isHangulSyllable(last) && (last - 0xAC00) % 28 == 0))
        return isHangulVowel(point) || isHangulFinal(point);
    return (isHangulFinal(last) || isHangulSyllable(last)) && isHangulFinal(point);
}

// Whether `point` is drawn with the character before it, which `run` holds: a
// combining mark (Thai, Lao, Khmer, and Burmese vowels and tones among them),
// a joiner or what follows a zero-width one, a variation selector, an emoji's
// skin tone or tag, the second half of a flag, a letter stacked under or
// joined to the one before by a virama (or a Khmer coeng), or the rest of the
// Hangul syllable before it. QTextBoundaryFinder does not do: Qt 6.12
// splits a flag or a joined emoji right after a Thai, Khmer, Burmese, or
// Devanagari letter, and a Javanese or Balinese stack anywhere.
bool joinsPrevious(char32_t point, const Run &run) {
    // Nothing to join: the text starts here, or goes on past an image.
    if (run.last == 0)
        return false;
    return QChar::isMark(point) || point == 0x200C || point == 0x200D || run.last == 0x200D
           || (point >= 0xFE00 && point <= 0xFE0F) || (point >= 0xE0100 && point <= 0xE01EF)
           || (point >= 0x1F3FB && point <= 0x1F3FF) || (point >= 0xE0020 && point <= 0xE007F)
           || (run.halfFlag && isRegionalIndicator(point))
           // Thai and Lao AM, and the halfwidth katakana sound marks, which
           // are letters to Unicode.
           || point == 0x0E33 || point == 0x0EB3 || point == 0xFF9E || point == 0xFF9F
           || (QChar::combiningClass(run.last) == viramaClass && QChar::isLetter(point))
           || joinsHangul(run.last, point);
}

// `text` with a zero-width space wherever a run gets too long. The reader
// wraps a pre's text, blanks and all, and Qt's line layout never finishes
// on 65,536 blanks in a row there, so in one (`preformatted`) a long run of
// them breaks too. Elsewhere Qt collapses them.
QString withLongRunsBroken(const QString &text, Run &run, bool preformatted) {
    QString broken;
    broken.reserve(text.size());
    for (qsizetype k = 0; k < text.size(); ++k) {
        const QChar character = text.at(k);
        const bool blank = preformatted && breaksLines(character) && character != '\n';
        if (blank && run.blanks >= maxRunLength) {
            broken += QChar(0x200B);
            run.blanks = 0;
        }
        run.blanks = blank ? run.blanks + 1 : 0;
        // Once the run is long enough the space goes before the next
        // character that starts a cluster of its own, never inside one
        // unless the run is far too long, and never inside a surrogate pair.
        const bool inPair = character.isLowSurrogate();
        const char32_t point = character.isHighSurrogate() && k + 1 < text.size() && text.at(k + 1).isLowSurrogate()
                                   ? QChar::surrogateToUcs4(character, text.at(k + 1))
                                   : character.unicode();
        if (!breaksLines(character) && !inPair
            && (run.length >= maxClusterRunLength || (run.length >= maxRunLength && !joinsPrevious(point, run)))) {
            broken += QChar(0x200B);
            run.length = 0;
            // Half a flag before the space pairs with nothing after it.
            run.halfFlag = false;
        }
        broken += character;
        run.length = breaksLines(character) ? 0 : run.length + 1;
        if (!inPair) {
            run.halfFlag = !run.halfFlag && isRegionalIndicator(point);
            run.last = point;
        }
    }
    return broken;
}

bool isAsciiLetter(QChar character) {
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
}

struct Tag {
    QString name;
    bool end = false;
    bool selfClosing = false;
    QString href, src, dataSrc, srcset, dataSrcset, alt, style, title;
};

Tag named(const QString &name) {
    Tag tag;
    tag.name = name;
    return tag;
}

// What a style attribute from QTextDocument::toHtml() says that the window
// shows as a tag. Qt writes the whole style itself, so a plain split reads it.
struct QtStyle {
    bool italic = false, bold = false, monospace = false, struck = false;
    // A paragraph indented on both sides, as Qt lays out a Markdown quote.
    bool quote = false;
};

QtStyle readQtStyle(const QString &style) {
    QtStyle read;
    int left = 0, right = 0;
    for (const QStringView declaration : QStringView(style).split(';')) {
        const qsizetype colon = declaration.indexOf(':');
        if (colon < 0)
            continue;
        const QString name = declaration.left(colon).trimmed().toString().toLower();
        const QString value = declaration.mid(colon + 1).trimmed().toString().toLower();
        if (name == QLatin1String("font-style")) {
            read.italic = value == QLatin1String("italic");
        } else if (name == QLatin1String("font-weight")) {
            bool numeric = false;
            const int weight = value.toInt(&numeric);
            read.bold = numeric ? weight >= 600 : value == QLatin1String("bold");
        } else if (name == QLatin1String("font-family")) {
            read.monospace = value.contains(QLatin1String("monospace"));
        } else if (name == QLatin1String("text-decoration")) {
            read.struck = value.contains(QLatin1String("line-through"));
        } else if (name == QLatin1String("margin-left") || name == QLatin1String("margin-right")) {
            QString number = value;
            number.remove(QLatin1String("px"));
            (name == QLatin1String("margin-left") ? left : right) = number.toInt();
        }
    }
    // Qt indents a quote by 40 pixels a level on the left and 40 on the right.
    read.quote = left >= 40 && right >= 40;
    return read;
}

// An image's or embed's description as its label shows it: on one line,
// without direction overrides, and cut short past maxAltLength.
QString shortDescription(QString text) {
    text.replace(QChar(0), QChar(0xFFFD));
    text.removeIf(isDirectionOverride);
    text = withControlsAsSpaces(withObjectsReplaced(std::move(text))).simplified();
    if (text.size() > maxAltLength) {
        text.truncate(maxAltLength);
        // Never half of a surrogate pair.
        if (text.back().isHighSurrogate())
            text.chop(1);
        text += QChar(0x2026);
    }
    return text;
}

// The candidate of a srcset nearest Sanitizer::imageWidth: by width
// descriptors, the widest at most that wide, else the narrowest; by pixel
// densities (a bare URL is 1x), the densest at most 2x, else the least
// dense. Each candidate is first put through `check`, which gives the
// address to use or empty for one that cannot be used, so an unusable one
// never wins over a usable one. Empty when it names none that can be used.
// Only the first few candidates count.
QString pickCandidate(const QString &srcset, const std::function<QString(const QString &)> &check) {
    constexpr int maxCandidates = 32;
    struct Candidate {
        QString url;
        double width = 0;
        double density = 1;
    };
    QList<Candidate> candidates;
    const qsizetype size = srcset.size();
    qsizetype i = 0;
    while (i < size && candidates.size() < maxCandidates) {
        while (i < size && (isSpace(srcset.at(i)) || srcset.at(i) == ','))
            ++i;
        const qsizetype start = i;
        while (i < size && !isSpace(srcset.at(i)))
            ++i;
        QString url = srcset.mid(start, i - start);
        // A comma ending the URL ends the candidate too.
        bool ended = false;
        while (url.endsWith(',')) {
            url.chop(1);
            ended = true;
        }
        Candidate candidate{url, 0, 1};
        if (!ended) {
            const qsizetype comma = srcset.indexOf(',', i);
            const qsizetype end = comma < 0 ? size : comma;
            // Descriptors are split on any ASCII whitespace, as the URL was.
            const QStringView descriptors = QStringView(srcset).mid(i, end - i);
            bool dropped = false;
            for (qsizetype at = 0; at < descriptors.size() && !dropped;) {
                while (at < descriptors.size() && isSpace(descriptors.at(at)))
                    ++at;
                const qsizetype from = at;
                while (at < descriptors.size() && !isSpace(descriptors.at(at)))
                    ++at;
                const QStringView descriptor = descriptors.mid(from, at - from);
                if (descriptor.isEmpty())
                    continue;
                bool number = false;
                const double value = descriptor.chopped(1).toDouble(&number);
                // A browser drops a candidate whose descriptor is no finite
                // number (a NaN, an infinity, or one too large for a double),
                // and an infinite width would beat every real one.
                if (!number || !std::isfinite(value)) {
                    dropped = true;
                    continue;
                }
                if (value <= 0)
                    continue;
                if (descriptor.endsWith('w'))
                    candidate.width = value;
                else if (descriptor.endsWith('x'))
                    candidate.density = value;
            }
            if (dropped)
                candidate.url.clear();
            i = end;
        }
        if (!candidate.url.isEmpty())
            candidates << candidate;
    }
    for (Candidate &candidate : candidates)
        candidate.url = check(candidate.url);
    candidates.removeIf([](const Candidate &candidate) { return candidate.url.isEmpty(); });
    const bool byWidth = std::any_of(candidates.cbegin(), candidates.cend(),
                                     [](const Candidate &candidate) { return candidate.width > 0; });
    const double target = byWidth ? Sanitizer::imageWidth : 2;
    const Candidate *best = nullptr;
    for (const Candidate &candidate : std::as_const(candidates)) {
        const double measure = byWidth ? candidate.width : candidate.density;
        if (byWidth && measure <= 0)
            continue;
        if (!best) {
            best = &candidate;
            continue;
        }
        const double current = byWidth ? best->width : best->density;
        const bool fits = measure <= target, bestFits = current <= target;
        if ((fits && (!bestFits || measure > current)) || (!fits && !bestFits && measure < current))
            best = &candidate;
    }
    return best ? best->url : QString();
}

class Writer {
public:
    static constexpr bool readsAttributes = true;

    Writer(const QUrl &base, const Sanitizer::Options &options)
        : m_base(base), m_qtStyles(options.qtStyles), m_imageLabels(options.imageLabels),
          m_imageGaps(options.imageGaps), m_undescribedGaps(options.undescribedGaps), m_images(options.images) {}

    void text(QStringView raw) {
        if (raw.isEmpty() || m_inRp)
            return;
        QString decoded = FeedParser::decodeEntities(raw.toString());
        decoded.replace(QChar(0), QChar(0xFFFD));
        decoded = withControlsAsSpaces(withObjectsReplaced(std::move(decoded)));
        const bool code = shownOpen(QStringLiteral("pre"));
        if (code)
            decoded = withPreformattedBreaks(std::move(decoded));
        // Embeddings, overrides and isolates can make the article read
        // differently than it is. The direction marks stay: right-to-left
        // articles need them to place punctuation and numbers.
        decoded.removeIf(isDirectionOverride);
        const QList<uint> points = QStringView(decoded).toUcs4();
        const auto word = std::find_if_not(points.cbegin(), points.cend(), isWordless);
        // Invisible format characters alone leave the gap to what follows
        // them, so it does not end a link: `<a>cry<img alt=z>&#x200B;</a>pto`.
        // A space of the author's before the first word stands in for it.
        const bool spaced = std::any_of(points.cbegin(), word, [](uint point) { return QChar::isSpace(point); });
        if ((spaced || word != points.cend()) && takeImageGap() && !spaced)
            decoded.prepend(QLatin1Char(' '));
        // The line breaks around the blocks in a pre are no line of it. Qt
        // shows nothing for up to two of them, but blank lines for more.
        const bool breaks = code && !inlines.contains(m_open.back()) && decoded.size() <= 2
                            && decoded.count('\n') == decoded.size();
        // Blanks of the author's in a pre stay after the line break that
        // stands in for the blocks that go, but for those directly in an empty
        // list.
        if (!breaks && !isEmptyToQt(decoded, code) && !isBlankInEmptyList(decoded) && dropEmptyBlocks() && code)
            partFromQtBlock();
        for (const QChar character : decoded)
            if (!isSpace(character)) {
                partFromQtBlock();
                m_boundary = false;
                m_qtText = m_qtLine = true;
                break;
            }
        // Spaces, and format characters the filter rules ignore as
        // invisible, right after a table's or a row's start tag hold no word,
        // so they get no tag before them, and what follows them is still
        // loose. Any other character, a format character the rules read
        // (U+0600, U+FFFB) or a mark they ignore (U+034F), gets one.
        const bool loose = m_out.size() == m_looseAt;
        const bool shown = loose && word != points.cend();
        if (shown)
            keepLooseText();
        QString broken = withLongRunsBroken(decoded, m_run, code);
        QString escaped = broken.toHtmlEscaped();
        const qsizetype room = Sanitizer::maxOutputLength - m_out.size();
        if (escaped.size() > room) {
            // Escaping makes a character at most six ("&quot;").
            broken.truncate(qMax<qsizetype>(0, room / 6));
            // Never half of a surrogate pair.
            if (!broken.isEmpty() && broken.back().isHighSurrogate())
                broken.chop(1);
            escaped = broken.toHtmlEscaped();
            m_full = true;
        }
        m_out += escaped;
        if (loose && !shown)
            m_looseAt = m_out.size();
    }

    bool full() const { return m_full || m_out.size() > Sanitizer::maxOutputLength; }

    void start(const Tag &tag) {
        const QString &name = tag.name;
        if (name == QLatin1String("br")) {
            endRuby();
            filled();
            m_out += QLatin1String("<br>");
            boundary();
        } else if (name == QLatin1String("hr")) {
            endRuby();
            filled();
            m_out += QLatin1String("<hr>");
            boundary();
        } else if (name == QLatin1String("img")) {
            image(tag);
        } else if (name == QLatin1String("iframe")) {
            embed(tag);
        } else if (name == QLatin1String("figcaption") || name == QLatin1String("summary")) {
            startCaption(name);
        } else if (name == QLatin1String("rt")) {
            endAnnotation();
            m_inRp = false;
            text(u"(");
            m_inRt = true;
        } else if (name == QLatin1String("rp")) {
            endAnnotation();
            m_inRp = true;
        } else if (m_qtStyles && name == QLatin1String("span")) {
            startSpan(tag);
        } else if (m_qtStyles && name == QLatin1String("p") && readQtStyle(tag.style).quote) {
            // Qt never nests paragraphs, so one flag is enough to close it.
            open(named(QStringLiteral("blockquote")));
            m_quoting = true;
        } else if (tableParts.contains(name)) {
            startTablePart(tag);
        } else if (separating.contains(name)) {
            separate();
        } else if (kept.contains(name)) {
            if (name == QLatin1String("dt") || name == QLatin1String("dd"))
                endDefinition();
            open(tag);
        }
    }

    void end(const QString &name) {
        if (name == QLatin1String("br")) {
            // Browsers read a stray </br> as <br>.
            endRuby();
            filled();
            m_out += QLatin1String("<br>");
            boundary();
        } else if (!m_flatOpen.isEmpty() && tableParts.contains(name)) {
            if (endFlat(name)) {
                separate();
            } else if (m_open.contains(QLatin1String("table"))) {
                // Not one of the flattened tables' own: it ends the open
                // table's cell, row, or the table itself, and the tables
                // left unclosed in there with it, as in a browser. With no
                // table open, it ends nothing.
                clearFlat();
                closeKept(name);
            }
        } else if (name == QLatin1String("figcaption") || name == QLatin1String("summary")) {
            endCaption(name);
        } else if (name == QLatin1String("rt")) {
            endAnnotation();
        } else if (name == QLatin1String("rp")) {
            m_inRp = false;
        } else if (name == QLatin1String("ruby")) {
            endRuby();
        } else if (m_qtStyles && name == QLatin1String("span")) {
            endSpan();
        } else if (m_qtStyles && m_quoting && name == QLatin1String("p")) {
            m_quoting = false;
            closeKept(QStringLiteral("blockquote"));
        } else if (separating.contains(name)) {
            separate();
        } else if (kept.contains(name)) {
            closeKept(name);
        }
    }

    QString finish() {
        endAnnotation();
        while (!m_open.isEmpty())
            popOpen();
        return m_out;
    }

private:
    // Where a tag starts in the output, with m_qtText and m_qtLine as they
    // were before it.
    struct BlockStart {
        qsizetype at = 0;
        bool qtText = false;
        bool qtLine = false;
    };
    // Empty blocks written one after the other, and where the last ends.
    struct EmptyBlock {
        BlockStart start;
        qsizetype end = 0;
    };

    void boundary() {
        m_imageGap = false;
        m_boundary = true;
        m_qtText = m_qtLine = false;
        m_run = {};
    }

    // An image or a label stands between the text before it and after it, so
    // no cluster goes on past it, though a run without a break may.
    void partClusters() {
        m_run.last = 0;
        m_run.halfFlag = false;
    }

    // Qt starts no block for a list, a table, or a row: what stands in one
    // outside its items or cells (words in bold, a link, an image's label)
    // goes on in the block before it. A table with no cell it drops
    // altogether, and as its end is no break, what follows goes on in the
    // last block Qt started, even one whose end was inside the table. Each
    // of these is a boundary in what the filter rules and the search read,
    // so `a<ul><b>b</b></ul>`, `a<table></table>b`, and
    // `<table><p>a</p></table>b` showed "ab" where they read "a b". Content
    // that would run on so in Qt's block is put on a line of its own, which
    // leaves what they read as it was, but where the output reaches
    // Sanitizer::maxOutputLength: the line break moves where that cuts it.
    void partFromQtBlock() {
        if (!m_boundary || !m_qtText)
            return;
        m_out += QLatin1String("<br>");
        boundary();
    }

    // Something Qt shows, or keeps a line for, is written next, so no block
    // open or ended by now is empty.
    void filled() {
        m_filledAt = m_out.size();
        m_emptyBlocks.clear();
        m_emptyCellEnd = -1;
        m_tableEndsEmpty = false;
    }

    qsizetype lastEmptyEnd() const {
        return m_emptyBlocks.isEmpty() ? -1 : m_emptyBlocks.back().end;
    }

    static bool isList(const QString &name) {
        return name == QLatin1String("ul") || name == QLatin1String("ol");
    }

    // Whether `text` is blanks right in a list that holds nothing yet, which
    // even no-break spaces do not have Qt start a line for.
    bool isBlankInEmptyList(QStringView text) const {
        const qsizetype list = shownBelow(m_open.size());
        return list >= 0 && isList(m_open.at(list)) && m_starts.at(list).at >= m_filledAt && !(m_boundary && m_qtText)
               && std::all_of(text.cbegin(), text.cend(), [](QChar character) { return character.isSpace(); });
    }

    // Whether only the starts of lists follow the last empty block. Qt starts
    // no block for those, so an inline tag there is still on that block's line.
    bool inListAfterEmptyBlock() const {
        const qsizetype end = qMax(m_emptyCellEnd, lastEmptyEnd());
        bool list = false;
        for (qsizetype k = m_open.size() - 1; end >= 0 && k >= 0; --k) {
            // One closed early has no start of its own to go by.
            if (m_early.at(k) || inlines.contains(m_open.at(k)))
                continue;
            if (m_starts.at(k).at < end)
                break;
            if (!isList(m_open.at(k)))
                return false;
            list = true;
        }
        return list;
    }

    // Where the innermost block Qt has open starts.
    qsizetype innermostBlock() const {
        for (qsizetype k = m_open.size() - 1; k >= 0; --k)
            if (!m_early.at(k) && !inlines.contains(m_open.at(k)))
                return m_starts.at(k).at;
        return 0;
    }

    // Notes the end tag just written of the block that began at `start`. An
    // empty one joins those before it with only blanks between, so there are
    // never more of them than a few for each open tag.
    void blockEnded(const QString &name, const BlockStart &start) {
        const bool empty = start.at >= m_filledAt;
        if (name == QLatin1String("td") || name == QLatin1String("th"))
            m_emptyCellEnd = empty ? m_out.size() : -1;
        if (name == QLatin1String("table")) {
            m_tableEndsEmpty = !m_emptyBlocks.isEmpty();
            m_emptyBlocks.clear();
        } else if (!empty || tableParts.contains(name)) {
            // What follows starts a block whatever stood before those in it.
            for (EmptyBlock &block : m_emptyBlocks)
                block.start.qtText = false;
            // Past the end of a block around it, the empty block a table
            // ended in is as an empty cell to what follows.
            if (m_tableEndsEmpty)
                m_emptyCellEnd = m_out.size();
        } else {
            EmptyBlock ended{start, m_out.size()};
            while (lastEmptyEnd() > start.at)
                m_emptyBlocks.removeLast();
            if (!m_emptyBlocks.isEmpty()) {
                const EmptyBlock &last = m_emptyBlocks.back();
                const QStringView between = QStringView(m_out).mid(last.end, start.at - last.end);
                if (std::all_of(between.cbegin(), between.cend(), [](QChar character) {
                        return character.isSpace() || character == QChar::ByteOrderMark;
                    })) {
                    ended.start = last.start;
                    m_emptyBlocks.removeLast();
                }
            }
            m_emptyBlocks.append(ended);
        }
    }

    // Qt gives the text right after the end of an empty block that block's
    // line, but starts another at the next inline tag: `<p></p>cry<b>pto</b>`
    // showed "cry" and "pto" on two lines where the filter rules and the
    // search read "crypto". Before such text the empty blocks go, which
    // showed nothing of their own there, and it is parted from the text
    // before them as if they had not been written. Those in a table have to
    // stay, so past one that ends in an empty cell or block an empty inline
    // tag has Qt start the line, as the one open() writes does in a list
    // after an empty block. Each character is dropped or moved once, so this
    // stays linear. Returns whether any went.
    bool dropEmptyBlocks() {
        bool dropped = false;
        if (!m_emptyBlocks.isEmpty() || m_emptyCellEnd >= 0) {
            const qsizetype inside = innermostBlock();
            const bool afterCell = m_emptyCellEnd > inside;
            if (!m_emptyBlocks.isEmpty()
                && isEmptyToQt(QStringView(m_out).mid(m_emptyBlocks.back().end), shownOpen(QStringLiteral("pre"))))
                m_emptyBlocks.back().end = m_out.size();
            while (!m_emptyBlocks.isEmpty() && m_emptyBlocks.back().start.at >= inside) {
                const EmptyBlock block = m_emptyBlocks.takeLast();
                m_out.remove(block.start.at, block.end - block.start.at);
                m_boundary = true;
                m_qtText = block.start.qtText;
                m_qtLine = block.start.qtLine;
                dropped = true;
            }
            if (afterCell)
                m_out += QLatin1String("<b></b>");
        }
        filled();
        return dropped;
    }

    // Whether a shown image that parts the words beside it in what the
    // filter rules read is still to be followed by a space, which is then
    // written before what follows it in its block, unless that begins with a
    // space of its own. As it only ever goes before what follows, no link,
    // block, or line ends in it, which would add an underline or a line's
    // height, and no line of a pre starts with it.
    bool takeImageGap() {
        return std::exchange(m_imageGap, false);
    }

    // Qt drops the text right after a table's or a row's start tag, up to
    // the next tag, where the filter rules and the search read it:
    // `<table><tr>cry<td>pto</td></tr></table>` showed "pto" alone. An empty
    // inline tag before it, which parts no words in what they read, makes it
    // text Qt keeps, where it was written, so what they read stays as it
    // was, but where the output reaches Sanitizer::maxOutputLength. Tables
    // with no such text come out as they were.
    void keepLooseText() {
        if (m_out.size() == m_looseAt)
            m_out += QLatin1String("<b></b>");
    }

    static bool continuesQtBlock(const QString &name) {
        return name == QLatin1String("ul") || name == QLatin1String("ol") || name == QLatin1String("table")
               || name == QLatin1String("tr");
    }

    // A caption's or summary's paragraph, remembered by where it opened so
    // its end closes that and nothing of the author's around it.
    void startCaption(const QString &name) {
        // A caption reads as one, in italics, and a summary, which no click
        // opens here, as the heading of what it would show.
        if (!open(named(QStringLiteral("p")), name))
            return;
        // Each recorded caption holds its own place in m_open, so there are
        // never more of them than maxDepth.
        m_captions.append({name, m_open.size() - 1});
        open(named(QLatin1String(name == QLatin1String("figcaption") ? "em" : "strong")));
    }

    void endCaption(const QString &name) {
        qsizetype k = m_captions.size() - 1;
        while (k >= 0 && m_captions.at(k).name != name)
            --k;
        const qsizetype shown = k >= 0 ? m_captions.at(k).at : -1;
        if (!endSkipped(name, shown) && k >= 0) {
            m_captions.resize(k);
            closeFrom(shown);
        }
    }

    // A tag's or caption's start that was not shown, past maxIndentDepth or
    // maxDepth, remembered by where in m_open it would be, so its end ends it
    // and nothing of the author's around it, and so it is forgotten once
    // whatever held it closes.
    void skip(const QString &name) {
        const qsizetype at = m_open.size();
        // Past maxSkipped, repeats at one place are counted, here and in
        // forget(), so the list grows no longer than that and one entry of a
        // kind for each name at each place in m_open.
        for (qsizetype k = m_skipped.size() - 1; k >= maxSkipped && m_skipped.at(k).at == at; --k) {
            if (!m_skipped.at(k).forgotten && m_skipped.at(k).name == name) {
                ++m_skipped[k].count;
                return;
            }
        }
        m_skipped.append({name, at, 1, false});
    }

    // Ends the innermost skipped `name`, and what was opened inside it;
    // returns false when there is none or the shown one at `shown` is inside
    // it.
    bool endSkipped(const QString &name, qsizetype shown) {
        for (qsizetype k = m_skipped.size() - 1; k >= 0; --k) {
            if (m_skipped.at(k).name != name)
                continue;
            const qsizetype at = m_skipped.at(k).at;
            if (at <= shown)
                return false;
            const bool block = !inlines.contains(name);
            if (--m_skipped[k].count == 0)
                dropSkipped(k);
            // A block's end ends a ruby inside it even when nothing of it is
            // open to close.
            if (block)
                endRuby();
            closeFrom(at);
            // As closeFrom() parts the words at the end of one closed early.
            if (block)
                separate();
            return true;
        }
        return false;
    }

    // Drops a skipped or forgotten start that has ended, and those after it at
    // its place, which were inside it: closeFrom() drops only those at later
    // places, and the end tag of one left would close what came after it.
    // Repeats counted together do not keep what was inside each, so past the
    // limits an unmatched end tag after many unclosed tags can still close a
    // block early.
    void dropSkipped(qsizetype k) {
        const qsizetype at = m_skipped.at(k).at;
        qsizetype end = k + 1;
        while (end < m_skipped.size() && m_skipped.at(end).at == at)
            ++end;
        m_skipped.remove(k, end - k);
    }

    // The tag to forget for one more to fit in a full m_open, once those
    // above m_open[parent] are closed early: the outermost one closed early,
    // or -1 when all are open in Qt's eyes too. The parts of the one open
    // table and the one open link stay, as what may start inside them
    // depends on them.
    qsizetype forgettable(qsizetype parent) const {
        for (qsizetype k = 0; k < m_open.size(); ++k)
            if ((m_early.at(k) || k > parent) && !tableParts.contains(m_open.at(k))
                && m_open.at(k) != QLatin1String("a"))
                return k;
        return -1;
    }

    // Takes a tag closed early out of m_open, which it only filled: Qt has
    // none of it open, and markup that never ends its paragraphs or list
    // items leaves one behind for each. An end tag may still be written for
    // it, so it is remembered as a skipped start is, in its place, with the
    // repeats there counted.
    void forget(qsizetype at) {
        QString name = m_open.takeAt(at);
        m_early.removeAt(at);
        m_starts.removeAt(at);
        --m_earlyCount;
        if (at < m_flatAt)
            --m_flatAt;
        for (qsizetype k = m_captions.size() - 1; k >= 0 && m_captions.at(k).at >= at; --k) {
            if (m_captions.at(k).at == at)
                name = m_captions.takeAt(k).name;
            else
                --m_captions[k].at;
        }
        for (qsizetype &start : m_spans)
            if (start > at)
                --start;
        qsizetype place = m_skipped.size();
        for (; place > 0 && m_skipped.at(place - 1).at > at; --place)
            --m_skipped[place - 1].at;
        m_skipped.insert(place, {name, at, 1, true});
        if (m_skipped.size() <= maxSkipped)
            return;
        // It and those that were inside it, moved down to its place, join
        // the repeats already there, or the list would grow with the input.
        qsizetype first = place;
        while (first > 0 && m_skipped.at(first - 1).at == at)
            --first;
        for (qsizetype k = place; k < m_skipped.size() && m_skipped.at(k).at == at;) {
            const Skipped &moved = m_skipped.at(k);
            qsizetype same = first;
            while (same < k
                   && (m_skipped.at(same).forgotten != moved.forgotten || m_skipped.at(same).name != moved.name))
                ++same;
            if (same == k) {
                ++k;
                continue;
            }
            m_skipped[same].count += moved.count;
            m_skipped.removeAt(k);
        }
    }

    // A dt's or dd's end tag may be left out: the next term or description
    // in the same list ends it, shown or skipped, as in a browser. As in a
    // browser, it ends nothing outside the innermost table part, list item,
    // quote or list in that list, and a term or description in no list
    // ends nothing. A list that was not shown holds its own too.
    void endDefinition() {
        qsizetype scope = m_open.lastIndexOf(QLatin1String("dl"));
        qsizetype list = m_skipped.size() - 1;
        while (list >= 0 && m_skipped.at(list).at > scope && m_skipped.at(list).name != QLatin1String("dl"))
            --list;
        if (list >= 0 && m_skipped.at(list).at > scope)
            scope = m_skipped.at(list).at - 1;
        else if (scope < 0)
            return;
        else
            list = -1;
        // A flattened table bounds them as a shown one does.
        if (!m_flatOpen.isEmpty())
            scope = qMax(scope, m_flatAt - 1);
        const auto bounds = [](const QString &name) {
            return name != QLatin1String("dd")
                   && (tableParts.contains(name) || name == QLatin1String("li") || indenting.contains(name));
        };
        for (qsizetype k = m_open.size() - 1; k > scope; --k) {
            if (bounds(m_open.at(k))) {
                scope = k;
                break;
            }
        }
        for (qsizetype k = scope + 1; k < m_open.size(); ++k) {
            if (m_open.at(k) == QLatin1String("dt") || m_open.at(k) == QLatin1String("dd")) {
                closeFrom(k);
                break;
            }
        }
        // What was shown inside a skipped term or description ends with it.
        // The list is in the order of m_open, so the first one is the lowest.
        const auto skippedTermOrDescription = [scope](const Skipped &skipped) {
            return skipped.at > scope
                   && (skipped.name == QLatin1String("dd") || skipped.name == QLatin1String("dt"));
        };
        const auto lowest = std::find_if(m_skipped.cbegin() + (list + 1), m_skipped.cend(), skippedTermOrDescription);
        if (lowest == m_skipped.cend())
            return;
        const qsizetype k = lowest - m_skipped.cbegin();
        closeFrom(lowest->at);
        // closeFrom() left only those at its place, which are inside it.
        m_skipped.erase(std::remove_if(m_skipped.begin() + k, m_skipped.end(),
                                       [&bounds](const Skipped &skipped) { return !bounds(skipped.name); }),
                        m_skipped.end());
    }

    // A ruby's annotation and fallback end with the block they are in, as
    // their end tags may be left out, so neither runs on into the next one.
    void endRuby() {
        endAnnotation();
        m_inRp = false;
    }

    // An rt's end tag may be left out: the next annotation, fallback, or
    // the ruby's end ends it, and a stray one is nothing.
    void endAnnotation() {
        if (!m_inRt)
            return;
        m_inRt = false;
        text(u")");
    }

    void separate() {
        endRuby();
        if (m_boundary)
            return;
        filled();
        m_out += QLatin1String("<br>");
        boundary();
    }

    // A table inside an open table, a row or cell outside one, and rows and
    // cells past the caps become separators, so only one level of table
    // with bounded rows and cells ever reaches Qt.
    void startTablePart(const Tag &tag) {
        const QString &name = tag.name;
        const qsizetype table = m_open.lastIndexOf(QLatin1String("table"));
        if (!m_flatOpen.isEmpty() || (table >= 0 && name == QLatin1String("table"))) {
            startFlat(name);
            separate();
            return;
        }
        if (name == QLatin1String("table")) {
            m_rows = 0;
            m_tableCell = false;
            open(tag);
            return;
        }
        if (table < 0) {
            separate();
            return;
        }
        if (name == QLatin1String("tr")) {
            // A new row ends the one still open, as in a browser.
            if (m_open.lastIndexOf(QLatin1String("tr")) > table)
                close(QStringLiteral("tr"));
            if (++m_rows > maxTableRows) {
                dropBlock(name);
                return;
            }
            m_cells = 0;
            openTablePart(tag, table);
            return;
        }
        const qsizetype row = m_open.lastIndexOf(QLatin1String("tr"));
        if (row < table) {
            separate();
            return;
        }
        if (++m_cells > maxTableCells) {
            dropBlock(name);
            return;
        }
        // So does a new cell the one still open.
        const qsizetype cell = qMax(m_open.lastIndexOf(QLatin1String("td")), m_open.lastIndexOf(QLatin1String("th")));
        if (cell > row)
            close(QString(m_open.at(cell)));
        m_tableCell |= openTablePart(tag, table);
    }

    // After Qt has closed the open table early, a row or cell would be a
    // new table of its own, so it is shown as a line break and held in
    // m_open as closed early from the start: it ends what it ended before,
    // and what is opened inside it ends with it, so what the filter rules
    // and the search read stays as it was, but where the output reaches
    // Sanitizer::maxOutputLength. Returns whether Qt gets it.
    bool openTablePart(const Tag &tag, qsizetype table) {
        if (!m_early.at(table))
            return open(tag);
        if (m_open.size() >= Sanitizer::maxDepth) {
            const qsizetype forgotten = forgettable(m_open.size());
            if (forgotten < 0) {
                dropBlock(tag.name);
                return false;
            }
            forget(forgotten);
        }
        m_open << tag.name;
        m_early << true;
        m_starts << BlockStart{};
        ++m_earlyCount;
        separate();
        return false;
    }

    // A block past a limit goes, but it still parts the words around it, as
    // it does in the article's own markup, which a saved view reads. What is
    // in a table or a row that goes is shown flat, as in a table in a table.
    void dropBlock(const QString &name) {
        separate();
        if (name == QLatin1String("table") || name == QLatin1String("tr"))
            startFlat(name);
        else
            skip(name);
    }

    void startFlat(const QString &name) {
        if (m_flatOpen.isEmpty()) {
            const qsizetype table = m_open.lastIndexOf(QLatin1String("table"));
            m_flatAt = table >= 0 ? table + 1 : m_open.size();
        }
        m_flatOpen << name;
        ++m_flatCounts[name];
    }

    // Ends the innermost flattened `name` and those inside it; returns false
    // when there is none. Each it looks at goes, so this stays linear.
    bool endFlat(const QString &name) {
        if (m_flatCounts.value(name) == 0)
            return false;
        QString ended;
        do {
            ended = m_flatOpen.takeLast();
            --m_flatCounts[ended];
        } while (ended != name);
        return true;
    }

    void clearFlat() {
        m_flatOpen.clear();
        m_flatCounts.clear();
    }

    // Returns whether it was opened, not dropped. A block dropped is skipped
    // as `endedBy`, the tag whose end is to end it, or its own name.
    bool open(const Tag &tag, const QString &endedBy = {}) {
        QString opening = QLatin1Char('<') + tag.name + QLatin1Char('>');
        if (tag.name == QLatin1String("a")) {
            // Links do not nest; a new one ends the one still open, as in a
            // browser. One Qt closed early counts too: what the author
            // opened inside it ends with it, as it did before, which keeps
            // what the filter rules and the search read.
            if (m_open.contains(QLatin1String("a")))
                close(QStringLiteral("a"));
            const QString url = linkTarget(tag.href);
            if (url.isEmpty())
                return false;
            opening = QLatin1String("<a href=\"") + url.toHtmlEscaped() + QLatin1String("\">");
        }
        if (!inlines.contains(tag.name))
            endRuby();
        const qsizetype parent = qtParent(tag.name);
        const bool full = m_open.size() >= Sanitizer::maxDepth;
        const qsizetype forgotten = full ? forgettable(parent) : -1;
        if (full && forgotten < 0) {
            if (inlines.contains(tag.name))
                skip(tag.name);
            else
                dropBlock(endedBy.isEmpty() ? tag.name : endedBy);
            return false;
        }
        if (indenting.contains(tag.name) && indentsAround(parent) >= Sanitizer::maxIndentDepth) {
            dropBlock(tag.name);
            return false;
        }
        closeEarly(parent);
        if (full)
            forget(forgotten);
        const bool qtText = m_qtText;
        // After the end of a block Qt starts a line for an inline tag, and
        // it keeps what is in a table. In a list after that end it takes a
        // second inline tag, or the text after the first is on another line.
        if (inlines.contains(tag.name) && inListAfterEmptyBlock()) {
            m_out += QLatin1String("<b></b>");
            filled();
        } else if (tableParts.contains(tag.name)
                   || (inlines.contains(tag.name) && qMax(m_emptyCellEnd, lastEmptyEnd()) > innermostBlock())) {
            filled();
        }
        m_open << tag.name;
        m_early << false;
        m_starts << BlockStart{m_out.size(), m_qtText, m_qtLine};
        m_out += opening;
        if (tag.name == QLatin1String("table") || tag.name == QLatin1String("tr"))
            m_looseAt = m_out.size();
        if (!inlines.contains(tag.name)) {
            boundary();
            // After the end of a block, though, Qt starts one here.
            if (continuesQtBlock(tag.name))
                m_qtText = m_qtLine = qtText;
        }
        return true;
    }

    // Qt's HTML parser does not nest every tag where it is written: a
    // paragraph whose nearest block is a paragraph, past inline tags and a
    // table or row outside its cells, becomes the next one, as does a list
    // item right inside a list item, and a term, description, row, or cell
    // goes up to the nearest tag that may hold it, or to the top. What it
    // passes over is closed there, so the end tags written for those later
    // match nothing and are dropped, and the text after them joins the block
    // of the text before: `<p><p></p>cry</p>pto` showed "crypto" where the
    // filter rules and the search read "cry pto". This is the index in
    // m_open of the tag Qt nests `name` in, or -1 for none, so that what it
    // would pass over is closed first.
    qsizetype qtParent(const QString &name) const {
        qsizetype parent = shownBelow(m_open.size());
        if (name == QLatin1String("p")) {
            qsizetype block = parent;
            while (block >= 0
                   && (inlines.contains(m_open.at(block)) || m_open.at(block) == QLatin1String("table")
                       || m_open.at(block) == QLatin1String("tr")))
                block = shownBelow(block);
            if (block >= 0 && m_open.at(block) == QLatin1String("p"))
                parent = shownBelow(block);
        } else if (name == QLatin1String("li") && parent >= 0 && m_open.at(parent) == QLatin1String("li")) {
            parent = shownBelow(parent);
        }
        const auto holds = [&name](const QString &open) {
            if (name == QLatin1String("dd") || name == QLatin1String("dt"))
                return open == QLatin1String("dl");
            if (name == QLatin1String("tr"))
                return open == QLatin1String("table");
            if (name == QLatin1String("td") || name == QLatin1String("th"))
                return open == QLatin1String("tr");
            return true;
        };
        while (parent >= 0 && !holds(m_open.at(parent)))
            parent = shownBelow(parent);
        return parent;
    }

    // The innermost tag below m_open[at] that is not closed early, or -1.
    qsizetype shownBelow(qsizetype at) const {
        do
            --at;
        while (at >= 0 && m_early.at(at));
        return at;
    }

    // How many blocks Qt indents what it nests in m_open[parent] by; those
    // above it, or closed early, indent nothing.
    int indentsAround(qsizetype parent) const {
        int around = 0;
        for (qsizetype k = 0; k <= parent; ++k)
            around += !m_early.at(k) && indenting.contains(m_open.at(k));
        return around;
    }

    bool shownOpen(const QString &name) const {
        for (qsizetype k = 0; k < m_open.size(); ++k)
            if (m_open.at(k) == name && !m_early.at(k))
                return true;
        return false;
    }

    // Closes the tags above m_open[parent] the way Qt would, leaving them in
    // m_open, so the author's end tags still end what they ended before.
    void closeEarly(qsizetype parent) {
        bool block = false, runsOn = false;
        for (qsizetype k = m_open.size() - 1; k > parent; --k) {
            if (m_early.at(k))
                continue;
            m_out += QLatin1String("</") + m_open.at(k) + '>';
            m_early[k] = true;
            ++m_earlyCount;
            if (!inlines.contains(m_open.at(k))) {
                block = true;
                runsOn = !m_tableCell && m_open.at(k) == QLatin1String("table");
                blockEnded(m_open.at(k), m_starts.at(k));
            }
        }
        if (block) {
            const bool qtLine = m_qtLine;
            boundary();
            m_qtLine = qtLine;
            // As in closeFrom(), for when the block opened next is dropped.
            if (runsOn)
                m_qtText = qtLine;
        }
    }

    // Ends the innermost open tag, writing its end tag unless it was closed
    // early; returns whether it was.
    bool popOpen() {
        const QString name = m_open.takeLast();
        const BlockStart start = m_starts.takeLast();
        if (m_early.takeLast()) {
            --m_earlyCount;
            return true;
        }
        m_out += QLatin1String("</") + name + '>';
        if (!inlines.contains(name))
            blockEnded(name, start);
        return false;
    }

    // A kept tag's end. When its start was a block past either limit, or
    // forgotten, it ends only what was opened inside that.
    void closeKept(const QString &name) {
        if (!endSkipped(name, m_open.lastIndexOf(name)))
            close(name);
    }

    void close(const QString &name) {
        const qsizetype at = m_open.lastIndexOf(name);
        if (at >= 0)
            closeFrom(at);
    }

    void closeFrom(qsizetype at) {
        // Only the end of a block is a boundary: after "a<em>b</em>" a block
        // that Qt does not get still needs its separator.
        for (qsizetype k = at; k < m_open.size(); ++k) {
            if (!inlines.contains(m_open.at(k))) {
                endRuby();
                break;
            }
        }
        // Qt reads the ends in a row from the innermost out, and the
        // outermost block among them decides whether what follows starts a
        // block: the end of a table Qt dropped lets it run on.
        bool block = false, earlyBlock = false, runsOn = false;
        while (m_open.size() > at) {
            const bool closesBlock = !inlines.contains(m_open.back());
            const bool dropped = !m_tableCell && m_open.back() == QLatin1String("table");
            if (popOpen()) {
                earlyBlock |= closesBlock;
            } else if (closesBlock) {
                block = true;
                runsOn = dropped;
            }
        }
        // The end of a block closed early ends nothing in Qt's eyes any more,
        // but it parted the words around it in what the filter rules and the
        // search read, and still does, so the reader shows a line break
        // there.
        if (block) {
            const bool qtLine = m_qtLine;
            boundary();
            m_qtLine = qtLine;
            if (runsOn)
                m_qtText = qtLine;
        } else if (earlyBlock) {
            separate();
        }
        if (m_open.size() < m_flatAt)
            clearFlat();
        forgetClosed();
    }

    void forgetClosed() {
        if (!m_captions.isEmpty())
            m_captions.removeIf([this](const Caption &caption) { return caption.at >= m_open.size(); });
        // The list is in the order of m_open, so what was skipped inside the
        // closed tags is at its end.
        while (!m_skipped.isEmpty() && m_skipped.back().at > m_open.size())
            m_skipped.removeLast();
    }

    // The tags a span's style stands for, opened in a fixed order and
    // closed with it. Each span remembers where its tags begin, so its end
    // closes them and whatever is still open inside them.
    void startSpan(const Tag &tag) {
        if (m_spans.size() >= Sanitizer::maxDepth) {
            ++m_spanOverflow;
            return;
        }
        m_spans << m_open.size();
        const QtStyle style = readQtStyle(tag.style);
        if (style.bold)
            open(named(QStringLiteral("strong")));
        if (style.italic)
            open(named(QStringLiteral("em")));
        if (style.struck)
            open(named(QStringLiteral("s")));
        if (style.monospace)
            open(named(QStringLiteral("code")));
    }

    void endSpan() {
        if (m_spanOverflow > 0) {
            --m_spanOverflow;
            return;
        }
        if (m_spans.isEmpty())
            return;
        const qsizetype start = m_spans.takeLast();
        while (m_open.size() > start)
            popOpen();
        forgetClosed();
    }

    // The checked, encoded address for a link or image, or empty.
    QString linkTarget(const QString &href) const {
        const QUrl url = Sanitizer::webUrl(href, m_base);
        const QString encoded = url.isEmpty() ? QString() : url.toString(QUrl::FullyEncoded);
        return encoded.size() > maxUrlLength ? QString() : encoded;
    }

    // The image's source: its srcset's candidate, its data-src, or its src.
    QString imageSource(const Tag &tag) const {
        for (const QString *candidates : {&tag.dataSrcset, &tag.srcset}) {
            const QString url = pickCandidate(*candidates, [this](const QString &href) { return linkTarget(href); });
            if (!url.isEmpty())
                return url;
        }
        const QString lazy = linkTarget(tag.dataSrc);
        return lazy.isEmpty() ? linkTarget(tag.src) : lazy;
    }

    void image(const Tag &tag) {
        const QString url = imageSource(tag);
        if (url.isEmpty())
            return;
        // A fragment names no other image, so the image is known without
        // it. In a fully encoded URL, a '#' can only start the fragment.
        const QString key = url.left(url.indexOf('#'));
        if (m_images.found && !m_found.contains(key)) {
            m_found.insert(key);
            *m_images.found << key;
        }
        const Sanitizer::LocalImage *local =
            m_images.local && m_images.local->contains(key) ? &*m_images.local->constFind(key) : nullptr;
        const QString alt = shortDescription(tag.alt);
        // QUrl takes file://host/path for a local file too, though it is
        // another machine's.
        if (local && local->file.isLocalFile() && local->file.host().isEmpty()) {
            // Qt adds an image outside any block to the block before it, on
            // that block's last line, where a browser gives it a line of its
            // own.
            const bool own = m_earlyCount == m_open.size();
            if (!own)
                partFromQtBlock();
            filled();
            // Never wider than the text, and as tall as that makes it.
            m_out += QLatin1String(own ? "<p><img src=\"" : "<img src=\"")
                     + local->file.toString(QUrl::FullyEncoded).toHtmlEscaped() + QLatin1Char('"');
            if (local->width > 0)
                m_out += QStringLiteral(" width=\"%1\"").arg(local->width);
            m_out += QLatin1String(own ? " style=\"max-width: 100%\"></p>" : " style=\"max-width: 100%\">");
            if (own) {
                boundary();
            } else {
                m_boundary = false;
                m_qtText = m_qtLine = true;
                partClusters();
                // The filter rules and the search read a described image as
                // its description between spaces (see labelledLink()), and a
                // Markdown article's read its label, described or not, so
                // the words beside it are two. Shown at its own width, an
                // image a pixel wide parted nothing a reader sees:
                // `cry<img alt=z>pto` read "cry z pto" and showed "crypto".
                // A space before what follows it in the block parts them in
                // the reader too (see takeImageGap()). An HTML image with no
                // description parts nothing in what they read, so it gets
                // none.
                m_imageGap = m_imageGap || m_qtStyles || !alt.isEmpty();
            }
            return;
        }
        QString label;
        if (!m_imageLabels)
            label = alt;
        else if (alt.isEmpty())
            label = QCoreApplication::translate("Sanitizer", "[image]");
        else
            label = QCoreApplication::translate("Sanitizer", "[image: %1]").arg(alt);
        labelledLink(url, label);
    }

    // An embedded page, a video player mostly, is not shown, but where it
    // goes is: a link to it, labelled with its title and its host. Its
    // source is a lazy loader's data-src, else its src.
    void embed(const Tag &tag) {
        const QString lazy = linkTarget(tag.dataSrc);
        const QString url = lazy.isEmpty() ? linkTarget(tag.src) : lazy;
        if (url.isEmpty())
            return;
        QString label = shortDescription(tag.title);
        if (m_imageLabels) {
            // The host is always there, as the address spells it, so
            // neither a title nor a lookalike in another script passes for
            // a familiar one; and the title has no brackets, so it cannot
            // fake a label of its own.
            const QString host = QUrl(url).host(QUrl::FullyEncoded);
            const QString title = shortDescription(QString(tag.title).remove('[').remove(']'));
            label = title.isEmpty() ? QCoreApplication::translate("Sanitizer", "[embed: %1]").arg(host)
                                    : QCoreApplication::translate("Sanitizer", "[embed: %1 (%2)]").arg(title, host);
        }
        labelledLink(url, label);
    }

    void labelledLink(const QString &url, QString label) {
        if (m_imageGaps)
            label.clear();
        else if (label.isEmpty() && !m_undescribedGaps)
            return;
        // The description alone has no brackets to part it from the words
        // around it, which a link holding the image or embed would run into
        // it.
        const QString padding = m_imageLabels ? QString() : QStringLiteral(" ");
        // Inside a link the label is part of that link already.
        const bool linked = shownOpen(QStringLiteral("a"));
        if (linked)
            dropEmptyBlocks();
        partFromQtBlock();
        filled();
        const QString gap = takeImageGap() ? QStringLiteral(" ") : QString();
        if (linked) {
            keepLooseText();
            m_out += gap + padding + label.toHtmlEscaped() + padding;
        } else
            m_out += gap + padding + QLatin1String("<a href=\"") + url.toHtmlEscaped() + QLatin1String("\">")
                     + label.toHtmlEscaped() + QLatin1String("</a>") + padding;
        m_boundary = false;
        m_qtText = m_qtLine = true;
        partClusters();
    }

    QUrl m_base;
    bool m_qtStyles = false;
    bool m_imageLabels = true;
    bool m_imageGaps = false;
    bool m_undescribedGaps = false;
    Sanitizer::Images m_images;
    QSet<QString> m_found;
    bool m_quoting = false;
    QList<qsizetype> m_spans;
    int m_spanOverflow = 0;
    // Open captions and summaries: where each one's paragraph is in m_open.
    struct Caption {
        QString name;
        qsizetype at = 0;
    };
    QList<Caption> m_captions;
    // Starts that were not shown, or that forget() took out of m_open, and
    // whose ends are still to come, by name and where in m_open each would
    // be, with how many there are of each.
    struct Skipped {
        QString name;
        qsizetype at = 0;
        int count = 0;
        bool forgotten = false;
    };
    QList<Skipped> m_skipped;
    // Inside an rt, whose closing parenthesis is still to come, and inside
    // an rp, whose text goes.
    bool m_inRt = false;
    bool m_inRp = false;
    QString m_out;
    QStringList m_open;
    // Whether each tag in m_open was closed early by qtParent(), or opened
    // so by openTablePart(), and how many were.
    QList<bool> m_early;
    qsizetype m_earlyCount = 0;
    // Where each tag in m_open starts; unused for one closed early.
    QList<BlockStart> m_starts;
    // See dropEmptyBlocks(): what is empty starts at m_filledAt or after it.
    qsizetype m_filledAt = 0;
    QList<EmptyBlock> m_emptyBlocks;
    // Where the last cell ended if it was empty and nothing followed it.
    // Past a block around the table, also for one that ended in an empty block.
    qsizetype m_emptyCellEnd = -1;
    bool m_tableEndsEmpty = false;
    bool m_boundary = true;
    // Whether what is written next would go on in a block of Qt's that
    // holds something: a boundary() is a break there too, but for the
    // starts continuesQtBlock() names and the end of a table Qt dropped.
    // And whether the last block or line Qt started holds something, which
    // the end of a block leaves as it was.
    bool m_qtText = false;
    bool m_qtLine = false;
    bool m_full = false;
    Run m_run;
    // The table parts opened inside the open table, or in a table or row that
    // was dropped, which are shown flat, and how many there are of each name;
    // rows of the open table, and cells of its open row.
    QStringList m_flatOpen;
    QHash<QString, int> m_flatCounts;
    // How many tags of m_open are around the flattened parts: they end with
    // the innermost of those, which is the open table if there is one.
    qsizetype m_flatAt = 0;
    int m_rows = 0;
    int m_cells = 0;
    // Whether the open table has shown a cell; Qt drops one that has none.
    bool m_tableCell = false;
    // The end of the output when it last ended in a table's or a row's
    // start tag and blanks, whose text Qt drops (see keepLooseText()).
    qsizetype m_looseAt = -1;
    // See takeImageGap().
    bool m_imageGap = false;
};

// Reads the words Writer writes, without writing them: the text, with a
// space wherever Writer always parts what is around a tag. An image, or an
// end tag that may end a block, parts it only at times. What those times are
// is left to Writer: where only such a tag stands between two words, this
// gives up, and unsure() tells. Of the tags open it knows only the innermost
// ones, as long as each ends in its turn, which is enough for ordinary markup.
class Words {
public:
    static constexpr bool readsAttributes = false;

    void text(QStringView raw) {
        QString decoded;
        if (raw.contains('&')) {
            decoded = FeedParser::decodeEntities(raw.toString());
            raw = decoded;
        }
        if (raw.isEmpty())
            return;
        if (m_last == Last::MaybeGap && !raw.front().isSpace()) {
            m_unsure = true;
            return;
        }
        m_text += raw;
        m_last = raw.back().isSpace() ? Last::Gap : Last::Word;
    }

    bool full() const { return m_unsure; }
    bool unsure() const { return m_unsure; }

    void start(const Tag &tag) {
        const QString &name = tag.name;
        if (inlines.contains(name)) {
            if (name == QLatin1String("a")) {
                // It ends a link still open, and the blocks in that.
                if (m_linked) {
                    lose();
                    // Past the depth, the first may have been passed over,
                    // and end later with a block of this one's text.
                    if (m_unended >= Sanitizer::maxDepth / 2)
                        m_unsure = true;
                }
                m_linked = true;
            }
            opened(name, true);
        } else if (separating.contains(name) || name == QLatin1String("br") || name == QLatin1String("hr")) {
            part();
        } else if (startsBlock(name)) {
            part();
            const QString parent = m_open.isEmpty() ? QString() : m_open.back().name;
            // Outside its place a row or cell opens nothing, and it, a term,
            // and a description may end others, and what is in them.
            bool inPlace = true;
            if (name == QLatin1String("dt") || name == QLatin1String("dd"))
                inPlace = parent == QLatin1String("dl");
            else if (name == QLatin1String("tr"))
                inPlace = parent == QLatin1String("table");
            else if (name == QLatin1String("td") || name == QLatin1String("th"))
                inPlace = parent == QLatin1String("tr") && m_open.back().inPlace;
            if (!inPlace)
                m_open.clear();
            opened(name, inPlace);
        } else if (name == QLatin1String("img") || name == QLatin1String("iframe")) {
            maybePart();
        } else if (name == QLatin1String("rt") || name == QLatin1String("rp")) {
            m_unsure = true;
        }
    }

    void end(const QString &name) {
        if (separating.contains(name) || name == QLatin1String("br")) {
            part();
            return;
        }
        const bool inLine = inlines.contains(name);
        if (!inLine && !startsBlock(name))
            return;
        if (m_open.isEmpty() || m_open.back().name != name || m_unended > maxSkipped) {
            lose();
            return;
        }
        const bool inPlace = m_open.takeLast().inPlace;
        m_unended -= tagsFor(name);
        if (name == QLatin1String("a"))
            m_linked = false;
        if (inLine)
            return;
        if (inPlace)
            part();
        else
            maybePart();
    }

    QString take() { return std::move(m_text); }

private:
    struct Open {
        QString name;
        bool inPlace = true;
    };

    static bool startsBlock(const QString &name) {
        return kept.contains(name) || name == QLatin1String("figcaption") || name == QLatin1String("summary");
    }

    // A caption is shown as a paragraph in italics or bold.
    static int tagsFor(const QString &name) {
        return name == QLatin1String("figcaption") || name == QLatin1String("summary") ? 2 : 1;
    }

    void opened(const QString &name, bool inPlace) {
        m_open.append({name, inPlace});
        m_unended += tagsFor(name);
    }

    void part() {
        if (m_last != Last::Gap)
            m_text += ' ';
        m_last = Last::Gap;
    }

    void maybePart() {
        if (m_last == Last::Word)
            m_last = Last::MaybeGap;
    }

    // A tag ends others than the innermost one, or none: which are open
    // still is no longer known.
    void lose() {
        maybePart();
        m_open.clear();
    }

    enum class Last { Gap, Word, MaybeGap };
    // What the text so far ends in; the start is as good as a gap.
    Last m_last = Last::Gap;
    QString m_text;
    QList<Open> m_open;
    // At least as many as Writer has open or skipped: past maxSkipped it
    // counts repeats, and an end tag may end more than its own.
    qsizetype m_unended = 0;
    bool m_linked = false;
    bool m_unsure = false;
};

// Reads the tag starting at html[i] == '<' (a start or end tag whose name
// begins with a letter). Returns the index just past its '>', or -1 when the
// text ends inside it. Quoted attribute values may hold '>'. The attributes
// are passed over, not read, when `attributes` is false.
qsizetype readTag(const QString &html, qsizetype i, Tag &tag, bool attributes) {
    const qsizetype size = html.size();
    tag.end = html.at(i + 1) == '/';
    qsizetype j = tag.end ? i + 2 : i + 1;
    const qsizetype nameStart = j;
    while (j < size && !isSpace(html.at(j)) && html.at(j) != '/' && html.at(j) != '>')
        ++j;
    tag.name = html.mid(nameStart, j - nameStart).toLower();
    int seen = 0;
    while (j < size) {
        while (j < size && isSpace(html.at(j)))
            ++j;
        if (j >= size)
            return -1;
        if (html.at(j) == '>')
            return j + 1;
        if (html.at(j) == '/') {
            ++j;
            if (j < size && html.at(j) == '>') {
                tag.selfClosing = true;
                return j + 1;
            }
            continue;
        }
        const qsizetype attributeStart = j;
        while (j < size && !isSpace(html.at(j)) && html.at(j) != '=' && html.at(j) != '>' && html.at(j) != '/')
            ++j;
        if (j == attributeStart)
            ++j;
        const qsizetype attributeEnd = j;
        while (j < size && isSpace(html.at(j)))
            ++j;
        QStringView value;
        if (j < size && html.at(j) == '=') {
            ++j;
            while (j < size && isSpace(html.at(j)))
                ++j;
            if (j < size && (html.at(j) == '"' || html.at(j) == '\'')) {
                const qsizetype close = html.indexOf(html.at(j), j + 1);
                if (close < 0)
                    return -1;
                value = QStringView(html).mid(j + 1, close - j - 1);
                j = close + 1;
            } else {
                const qsizetype valueStart = j;
                while (j < size && !isSpace(html.at(j)) && html.at(j) != '>')
                    ++j;
                value = QStringView(html).mid(valueStart, j - valueStart);
            }
        }
        if (!attributes)
            continue;
        const QString name = html.mid(attributeStart, attributeEnd - attributeStart).toLower();
        // The first of a repeated attribute wins, as in a browser.
        const int which = name == QLatin1String("href")          ? 1
                          : name == QLatin1String("src")         ? 2
                          : name == QLatin1String("data-src")    ? 4
                          : name == QLatin1String("alt")         ? 8
                          : name == QLatin1String("style")       ? 16
                          : name == QLatin1String("srcset")      ? 32
                          : name == QLatin1String("data-srcset") ? 64
                          : name == QLatin1String("title")       ? 128
                                                                 : 0;
        if (which && !(seen & which)) {
            seen |= which;
            const QString decoded = FeedParser::decodeEntities(value.toString());
            (which == 1    ? tag.href
             : which == 2  ? tag.src
             : which == 4  ? tag.dataSrc
             : which == 8  ? tag.alt
             : which == 16 ? tag.style
             : which == 32 ? tag.srcset
             : which == 64 ? tag.dataSrcset
                           : tag.title) = decoded;
        }
    }
    return -1;
}

// Where the raw text of `name` (script, style, ...) ends: the index of its
// "</name" closer, or the end of the text when it has none.
qsizetype rawTextEnd(const QString &html, qsizetype from, const QString &name) {
    const QString closer = QLatin1String("</") + name;
    qsizetype at = from;
    while ((at = html.indexOf(closer, at, Qt::CaseInsensitive)) >= 0) {
        const qsizetype after = at + closer.size();
        if (after >= html.size() || isSpace(html.at(after)) || html.at(after) == '>' || html.at(after) == '/')
            return at;
        at = after;
    }
    return html.size();
}
}

namespace Sanitizer {
QUrl webUrl(const QString &href, const QUrl &base) {
    // Browsers drop tabs and newlines anywhere in a URL and trim controls and
    // spaces from its ends, so "java\tscript:" is javascript: to them; this
    // reads it the same way before checking the scheme.
    QString cleaned;
    cleaned.reserve(href.size());
    for (const QChar character : href)
        if (character != '\t' && character != '\n' && character != '\r')
            cleaned += character;
    qsizetype first = 0, last = cleaned.size();
    while (first < last && cleaned.at(first).unicode() <= 0x20)
        ++first;
    while (last > first && cleaned.at(last - 1).unicode() <= 0x20)
        --last;
    cleaned = cleaned.mid(first, last - first);
    if (cleaned.isEmpty())
        return {};
    const QUrl relative(cleaned);
    QUrl url = base.isValid() && !base.isRelative() ? base.resolved(relative) : relative;
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || (scheme != QLatin1String("http") && scheme != QLatin1String("https"))
        || url.host().isEmpty())
        return {};
    // Credentials in a link only serve to disguise where it goes.
    return url.adjusted(QUrl::RemoveUserInfo);
}

QString plainToRichText(const QString &text) {
    // A summary stored before FeedParser::cleanText() made U+FFFE a space
    // may still hold one, and any may hold U+FFFC. Well-formed first, as
    // linesToRichText() is, so dropping an override between two lone halves
    // pairs no two.
    QString clean =
        withControlsAsSpaces(withObjectsReplaced(KeywordFilter::wellFormed(text.left(maxInputLength))));
    clean.removeIf(isDirectionOverride);
    if (clean.isEmpty())
        return {};
    // A summary stored before FeedParser capped them can be one long word.
    Run run;
    return QLatin1String("<p>") + withLongRunsBroken(clean, run, false).toHtmlEscaped() + QLatin1String("</p>");
}

QString linesToRichText(const QString &text) {
    // Well-formed first: QRegularExpression parts no paragraph of text holding
    // a lone surrogate, and dropping an override between two would pair them.
    QString clean = KeywordFilter::wellFormed(text.left(maxInputLength));
    clean.removeIf(isDirectionOverride);
    clean.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    QString out;
    static const QRegularExpression blank(QStringLiteral("\\n[ \\t]*\\n\\s*"));
    for (const QString &paragraph : clean.split(blank, Qt::SkipEmptyParts)) {
        const QString trimmed = paragraph.trimmed();
        if (!trimmed.isEmpty())
            out += QLatin1String("<p>") + trimmed.toHtmlEscaped().replace('\n', QLatin1String("<br>"))
                + QLatin1String("</p>");
    }
    return out;
}
}

namespace {
// Hands the text and tags of `input` that are shown to `writer`, a Writer or
// a Words. Returns whether any was cut off.
template <typename Output>
bool readHtml(const QString &input, qsizetype maxInputLength, Output &writer) {
    // Lone surrogates as U+FFFD, as the library stores them: dropping a tag,
    // an override, or an invisible character between two would pair them.
    const QString html = KeywordFilter::wellFormed(input.left(maxInputLength));
    const qsizetype size = html.size();
    // Inside an element dropped with its content: its name and how deeply it
    // nests in itself.
    QString skipping;
    int skipDepth = 0;

    qsizetype i = 0, textStart = 0;
    auto flush = [&](qsizetype end) {
        if (skipping.isEmpty() && end > textStart)
            writer.text(QStringView(html).mid(textStart, end - textStart));
    };
    bool cut = input.size() > maxInputLength;
    while (i < size) {
        // Every link and image carries a whole URL, so a few bytes of input
        // can become many of output; past the cap the rest goes.
        if (writer.full()) {
            cut = true;
            textStart = size;
            break;
        }
        i = html.indexOf('<', i);
        if (i < 0)
            break;
        const QChar next = i + 1 < size ? html.at(i + 1) : QChar();
        const QChar afterSlash = i + 2 < size ? html.at(i + 2) : QChar();
        if (QStringView(html).mid(i, 4) == QLatin1String("<!--")) {
            flush(i);
            const qsizetype end = html.indexOf(QLatin1String("-->"), i + 4);
            i = textStart = end < 0 ? size : end + 3;
            continue;
        }
        if (next == '!' || next == '?' || (next == '/' && !isAsciiLetter(afterSlash) && afterSlash != QChar())) {
            // Doctypes, processing instructions, CDATA, and "</ x>" are bogus
            // comments up to the next '>'.
            flush(i);
            const qsizetype end = html.indexOf('>', i + 1);
            i = textStart = end < 0 ? size : end + 1;
            continue;
        }
        if (!isAsciiLetter(next) && !(next == '/' && isAsciiLetter(afterSlash))) {
            // A '<' that starts no tag is text.
            ++i;
            continue;
        }
        flush(i);
        Tag tag;
        const qsizetype after = readTag(html, i, tag, Output::readsAttributes);
        if (after < 0) {
            // A tag still open at the end swallows the rest of the text.
            i = textStart = size;
            break;
        }
        i = textStart = after;

        if (!skipping.isEmpty()) {
            if (tag.name == skipping && !tag.selfClosing)
                skipDepth += tag.end ? -1 : 1;
            if (skipDepth == 0)
                skipping.clear();
            else if (!tag.end && rawDropped.contains(tag.name))
                i = textStart = rawTextEnd(html, i, tag.name);
            continue;
        }
        tag.name = aliases.value(tag.name, tag.name);
        if (tag.end) {
            writer.end(tag.name);
            continue;
        }
        if (rawDropped.contains(tag.name)) {
            // An iframe's link stays, though what it holds goes.
            if (tag.name == QLatin1String("iframe"))
                writer.start(tag);
            i = textStart = rawTextEnd(html, i, tag.name);
            continue;
        }
        if (droppedWithContent.contains(tag.name)) {
            if (!tag.selfClosing && !voids.contains(tag.name)) {
                skipping = tag.name;
                skipDepth = 1;
            }
            continue;
        }
        writer.start(tag);
    }
    flush(size);
    return cut || writer.full();
}
}

namespace Sanitizer {
QString toRichText(const QString &input, const QUrl &base, const Options &options) {
    Writer writer(base, options);
    const bool cut = readHtml(input, options.maxInputLength, writer);
    QString out = writer.finish();
    if (cut)
        out += QLatin1String("<p>") + QChar(0x2026) + QLatin1String("</p>");
    return out;
}

std::optional<QString> quickPlainText(const QString &html) {
    Words words;
    readHtml(html, maxInputLength, words);
    if (words.unsure())
        return std::nullopt;
    return FeedParser::cleanText(words.take());
}

QString plainText(const QString &html, const QUrl &base) {
    if (const std::optional<QString> text = quickPlainText(html))
        return *text;
    Options options;
    options.imageLabels = false;
    options.imageGaps = true;
    QString text = FeedParser::plainText(toRichText(html, base, options), FeedParser::InlineTags::Join);
    // The breaks in long words, which would split them.
    return text.remove(QChar(0x200B));
}
}
