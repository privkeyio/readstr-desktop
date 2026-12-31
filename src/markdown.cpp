#include "markdown.h"

#include <QHash>
#include <QList>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <algorithm>

#include "feedparser.h"
#include "nip19.h"
#include "sanitizer.h"

namespace {
// Past this much of the HTML Qt writes the sanitizer cuts the rest off, as
// it does any feed's. It is room for maxInputLength of Markdown at up to 64
// times its size. The most verbose Markdown, at about 106 times, is cut at
// about 57% of its HTML here. Room for all of it would still see it cut, by
// the sanitizer's own output cap, and would take about a quarter longer to
// convert and lay out on the GUI thread, so the cut is left where it is.
constexpr qsizetype maxHtmlLength = 8 * 1024 * 1024;

// The dialect the reader shows.
constexpr auto features =
    QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub | QTextDocument::MarkdownNoHTML);

// The part of `markdown` the reader shows, never ending in half of a
// surrogate pair.
QString shownPart(const QString &markdown) {
    QString text = markdown.left(Markdown::maxInputLength);
    if (markdown.size() > Markdown::maxInputLength && text.back().isHighSurrogate())
        text.chop(1);
    return text;
}

bool isBlank(QChar character) { return character == ' ' || character == '\t'; }

// The most characters md4c reads as a link's label.
constexpr qsizetype maxLabelLength = 999;

// Whether `markdown` has what a reference shown as written takes: a code
// span's or fence's marks, the indentation of a code block, a backslash
// before the reference, the "<scheme:" of an autolink, or the "://" of a bare
// one with the reference right after it, where its host would be. True for
// much that is none of them, but never false for one that is, so what it
// turns down needs no parse. Indentation is four columns past any quote or
// list marker, so four spaces in a row or a tab.
bool mayShowReferencesAsWritten(QStringView markdown) {
    if (markdown.contains('`') || markdown.contains('\t') || markdown.contains(QLatin1String("~~~"))
        || markdown.contains(QLatin1String("    ")) || markdown.contains(QLatin1String("\\&"))
        || markdown.contains(QLatin1String("://&")))
        return true;
    for (qsizetype at = markdown.indexOf('<'); at >= 0; at = markdown.indexOf('<', at)) {
        const auto inScheme = [](QChar character) {
            return character.unicode() < 0x80
                   && (character.isLetterOrNumber() || character == '+' || character == '-' || character == '.');
        };
        do
            ++at;
        while (at < markdown.size() && inScheme(markdown.at(at)));
        if (at < markdown.size() && markdown.at(at) == ':')
            return true;
    }
    return false;
}

// Calls `label` with what is between the brackets of each "[label]:" in
// `markdown`: every definition's label, and some that are none.
template <typename Label> void eachDefinitionLabel(QStringView markdown, const Label &label) {
    qsizetype open = -1;
    for (qsizetype i = 0; i < markdown.size(); ++i) {
        const QChar character = markdown.at(i);
        if (character == '\\') {
            ++i;
        } else if (character == '[') {
            open = i;
        } else if (character == ']') {
            if (open >= 0 && i + 1 < markdown.size() && markdown.at(i + 1) == ':')
                label(markdown.mid(open + 1, i - open - 1));
            open = -1;
        }
    }
}

// How many characters a list marker ("-", "*", "+", "1.", "1)") at `at`
// takes, with the space after it, or 0 when there is none.
qsizetype listMarker(QStringView line, qsizetype at) {
    const qsizetype size = line.size();
    qsizetype end = at;
    if (at < size && (line.at(at) == '-' || line.at(at) == '*' || line.at(at) == '+')) {
        end = at + 1;
    } else {
        while (end < size && end - at < 9 && line.at(end).isDigit())
            ++end;
        if (end == at || end >= size || (line.at(end) != '.' && line.at(end) != ')'))
            return 0;
        ++end;
    }
    if (end < size && !isBlank(line.at(end)))
        return 0;
    return end - at + (end < size ? 1 : 0);
}

// A table's delimiter row ("|---|:-:|"): only pipes, dashes, colons, and
// whitespace, with a pipe and a dash. Returns its columns, or 0. The
// whitespace is md4c's, which takes form feeds and vertical tabs between the
// cells as well as blanks, so no row Qt reads as a delimiter goes uncounted.
int delimiterColumns(QStringView rest) {
    bool pipe = false, dash = false;
    for (const QChar character : rest) {
        if (character == '|')
            pipe = true;
        else if (character == '-')
            dash = true;
        else if (character != ':' && !isBlank(character) && character != '\f' && character != '\v')
            return 0;
    }
    if (!pipe || !dash)
        return 0;
    int columns = 0;
    for (const QStringView cell : rest.split('|'))
        columns += cell.contains('-');
    return columns;
}
}

namespace Markdown {
InertDocument::InertDocument(QObject *parent) : QTextDocument(parent) {
    setDocumentLayout(new InertLayout(this));
    // With no QGuiApplication (a headless refresh rendering an article for
    // the filter rules) the default font has no size, and Qt warns at every
    // heading it scales from it.
    QFont font = defaultFont();
    if (font.pointSizeF() <= 0 && font.pixelSize() <= 0) {
        font.setPointSize(12);
        setDefaultFont(font);
    }
}

QVariant InertDocument::loadResource(int, const QUrl &) { return {}; }

QString normalizedLineEndings(const QString &markdown) {
    if (!markdown.contains('\r'))
        return markdown;
    // In this order, so a "\r\n" becomes one line ending rather than two,
    // which would read as a blank line and end every table at its first row.
    return QString(markdown).replace(QLatin1String("\r\n"), QLatin1String("\n")).replace('\r', '\n');
}

bool withinCaps(const QString &input) {
    const QString markdown = normalizedLineEndings(input);
    int listItems = 0, tableRows = 0, columns = 0;
    qint64 tableCells = 0;
    for (const QStringView line : QStringView(markdown).split('\n')) {
        // Quote and list markers open containers, any number to a line.
        qsizetype at = 0;
        for (;;) {
            while (at < line.size() && (isBlank(line.at(at)) || line.at(at) == '>'))
                ++at;
            const qsizetype marker = listMarker(line, at);
            if (!marker)
                break;
            at += marker;
            if (++listItems > maxListItems)
                return false;
        }
        const QStringView rest = line.mid(at).trimmed();
        if (rest.isEmpty()) {
            // A blank line ends a table.
            columns = 0;
            continue;
        }
        // Every delimiter row is taken for a new table's, even inside one,
        // since a table also ends without a blank line when a quote or list
        // opens, and the one after it may be wider. Counting a row of dashes
        // in a table's body as a header and a delimiter is the safe mistake.
        const int delimiter = delimiterColumns(rest);
        if (delimiter) {
            if (delimiter > maxTableColumns)
                return false;
            // The header row above it, and the delimiter row. The widest
            // table so far sets the cells of the rows after it, as the
            // scan cannot tell where one ends.
            columns = std::max(columns, delimiter);
            tableRows += 2;
            tableCells += 2 * delimiter;
        } else if (!columns) {
            continue;
        } else {
            ++tableRows;
            tableCells += columns;
        }
        if (tableRows > maxTableRows || tableCells > maxTableCells)
            return false;
    }
    return true;
}

QString nostrLinkTarget(const QString &href) {
    const QString trimmed = href.trimmed();
    if (!trimmed.startsWith(QLatin1String("nostr:"), Qt::CaseInsensitive))
        return {};
    const QString entity = Nip19::entity(trimmed.mid(6));
    return entity.isEmpty() ? QString() : QStringLiteral("https://njump.me/") + entity;
}

QString toRichText(const QString &markdown, const Sanitizer::Images &images) {
    // Qt writes an empty paragraph for nothing at all.
    if (markdown.trimmed().isEmpty())
        return {};
    const bool cut = markdown.size() > maxInputLength;
    // Once, before both the scan and the parse, so the two count the same
    // lines.
    const QString text = normalizedLineEndings(shownPart(markdown));
    const QString ellipsis = QLatin1String("<p>") + QChar(0x2026) + QLatin1String("</p>");

    if (!withinCaps(text)) {
        // Its lines as they are, through the sanitizer for its long-run
        // breaks like any other text.
        const QString plain = Sanitizer::toRichText(Sanitizer::linesToRichText(text), QUrl());
        return cut && !plain.endsWith(ellipsis) ? plain + ellipsis : plain;
    }

    InertDocument document;
    document.setMarkdown(text, features);
    // Qt's HTML drops a whole run of text with U+FFFC in it, written or by
    // reference, taking it for an object, so the reader and the rules would
    // miss words the search finds. In a run that is no image it is U+FFFD,
    // as the sanitizer shows it in any other article. Each run is rewritten
    // whole, in its own format.
    struct Rewrite {
        int position;
        QString text;
    };
    QList<Rewrite> rewrites;
    for (QTextBlock block = document.begin(); block.isValid(); block = block.next())
        for (auto fragment = block.begin(); !fragment.atEnd(); ++fragment) {
            const QTextFragment part = fragment.fragment();
            QString written = part.text();
            if (!part.charFormat().isImageFormat() && written.contains(QChar::ObjectReplacementCharacter))
                rewrites << Rewrite{part.position(),
                                    written.replace(QChar::ObjectReplacementCharacter, QChar::ReplacementCharacter)};
        }
    // In one edit block: 32,768 runs, each edited on its own, took Qt
    // minutes; together they take milliseconds. With no undo, the text
    // replaced is not kept.
    document.setUndoRedoEnabled(false);
    QTextCursor rewriter(&document);
    rewriter.beginEditBlock();
    for (const Rewrite &rewrite : std::as_const(rewrites)) {
        rewriter.setPosition(rewrite.position);
        rewriter.setPosition(rewrite.position + int(rewrite.text.size()), QTextCursor::KeepAnchor);
        rewriter.insertText(rewrite.text);
    }
    rewriter.endEditBlock();
    // Links to Nostr entities go to their njump.me page; every other link
    // that is not http(s) the sanitizer drops, keeping its text. The changes
    // are collected first, since setting a format splits the fragments
    // being walked.
    struct Relink {
        int position;
        int length;
        QString target;
    };
    QList<Relink> relinks;
    for (QTextBlock block = document.begin(); block.isValid(); block = block.next())
        for (auto fragment = block.begin(); !fragment.atEnd(); ++fragment) {
            const QTextFragment part = fragment.fragment();
            const QTextCharFormat format = part.charFormat();
            if (!format.isAnchor())
                continue;
            const QString target = nostrLinkTarget(format.anchorHref());
            if (!target.isEmpty())
                relinks << Relink{part.position(), part.length(), target};
        }
    for (const Relink &relink : std::as_const(relinks)) {
        QTextCursor cursor(&document);
        cursor.setPosition(relink.position);
        cursor.setPosition(relink.position + relink.length, QTextCursor::KeepAnchor);
        QTextCharFormat format;
        format.setAnchorHref(relink.target);
        cursor.mergeCharFormat(format);
    }

    Sanitizer::Options options;
    options.maxInputLength = maxHtmlLength;
    options.qtStyles = true;
    options.images = images;
    // The line breaks Qt writes between its tags are no part of the text.
    const QString html = Sanitizer::toRichText(document.toHtml(), QUrl(), options).trimmed();
    // The sanitizer ends in the same ellipsis when it cut the HTML short.
    return cut && !html.endsWith(ellipsis) ? html + ellipsis : html;
}

QString withLiteralReferences(const QString &input, const std::function<bool(qsizetype)> &mayParse) {
    const QString markdown = shownPart(input);
    if (!markdown.contains('&'))
        return markdown;
    // Past the caps the reader shows the Markdown's lines as they are.
    const bool plain = !withinCaps(markdown);
    if (!plain && !mayShowReferencesAsWritten(markdown))
        return markdown;
    // Qt's own parser says which references it leaves as written: each is
    // numbered, as a reference to a private-use character of its own, and
    // those spelled out in the document, and not decoded there, are the
    // literal ones. The text can spell a mark out itself, but not decode
    // one: its own characters of that plane are moved to the next one,
    // private use as well, in the copy parsed, each still one character of a
    // label, and its references to them are numbered too. The shortest
    // reference is 4 characters, so half the plane is enough. A mark is never
    // shorter than its reference, 10 characters at most, so no label too long
    // for md4c is short enough in the copy.
    constexpr uint firstMark = 0xF0000, firstSharedMark = 0xF8000, lastMark = 0xFFFFF;
    static_assert(maxInputLength / 4 <= firstSharedMark - firstMark, "each reference has a five-digit mark");
    uint count = 0;
    QString unmarked = markdown;
    for (qsizetype i = 0; i + 1 < unmarked.size(); ++i)
        if (unmarked.at(i).unicode() >= 0xDB80 && unmarked.at(i).unicode() <= 0xDBBF
            && unmarked.at(i + 1).isLowSurrogate())
            unmarked[i] = QChar(unmarked.at(i).unicode() + 0x40);
    // A label must still match its definition in the copy. So references that
    // a definition's label holds have marks of the other half, the same one
    // wherever the same reference is, and after it their number, as the case
    // of the letters of an entity there is none of: labels match in any case,
    // and Qt shows it as written wherever it is. A label these would take
    // past md4c's limit gives its references none, and no link in the copy
    // matches it. Nor may one near or past that limit, counted here in
    // QChars, or one that matches only by a spelling decodeEntity() does not
    // know, as [&LT;] does [&lt;].
    constexpr int numberBits = 15;
    static_assert(maxInputLength / 4 <= 1 << numberBits, "each reference has a number in letters");
    constexpr qsizetype sharedLength = 9 + numberBits + 2;
    QHash<QString, uint> shared;
    if (!plain)
        eachDefinitionLabel(unmarked, [&](QStringView label) {
            QStringList references;
            qsizetype length = label.size();
            FeedParser::replaceReferences(label.toString(), [&](const QString &reference) {
                references << reference.toLower();
                length += sharedLength - reference.size();
                return reference;
            });
            if (length > maxLabelLength)
                return;
            for (const QString &reference : std::as_const(references))
                if (!shared.contains(reference))
                    shared.insert(reference, firstSharedMark + uint(shared.size()));
        });
    // The references replaced by a stand-in of as many characters, the mark's
    // own among them, rather than by a reference to the mark. A stand-in
    // starts with "&" too, as md4c counts a backslash and the punctuation
    // after it as one character.
    QList<bool> sameLength;
    const auto markedCopy = [&] {
        count = 0;
        return FeedParser::replaceReferences(unmarked, [&](const QString &reference) {
            const char32_t mark = firstMark + count++;
            if (sameLength.value(mark - firstMark))
                return '&' + QString::fromUcs4(&mark, 1) + QString(reference.size() - 2, 'a');
            if (const uint same = shared.isEmpty() ? 0 : shared.value(reference.toLower())) {
                QString number(numberBits, 'a');
                for (int bit = 0; bit < numberBits; ++bit)
                    if ((mark - firstMark) >> bit & 1)
                        number[bit] = 'A';
                return QStringLiteral("&#x%1;&%2;").arg(same, 5, 16).arg(number);
            }
            return QStringLiteral("&#x%1;").arg(uint(mark), reference.size() > 9 ? 6 : 5, 16, QLatin1Char('0'));
        });
    };
    QString marked = markedCopy();
    if (!count)
        return markdown;
    // Notes the reference `mark` is for, given the text after the mark.
    const auto note = [&count](uint mark, QStringView after, QList<bool> &found) {
        if (mark < firstMark || mark > lastMark)
            return;
        uint number = mark - firstMark;
        if (mark >= firstSharedMark) {
            // Qt puts one between the two in an image's description.
            if (after.startsWith(QChar::ObjectReplacementCharacter))
                after = after.mid(1);
            if (after.size() < numberBits + 2 || after.at(0) != '&' || after.at(numberBits + 1) != ';')
                return;
            number = 0;
            for (int bit = 0; bit < numberBits; ++bit) {
                const QChar letter = after.at(bit + 1);
                if (letter != 'a' && letter != 'A')
                    return;
                number |= uint(letter == 'A') << bit;
            }
        }
        if (number < count)
            found[number] = true;
    };
    const auto findMarks = [&note](QStringView text, QList<bool> &found) {
        const QLatin1String opener("&#x");
        for (qsizetype at = text.indexOf(opener); at >= 0; at = text.indexOf(opener, at + 1)) {
            const qsizetype digits = text.mid(at + 3).startsWith('0') ? 6 : 5;
            bool ok = false;
            const uint mark = text.mid(at + 3, digits).toUInt(&ok, 16);
            const QStringView after = text.mid(at + 3 + digits);
            if (ok && after.startsWith(';'))
                note(mark, after.mid(1), found);
        }
    };
    // A mark can be longer than its reference, though, and a definition,
    // "[label]: address", whose label it takes past md4c's limit would show
    // as text in the copy. So the references in any label that long, as far
    // as this scan can tell, first keep their length. Nothing shows those in
    // a definition; those that do show are in none, and get their marks for
    // a second parse.
    bool resized = false;
    if (!plain) {
        sameLength.resize(count);
        eachDefinitionLabel(marked, [&](QStringView label) {
            if (label.size() > maxLabelLength)
                findMarks(label, sameLength);
        });
        resized = sameLength.contains(true);
        if (mayParse && !mayParse(marked.size() * (resized ? 2 : 1)))
            return input;
    }
    QList<bool> literal(count, plain), decoded(count, false);
    const auto parse = [&] {
        InertDocument document;
        document.setMarkdown(normalizedLineEndings(marked), features);
        const auto find = [&](const QString &shown) {
            for (qsizetype i = 0; i + 1 < shown.size(); ++i)
                if (shown.at(i).isHighSurrogate() && shown.at(i + 1).isLowSurrogate())
                    note(QChar::surrogateToUcs4(shown.at(i), shown.at(i + 1)), QStringView(shown).mid(i + 2), decoded);
            findMarks(shown, literal);
        };
        find(document.toPlainText());
        // An image's description is no part of the document's text.
        for (const QTextFormat &format : document.allFormats())
            if (format.isImageFormat())
                find(format.stringProperty(QTextFormat::ImageAltText));
    };
    if (resized)
        marked = markedCopy();
    if (!plain)
        parse();
    if (resized) {
        bool shows = false;
        for (uint i = 0; i < count; ++i)
            if (sameLength.at(i) && decoded.at(i)) {
                sameLength[i] = false;
                shows = true;
            }
        if (shows) {
            literal.fill(false);
            decoded.fill(false);
            marked = markedCopy();
            parse();
        }
    }
    uint index = 0;
    return FeedParser::replaceReferences(markdown, [&](const QString &reference) {
        const bool written = literal.at(index) && !decoded.at(index);
        ++index;
        return written ? QLatin1String("&amp;") + QStringView(reference).mid(1) : reference;
    });
}

QString start(const QString &markdown, qsizetype length) {
    if (markdown.size() <= length)
        return markdown;
    QString text = markdown.left(length);
    if (text.back().isHighSurrogate())
        text.chop(1);
    // The last space, unless most of the text would go with it, as it would
    // in a script written without any.
    for (qsizetype i = text.size() - 1; i > text.size() / 2; --i)
        if (text.at(i).isSpace()) {
            text.truncate(i);
            break;
        }
    // A definition, "[label]: address", whose title is cut short.
    const qsizetype line = text.lastIndexOf('\n') + 1;
    if (QStringView(text).mid(line).trimmed().startsWith('[') && text.indexOf(QLatin1String("]:"), line) >= 0)
        text.truncate(line);
    const qsizetype target = text.lastIndexOf(QLatin1String("]("));
    if (target < 0 || text.indexOf(QLatin1String("\n\n"), target) >= 0)
        return text;
    // Closed, or no link at all, as words follow its address, it is kept.
    const bool angled = target + 2 < text.size() && text.at(target + 2) == '<';
    int depth = 1;
    QChar quote;
    for (qsizetype i = target + 2; i < text.size(); ++i) {
        const QChar character = text.at(i);
        const bool afterSpace = i > target + 2 && text.at(i - 1).isSpace();
        if (!quote.isNull()) {
            if (character == quote)
                quote = QChar();
        } else if (afterSpace && (character == '"' || character == '\'')) {
            quote = character;
        } else if (character == ')' && --depth == 0) {
            return text;
        } else if (character == '(') {
            ++depth;
        } else if (afterSpace && !angled && !character.isSpace()) {
            return text;
        }
        // An escaped character closes and opens nothing.
        if (character == '\\' && i + 1 < text.size() && text.at(i + 1).unicode() < 128
            && (text.at(i + 1).isPunct() || text.at(i + 1).isSymbol()))
            ++i;
    }
    // Back to the bracket that opens it, an image it is around included.
    qsizetype open = target;
    for (depth = 1; open > 0 && depth > 0;) {
        --open;
        depth += text.at(open) == ']' ? 1 : text.at(open) == '[' ? -1 : 0;
    }
    while (open > 0 && (text.at(open - 1) == '!' || text.at(open - 1) == '['))
        --open;
    text.truncate(open);
    return text;
}

QString plainText(const QString &markdown) {
    QString text = FeedParser::plainText(toRichText(markdown), FeedParser::InlineTags::Join);
    text.remove(QChar(0x200B));
    return text;
}
}
