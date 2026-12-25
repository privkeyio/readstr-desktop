#pragma once

#include <QHash>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <optional>

// Turns a feed's untrusted HTML into the small subset of HTML that Qt's rich
// text shows, and nothing else: p, br, h1-h6, ul, ol, li, blockquote, pre,
// code, em, i, strong, b, s, sup, sub, a (href only, http and https only,
// made absolute against the article's URL), table, tr, td, th, dl, dt, dd,
// and hr. Script, style, object, embed, form, svg, math, and the like go with
// everything in them; an iframe goes too but leaves a link to its http(s)
// source, "[embed: title (host)]"; any other tag goes but keeps its text; every
// attribute but a's href goes, so no style, class, or event handler survives.
// A few tags Qt lacks are spelled as the nearest one it has: del and strike
// as s, kbd, samp, and tt as code, a figcaption as an italic paragraph, a
// summary as a bold one, and a ruby annotation as its text in parentheses.
//
// It never emits a remote <img>: Qt's rich text fetches image sources over
// the network as it lays the text out, which would let any feed track who
// reads it. An image becomes a text link, "[image: alt]", to its http(s)
// source, unless the caller has fetched that source itself and hands over
// its local copy (Options::images), which is shown instead, as wide as it is
// up to the text's width. An image's source is its srcset's (or a lazy
// loader's data-srcset's) candidate nearest imageWidth pixels wide, else its
// data-src, which lazy loaders swap in for a placeholder src, else its src.
//
// Qt's layout, not just this pass, must stay fast on hostile markup: tables
// never nest (an inner one is shown flat) and keep at most 1000 rows of 32
// cells, at most maxIndentDepth blocks indent at once, links longer than
// 8 KiB are dropped, and text gets a zero-width space after 80 characters
// without a break opportunity, and in a pre after 80 blanks in a row.
//
// One pass over the input, with a bounded nesting stack, so hostile markup
// stays linear. Input past maxInputLength is cut off first, and output stops
// once past maxOutputLength, ending in an ellipsis either way.
namespace Sanitizer {
inline constexpr qsizetype maxInputLength = 512 * 1024;
inline constexpr qsizetype maxOutputLength = 1024 * 1024;
// The tags open at once. One Qt has closed before its end tag, an unclosed
// <p> once the next one starts, takes no place another needs.
inline constexpr int maxDepth = 64;
// The fewest start tags that open more than maxDepth: a caption's or
// summary's opens two.
inline constexpr int minTagsPastDepth = maxDepth / 2 + 1;
// Qt narrows the column by every indenting block (blockquote, ul, ol, dd)
// around the text, and once it is a character or two wide, painting takes
// time quadratic in the text (24 levels of dd over 48K characters took most
// of a second, 32 over 480K never finished). Past this many, an indenting
// block's content stays but the block does not.
inline constexpr int maxIndentDepth = 8;
// The width an image is fetched for: at least the reader's widest column at
// twice the pixels.
inline constexpr int imageWidth = 1600;

// An image the caller fetched and keeps on this machine.
struct LocalImage {
    // A file: URL without a host; anything else is not shown.
    QUrl file;
    // Its width in pixels, at most the text's width when shown; 0 if unknown.
    int width = 0;
    // The pixels it takes of the caller's budget; not used here.
    qint64 pixels = 0;
};

struct Images {
    // By each image's source, fully encoded and without its fragment: the
    // local copy shown in its place.
    const QHash<QString, LocalImage> *local = nullptr;
    // Filled with each image's source, fully encoded and without its
    // fragment, in order and without repeats, for the caller to fetch.
    QStringList *found = nullptr;
};

struct Options {
    // Input past this is cut off first.
    qsizetype maxInputLength = Sanitizer::maxInputLength;
    // The input is QTextDocument::toHtml()'s, which spells emphasis, code,
    // and strikethrough as a span's style and a quote as a paragraph's
    // margins: those few styles become em, strong, code, s, and blockquote.
    // Every other style still goes.
    bool qtStyles = false;
    // Off for the search index: an image becomes its description alone, not
    // the "[image: description]" label, whose word (in the window's language)
    // would otherwise match every article with an image.
    bool imageLabels = true;
    // With imageLabels off: an image or embed is a gap between words alone,
    // without its description, where the reader shows its label.
    bool imageGaps = false;
    // With imageLabels off: an image or embed without a description is a gap
    // between words, for a list's preview.
    bool undescribedGaps = false;
    Images images;
};

QString toRichText(const QString &html, const QUrl &base, const Options &options = {});
// The words toRichText() shows, joined and parted as it shows them, but with
// no label or description for an image or embed, only a gap: for a saved
// view, which reads every article it passes. Ordinary markup is read by
// quickPlainText(), and the rest, several times slower, by toRichText().
QString plainText(const QString &html, const QUrl &base);
// The same, or nothing where two words have only a tag between them that may
// or may not part them, such as `cry</li>pto` outside a list.
std::optional<QString> quickPlainText(const QString &html);
// Plain text (a summary) as rich text: escaped, in one paragraph, without
// the direction overrides and embeddings, and with a zero-width space in a
// long run, as toRichText() puts one.
QString plainToRichText(const QString &text);
// Plain text with line breaks as rich text: the same, a paragraph per run
// of text between blank lines and its single line breaks kept.
QString linesToRichText(const QString &text);
// The URL `href` points at, made absolute against `base`, if it is http(s)
// with a host; an empty URL otherwise.
QUrl webUrl(const QString &href, const QUrl &base);
}
