#include "library/EmbeddedMetadata.h"

#include "library/TagNames.h"
#include "sources/CameraRaw.h"
#include "sources/CaptureScanner.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QSet>
#include <QTimeZone>
#include <QXmlStreamReader>
#include <QtEndian>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fcntl.h>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace EmbeddedMetadata {
namespace {

constexpr QLatin1StringView kRdf("http://www.w3.org/1999/02/22-rdf-syntax-ns#");
constexpr QLatin1StringView kDc("http://purl.org/dc/elements/1.1/");
constexpr QLatin1StringView kXmp("http://ns.adobe.com/xap/1.0/");
constexpr QLatin1StringView kLightroom("http://ns.adobe.com/lightroom/1.0/");
constexpr QLatin1StringView kDigiKam("http://www.digikam.org/ns/1.0/");
constexpr QLatin1StringView kXmlNamespace("http://www.w3.org/XML/1998/namespace");

// Markers, chunks and IFD entries a walker looks at before giving up.
constexpr int kMaximumSegments = 4096;
constexpr int kMaximumIfdEntries = 1000;
constexpr int kMaximumResources = 1000;
// qUncompress grows its output until the stream ends, whatever size the
// header claims, and deflate expands at most about 1032 to 1. A compressed
// packet is therefore refused above 32 KiB, which holds well over 100 KiB of
// real XMP and bounds a zlib bomb to about 33 MiB before it is thrown away.
// Capping the output itself would need zlib's own streaming API, a library
// Omaroll does not link; bounded memory is what matters here.
constexpr qsizetype kMaximumCompressedPacket = 32 * 1024;
constexpr qsizetype kMaximumExifText = 256;
constexpr int kMaximumBoxes = 128;
constexpr int kMaximumEbmlElements = 256;
// All the bytes readFile may read from one file.
constexpr qint64 kFileReadBudget = 3 * kMaximumPacketBytes + 256 * 1024;

const QByteArray kJpegExifPrefix = QByteArrayLiteral("Exif\0\0");
const QByteArray kJpegXmpPrefix = QByteArrayLiteral("http://ns.adobe.com/xap/1.0/\0");
const QByteArray kPhotoshopPrefix = QByteArrayLiteral("Photoshop 3.0\0");
const QByteArray kPngSignature = QByteArrayLiteral("\x89PNG\r\n\x1a\n");

// Random access to the start of a file. A read returns fewer bytes than asked
// at the end of the data, and nothing for a negative or overlong request.
class Source {
public:
  virtual ~Source() = default;
  virtual qint64 size() const = 0;
  virtual QByteArray read(qint64 offset, qint64 length) = 0;
  // Exactly |length| bytes or nothing.
  QByteArray readExactly(qint64 offset, qint64 length) {
    QByteArray bytes = read(offset, length);
    return bytes.size() == length ? bytes : QByteArray();
  }
};

class BytesSource final : public Source {
public:
  explicit BytesSource(const QByteArray& bytes) : m_bytes(bytes) {}
  qint64 size() const override { return m_bytes.size(); }
  QByteArray read(qint64 offset, qint64 length) override {
    if (offset < 0 || length <= 0 || offset >= m_bytes.size()) return {};
    return m_bytes.mid(offset, qMin<qint64>(length, m_bytes.size() - offset));
  }

private:
  const QByteArray& m_bytes;
};

class FileSource final : public Source {
public:
  explicit FileSource(QFile& file) : m_file(file), m_size(file.size()) {}
  qint64 size() const override { return m_size; }
  QByteArray read(qint64 offset, qint64 length) override {
    if (offset < 0 || length <= 0 || length > m_budget || !m_file.seek(offset)) return {};
    QByteArray bytes = m_file.read(length);
    m_budget -= bytes.size();
    return bytes;
  }

private:
  QFile& m_file;
  qint64 m_size = 0;
  qint64 m_budget = kFileReadBudget;
};

class FdSource final : public Source {
public:
  FdSource(int fd, qint64 totalSize) : m_fd(fd), m_size(totalSize) {}
  qint64 size() const override { return m_size; }
  QByteArray read(qint64 offset, qint64 length) override {
    if (offset < 0 || length <= 0 || offset >= m_size || length > m_budget) return {};
    const qint64 want = qMin<qint64>(length, m_size - offset);
    QByteArray buffer(static_cast<qsizetype>(want), Qt::Uninitialized);
    qint64 total = 0;
    while (total < want) {
      const ssize_t got = ::pread(m_fd, buffer.data() + total,
                                  static_cast<size_t>(want - total), offset + total);
      if (got <= 0) break;
      total += got;
    }
    buffer.truncate(static_cast<qsizetype>(total));
    m_budget -= total;
    return buffer;
  }

private:
  int m_fd = -1;
  qint64 m_size = 0;
  qint64 m_budget = kFileReadBudget;
};

// Callers check the bounds first; these check again, so no read can pass them.
quint16 be16(const QByteArray& bytes, qsizetype at) {
  return at >= 0 && at + 2 <= bytes.size() ? qFromBigEndian<quint16>(bytes.constData() + at) : 0;
}
quint32 be32(const QByteArray& bytes, qsizetype at) {
  return at >= 0 && at + 4 <= bytes.size() ? qFromBigEndian<quint32>(bytes.constData() + at) : 0;
}
quint64 be64(const QByteArray& bytes, qsizetype at) {
  return at >= 0 && at + 8 <= bytes.size() ? qFromBigEndian<quint64>(bytes.constData() + at) : 0;
}
quint32 le32(const QByteArray& bytes, qsizetype at) {
  return at >= 0 && at + 4 <= bytes.size() ? qFromLittleEndian<quint32>(bytes.constData() + at) : 0;
}

// Photoshop image resources: "8BIM", a 2-byte id, a Pascal name padded to an
// even length, a 4-byte size and the data, padded to even. 0x0404 is IPTC.
QByteArray iptcResource(const QByteArray& resources) {
  qint64 at = 0;
  const qint64 size = resources.size();
  for (int count = 0; count < kMaximumResources && at + 12 <= size; ++count) {
    if (resources.mid(at, 4) != "8BIM") break;
    const quint16 id = be16(resources, at + 4);
    qint64 name = 1 + quint8(resources.at(at + 6));
    name += name & 1;
    const qint64 sizeAt = at + 6 + name;
    if (sizeAt + 4 > size) break;
    const qint64 length = be32(resources, sizeAt);
    const qint64 data = sizeAt + 4;
    if (length > size - data) break;
    if (id == 0x0404) return resources.mid(data, length);
    at = data + length + (length & 1);
  }
  return {};
}

Packets jpegWalk(Source& source) {
  Packets found;
  if (source.readExactly(0, 2) != QByteArrayLiteral("\xFF\xD8")) return found;
  qint64 at = 2;
  for (int count = 0; count < kMaximumSegments; ++count) {
    const QByteArray header = source.read(at, 4);
    if (header.size() < 2 || quint8(header.at(0)) != 0xFF) break;
    const quint8 marker = quint8(header.at(1));
    if (marker == 0xFF) { // fill byte
      ++at;
      continue;
    }
    if (marker == 0xD9 || marker == 0xDA) break;
    if (marker == 0x01 || marker == 0xD8 || (marker >= 0xD0 && marker <= 0xD7)) {
      at += 2;
      continue;
    }
    if (header.size() < 4) break;
    const quint16 length = be16(header, 2);
    if (length < 2) break;
    const qint64 dataLength = length - 2;
    if (marker == 0xE1 && found.xmp.isEmpty()) {
      const QByteArray data = source.readExactly(at + 4, dataLength);
      if (data.isEmpty() && dataLength > 0) break;
      if (data.startsWith(kJpegXmpPrefix)) found.xmp = data.mid(kJpegXmpPrefix.size());
    } else if (marker == 0xED && found.iptc.isEmpty()) {
      const QByteArray data = source.readExactly(at + 4, dataLength);
      if (data.isEmpty() && dataLength > 0) break;
      if (data.startsWith(kPhotoshopPrefix)) found.iptc = iptcResource(data.mid(kPhotoshopPrefix.size()));
    }
    at += 2 + length;
  }
  return found;
}

// zlib data inflated with a bound on what it may expand to.
QByteArray inflated(const QByteArray& compressed) {
  if (compressed.isEmpty() || compressed.size() > kMaximumCompressedPacket) return {};
  QByteArray framed(4, '\0');
  qToBigEndian<quint32>(quint32(kMaximumPacketBytes), framed.data());
  framed += compressed;
  const QByteArray out = qUncompress(framed);
  return out.size() > kMaximumPacketBytes ? QByteArray() : out;
}

// The XMP in an iTXt chunk's data, or nothing when it holds something else.
QByteArray itxtXmp(const QByteArray& data) {
  static const QByteArray keyword = QByteArrayLiteral("XML:com.adobe.xmp");
  if (!data.startsWith(keyword) || data.size() < keyword.size() + 3 || data.at(keyword.size()) != '\0')
    return {};
  qsizetype at = keyword.size() + 1;
  const char compressed = data.at(at);
  const char method = data.at(at + 1);
  at += 2;
  for (int field = 0; field < 2; ++field) { // language, translated keyword
    const qsizetype end = data.indexOf('\0', at);
    if (end < 0) return {};
    at = end + 1;
  }
  const QByteArray text = data.mid(at);
  if (compressed == 0) return text;
  if (compressed == 1 && method == 0) return inflated(text);
  return {};
}

Packets pngWalk(Source& source) {
  Packets found;
  if (source.readExactly(0, 8) != kPngSignature) return found;
  qint64 at = 8;
  for (int count = 0; count < kMaximumSegments; ++count) {
    const QByteArray header = source.readExactly(at, 8);
    if (header.isEmpty()) break;
    const qint64 length = be32(header, 0);
    if (length > 0x7FFFFFFF) break;
    const QByteArray type = header.mid(4, 4);
    if (type == "IEND") break;
    if (type == "iTXt" && length <= kMaximumPacketBytes + 1024) {
      // Only the keyword first, so other text chunks are not read whole.
      const QByteArray start = source.read(at + 8, qMin<qint64>(length, 18));
      if (start.size() == qMin<qint64>(length, 18) && start == QByteArrayLiteral("XML:com.adobe.xmp\0").left(start.size())) {
        const QByteArray data = source.readExactly(at + 8, length);
        if (data.isEmpty()) break;
        found.xmp = itxtXmp(data);
        if (!found.xmp.isEmpty()) break;
      }
    }
    at += 12 + length;
  }
  return found;
}

Packets webpWalk(Source& source) {
  Packets found;
  const QByteArray header = source.readExactly(0, 12);
  if (header.isEmpty() || !header.startsWith("RIFF") || header.mid(8, 4) != "WEBP") return found;
  qint64 at = 12;
  for (int count = 0; count < kMaximumSegments; ++count) {
    const QByteArray chunk = source.readExactly(at, 8);
    if (chunk.isEmpty()) break;
    const qint64 length = le32(chunk, 4);
    if (chunk.startsWith("XMP ")) {
      if (length <= kMaximumPacketBytes) found.xmp = source.readExactly(at + 8, length);
      break;
    }
    at += 8 + length + (length & 1);
  }
  return found;
}

bool tiffMagic(const QByteArray& head) {
  if (head.size() < 8) return false;
  const QByteArray magic = head.left(4);
  return magic == QByteArrayLiteral("II*\0") || magic == QByteArrayLiteral("MM\0*") ||
         magic == "IIRO" || magic == "IIRS" || magic == QByteArrayLiteral("IIU\0") ||
         magic == "MMOR";
}

Packets tiffWalk(Source& source) {
  Packets found;
  const QByteArray header = source.readExactly(0, 8);
  if (!tiffMagic(header)) return found;
  const bool big = header.startsWith("MM");
  const auto u16 = [big](const QByteArray& bytes, qsizetype at) {
    return big ? qFromBigEndian<quint16>(bytes.constData() + at)
               : qFromLittleEndian<quint16>(bytes.constData() + at);
  };
  const auto u32 = [big](const QByteArray& bytes, qsizetype at) {
    return big ? qFromBigEndian<quint32>(bytes.constData() + at)
               : qFromLittleEndian<quint32>(bytes.constData() + at);
  };
  const qint64 first = u32(header, 4);
  const QByteArray countBytes = source.readExactly(first, 2);
  if (first < 8 || countBytes.isEmpty()) return found;
  const int count = u16(countBytes, 0);
  if (count <= 0 || count > kMaximumIfdEntries) return found;
  const QByteArray table = source.readExactly(first + 2, qint64(count) * 12);
  if (table.isEmpty()) return found;
  for (int index = 0; index < count; ++index) {
    const qsizetype at = qsizetype(index) * 12;
    const quint16 tag = u16(table, at);
    if (tag != 700 && tag != 33723) continue;
    QByteArray& target = tag == 700 ? found.xmp : found.iptc;
    if (!target.isEmpty()) continue;
    const quint16 type = u16(table, at + 2);
    // BYTE, ASCII and UNDEFINED are a byte each; Photoshop writes IPTC as LONG.
    int unit = 0;
    if (type == 1 || type == 7 || (tag == 700 && type == 2)) unit = 1;
    else if (tag == 33723 && type == 4) unit = 4;
    if (unit == 0) continue;
    const quint64 length = quint64(u32(table, at + 4)) * quint64(unit);
    if (length == 0 || length > quint64(kMaximumPacketBytes)) continue;
    target = length <= 4 ? table.mid(at + 8, qsizetype(length))
                         : source.readExactly(u32(table, at + 8), qint64(length));
  }
  return found;
}

Packets sniffAndWalk(Source& source) {
  const QByteArray head = source.read(0, 16);
  if (head.startsWith(QByteArrayLiteral("\xFF\xD8\xFF"))) return jpegWalk(source);
  if (head.startsWith(kPngSignature)) return pngWalk(source);
  if (head.size() >= 12 && head.startsWith("RIFF") && head.mid(8, 4) == "WEBP") return webpWalk(source);
  if (tiffMagic(head)) return tiffWalk(source);
  return {};
}

bool startsWithDarktable(const QString& keyword, QChar separator) {
  return keyword.section(separator, 0, 0).trimmed().compare(u"darktable", Qt::CaseInsensitive) == 0;
}

// Keeps a keyword once ignoring case, up to the per-file limit.
class KeywordList {
public:
  void add(const QString& name) {
    if (name.isEmpty() || m_names.size() >= kMaximumKeywords) return;
    const QString key = TagNames::folded(name);
    if (m_seen.contains(key)) return;
    m_seen.insert(key);
    m_names.append(name);
  }
  [[nodiscard]] QStringList names() const { return m_names; }

private:
  QStringList m_names;
  QSet<QString> m_seen;
};

// Raw text over the limit is skipped rather than cut, since a cut keyword
// would be a tag nobody wrote.
bool tooLong(const QString& raw) { return raw.size() > kMaximumKeywordLength; }

QStringList xmpKeywords(const QStringList& hierarchical, const QStringList& tagsList, const QStringList& flat) {
  KeywordList keywords;
  QSet<QString> segments;
  const auto nested = [&](const QString& name) {
    for (const QString& segment : name.split(QLatin1Char('/'))) segments.insert(TagNames::folded(segment));
    keywords.add(name);
  };
  // "A|B|C". A slash inside a segment nests too, as it would typed as a tag.
  for (const QString& item : hierarchical) {
    const QString raw = item.trimmed();
    if (tooLong(raw) || startsWithDarktable(raw, QLatin1Char('|'))) continue;
    const QString name = TagNames::normalized(QString(raw).replace(QLatin1Char('|'), QLatin1Char('/')));
    if (!name.isEmpty()) nested(name);
  }
  for (const QString& item : tagsList) {
    const QString raw = item.trimmed();
    if (tooLong(raw) || startsWithDarktable(raw, QLatin1Char('/'))) continue;
    const QString name = TagNames::normalized(raw);
    if (!name.isEmpty()) nested(name);
  }
  for (const QString& item : flat) {
    const QString raw = item.trimmed();
    if (tooLong(raw) || startsWithDarktable(raw, QLatin1Char('|')) || startsWithDarktable(raw, QLatin1Char('/')))
      continue;
    const QString name = TagNames::normalized(raw);
    if (!name.isEmpty() && !segments.contains(TagNames::folded(name))) keywords.add(name);
  }
  return keywords.names();
}

int ratingFrom(const QString& text) {
  bool ok = false;
  const double value = text.trimmed().toDouble(&ok);
  if (!ok || !std::isfinite(value)) return 0;
  const double rounded = std::round(value);
  return rounded >= 1 && rounded <= 5 ? int(rounded) : 0;
}

QString descriptionFrom(const QString& text) { return text.trimmed().left(kMaximumDescriptionLength); }

// Well-formed UTF-8: no stray continuation bytes, overlong forms, surrogates
// or code points past U+10FFFF. (QStringDecoder replaces such bytes without
// reporting an error.)
bool validUtf8(const QByteArray& bytes) {
  const qsizetype size = bytes.size();
  for (qsizetype at = 0; at < size;) {
    const quint8 lead = quint8(bytes.at(at));
    if (lead < 0x80) {
      ++at;
      continue;
    }
    // Continuation bytes after the lead, and the smallest code point that
    // needs that many.
    const int extra = (lead & 0xE0) == 0xC0 ? 1 : (lead & 0xF0) == 0xE0 ? 2 : (lead & 0xF8) == 0xF0 ? 3 : 0;
    if (extra == 0) return false;
    const quint32 minimum = extra == 1 ? 0x80 : extra == 2 ? 0x800 : 0x10000;
    quint32 point = lead & (0x7F >> (extra + 1));
    if (extra > size - 1 - at) return false;
    for (int index = 1; index <= extra; ++index) {
      const quint8 next = quint8(bytes.at(at + index));
      if ((next & 0xC0) != 0x80) return false;
      point = point << 6 | (next & 0x3F);
    }
    if (point < minimum || point > 0x10FFFF || (point >= 0xD800 && point <= 0xDFFF)) return false;
    at += 1 + extra;
  }
  return true;
}

} // namespace

Fields parseXmp(const QByteArray& packet) {
  if (packet.isEmpty() || packet.size() > kMaximumPacketBytes) return {};
  // Padding before the packet (an XML declaration must come first) and NULs
  // some writers leave after it.
  qsizetype start = 0;
  while (start < packet.size() && (packet.at(start) == '\0' || std::isspace(quint8(packet.at(start))))) ++start;
  QXmlStreamReader xml(packet.mid(start));

  enum class Property { None, Subject, Hierarchical, TagsList, Rating, Description };
  Property current = Property::None;
  int depth = 0;
  int propertyDepth = 0;
  int itemDepth = 0;
  bool sawItem = false;
  bool sawRdf = false;
  bool closed = false;
  QString text;
  QString language;
  QStringList subjects, hierarchical, tagsList;
  std::vector<std::pair<QString, QString>> descriptions; // language, text
  QString ratingText;
  bool hasRating = false;

  const auto push = [&](const QString& value, const QString& lang) {
    switch (current) {
    case Property::Subject: subjects.append(value); break;
    case Property::Hierarchical: hierarchical.append(value); break;
    case Property::TagsList: tagsList.append(value); break;
    case Property::Rating:
      if (!hasRating) {
        ratingText = value;
        hasRating = true;
      }
      break;
    case Property::Description: descriptions.emplace_back(lang, value); break;
    case Property::None: break;
    }
  };

  while (!closed && !xml.atEnd()) {
    switch (xml.readNext()) {
    case QXmlStreamReader::DTD:
    case QXmlStreamReader::EntityReference:
      return {};
    case QXmlStreamReader::StartElement: {
      if (++depth > kMaximumXmlDepth) return {};
      const QStringView ns = xml.namespaceUri();
      const QStringView name = xml.name();
      if (ns == kRdf && name == u"RDF") sawRdf = true;
      const QXmlStreamAttributes attributes = xml.attributes();
      if (current == Property::None) {
        // Simple properties written as attributes of rdf:Description.
        for (const QXmlStreamAttribute& attribute : attributes) {
          if (attribute.namespaceUri() == kXmp && attribute.name() == u"Rating" && !hasRating) {
            ratingText = attribute.value().toString();
            hasRating = true;
          } else if (attribute.namespaceUri() == kDc && attribute.name() == u"description") {
            descriptions.emplace_back(QString(), attribute.value().toString());
          }
        }
        Property kind = Property::None;
        if (ns == kDc && name == u"subject") kind = Property::Subject;
        else if (ns == kDc && name == u"description") kind = Property::Description;
        else if (ns == kLightroom && name == u"hierarchicalSubject") kind = Property::Hierarchical;
        else if (ns == kDigiKam && name == u"TagsList") kind = Property::TagsList;
        else if (ns == kXmp && name == u"Rating") kind = Property::Rating;
        if (kind != Property::None) {
          current = kind;
          propertyDepth = depth;
          sawItem = false;
          text.clear();
        }
      } else if (itemDepth == 0 && ns == kRdf && name == u"li") {
        itemDepth = depth;
        sawItem = true;
        text.clear();
        language.clear();
        for (const QXmlStreamAttribute& attribute : attributes) {
          if (attribute.name() == u"lang" &&
              (attribute.namespaceUri() == kXmlNamespace || attribute.qualifiedName() == u"xml:lang")) {
            language = attribute.value().toString();
          }
        }
      }
      break;
    }
    case QXmlStreamReader::Characters:
      if (current != Property::None && (depth == itemDepth || (itemDepth == 0 && depth == propertyDepth)))
        text += xml.text();
      break;
    case QXmlStreamReader::EndElement:
      if (itemDepth != 0 && depth == itemDepth) {
        push(text, language);
        itemDepth = 0;
        text.clear();
      } else if (current != Property::None && depth == propertyDepth) {
        if (!sawItem) push(text, {});
        current = Property::None;
        text.clear();
      }
      if (--depth == 0) closed = true;
      break;
    default:
      break;
    }
  }
  // Anything after the root element is not looked at, so trailing padding or
  // junk does not cost a packet that was whole.
  if (!closed || !sawRdf) return {};

  Fields fields;
  fields.hasXmp = true;
  fields.keywords = xmpKeywords(hierarchical, tagsList, subjects);
  fields.rating = hasRating ? ratingFrom(ratingText) : 0;
  const std::pair<QString, QString>* chosen = nullptr;
  for (const auto& entry : descriptions) {
    if (entry.first.compare(u"x-default", Qt::CaseInsensitive) == 0) {
      chosen = &entry;
      break;
    }
  }
  if (!chosen && !descriptions.empty()) chosen = &descriptions.front();
  if (chosen) fields.description = descriptionFrom(chosen->second);
  return fields;
}

Fields parseIptc(const QByteArray& records) {
  QList<QByteArray> keywords;
  QByteArray caption;
  bool hasCaption = false;
  bool utf8 = false;
  const qint64 size = records.size();
  qint64 at = 0;
  while (at + 5 <= size && quint8(records.at(at)) == 0x1C) {
    const quint8 record = quint8(records.at(at + 1));
    const quint8 dataset = quint8(records.at(at + 2));
    qint64 length = be16(records, at + 3);
    qint64 data = at + 5;
    if (length & 0x8000) { // extended: the next |length| bytes hold the length
      const qint64 lengthBytes = length & 0x7FFF;
      if (lengthBytes < 1 || lengthBytes > 4 || data + lengthBytes > size) break;
      length = 0;
      for (qint64 index = 0; index < lengthBytes; ++index) length = length << 8 | quint8(records.at(data + index));
      data += lengthBytes;
    }
    if (length > size - data) break;
    const QByteArray value = records.mid(data, length);
    if (record == 1 && dataset == 90 && value.contains(QByteArrayLiteral("\x1B%G"))) utf8 = true;
    if (record == 2 && dataset == 25 && keywords.size() < 4 * kMaximumKeywords) keywords.append(value);
    if (record == 2 && dataset == 120 && !hasCaption) {
      caption = value;
      hasCaption = true;
    }
    at = data + length;
  }
  if (!utf8) {
    utf8 = validUtf8(caption) && std::all_of(keywords.cbegin(), keywords.cend(), validUtf8);
  }
  const auto decode = [utf8](const QByteArray& bytes) {
    return utf8 ? QString::fromUtf8(bytes) : QString::fromLatin1(bytes);
  };
  Fields fields;
  KeywordList list;
  for (const QByteArray& value : std::as_const(keywords)) {
    const QString raw = decode(value).trimmed();
    if (!tooLong(raw)) list.add(TagNames::normalized(raw));
  }
  fields.keywords = list.names();
  fields.description = descriptionFrom(decode(caption));
  return fields;
}

Packets jpegPackets(const QByteArray& head) {
  BytesSource source(head);
  return jpegWalk(source);
}

Packets pngPackets(const QByteArray& head) {
  BytesSource source(head);
  return pngWalk(source);
}

Packets webpPackets(const QByteArray& head) {
  BytesSource source(head);
  return webpWalk(source);
}

Packets tiffPackets(const QByteArray& head) {
  BytesSource source(head);
  return tiffWalk(source);
}

Packets packets(const QByteArray& head) {
  BytesSource source(head);
  return sniffAndWalk(source);
}

Fields readFile(const QString& path) {
  const qsizetype slash = path.lastIndexOf(QLatin1Char('/'));
  const qsizetype dot = path.lastIndexOf(QLatin1Char('.'));
  const QString suffix = dot > slash && dot + 1 < path.size() ? path.mid(dot + 1) : QString();
  if (CaptureScanner::isVideo(suffix) || CaptureScanner::isDocument(suffix)) return {};
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) return {};
  FileSource source(file);
  const Packets found = sniffAndWalk(source);
  Fields fields = found.xmp.isEmpty() ? Fields{} : parseXmp(found.xmp);
  if (!found.iptc.isEmpty()) {
    const Fields iptc = parseIptc(found.iptc);
    if (fields.description.isEmpty()) fields.description = iptc.description;
    if (!fields.hasXmp) fields.keywords = iptc.keywords;
  }
  return fields;
}

Fields read(const QString& path, const QString& sidecar) {
  Fields side;
  if (!sidecar.isEmpty()) {
    QFile file(sidecar);
    if (file.open(QIODevice::ReadOnly) && file.size() <= kMaximumPacketBytes) {
      side = parseXmp(file.read(kMaximumPacketBytes + 1));
    }
  }
  // When the sidecar's XMP already supplies every field Omaroll reads, skip
  // opening and parsing the media file itself.
  if (side.hasXmp && side.rating != 0 && !side.description.isEmpty() && !side.keywords.isEmpty()) {
    return side;
  }
  const Fields own = readFile(path);
  Fields fields;
  fields.hasXmp = side.hasXmp || own.hasXmp;
  fields.rating = side.rating != 0 ? side.rating : own.rating;
  fields.description = !side.description.isEmpty() ? side.description : own.description;
  // The file's keywords are its XMP's, or its IPTC's when it has no XMP;
  // those count only when the sidecar has no XMP either.
  if (!side.keywords.isEmpty()) fields.keywords = side.keywords;
  else if (own.hasXmp || !side.hasXmp) fields.keywords = own.keywords;
  return fields;
}

namespace {
// "IMG_1.CR2" is "IMG_1"; only the last extension goes.
QString completeBaseName(const QString& fileName) {
  const qsizetype dot = fileName.lastIndexOf(QLatin1Char('.'));
  return dot <= 0 ? fileName : fileName.left(dot);
}
bool isXmpName(const QString& fileName) { return fileName.endsWith(u".xmp", Qt::CaseInsensitive); }
} // namespace

QString sidecarName(const QString& fileName, bool raw, bool baseNameShared,
                    const QHash<QString, QString>& sidecarsByLowerName) {
  if (fileName.isEmpty() || isXmpName(fileName)) return {};
  const QString full = sidecarsByLowerName.value(fileName.toLower() + QStringLiteral(".xmp"));
  if (!full.isEmpty()) return full;
  // Shared means another file could own it: another raw for a raw (RAW+JPEG
  // pairs give it to the raw), any other media file for anything else.
  (void)raw;
  if (baseNameShared) return {};
  const QString base = completeBaseName(fileName);
  if (base == fileName) return {};
  return sidecarsByLowerName.value(base.toLower() + QStringLiteral(".xmp"));
}

QString findSidecar(const QString& path) {
  const QFileInfo info(path);
  const QString fileName = info.fileName();
  if (fileName.isEmpty() || isXmpName(fileName)) return {};
  const QDir dir = info.absoluteDir();
  const QStringList entries = dir.entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot);
  const QString base = completeBaseName(fileName).toLower();
  const bool raw = CameraRaw::isRaw(info.suffix());
  QHash<QString, QString> sidecars;
  bool shared = false;
  for (const QString& entry : entries) {
    if (isXmpName(entry)) {
      sidecars.insert(entry.toLower(), entry);
    } else if (entry != fileName && completeBaseName(entry).toLower() == base) {
      // Another owner, as the scanner counts them: another raw for a raw;
      // for anything else any media file, and a file with no extension too,
      // which the scanner may take for media by its content.
      const QString suffix = QFileInfo(entry).suffix();
      shared = shared || (raw ? CameraRaw::isRaw(suffix)
                              : suffix.isEmpty() || CaptureScanner::isSupported(suffix));
    }
  }
  if (sidecars.isEmpty()) return {};
  const QString name = sidecarName(fileName, raw, shared, sidecars);
  return name.isEmpty() ? QString() : dir.absoluteFilePath(name);
}

namespace {

bool classicTiffMagic(const QByteArray& head) {
  if (head.size() < 8) return false;
  const QByteArray magic = head.left(4);
  return magic == QByteArrayLiteral("II*\0") || magic == QByteArrayLiteral("MM\0*");
}

void parseTiffExifFromSource(Source& source, qint64 base, ExifDetails& exif,
                             Packets* packetsOut = nullptr) {
  const QByteArray header = source.readExactly(base, 8);
  if (!classicTiffMagic(header)) return;
  const bool big = header.startsWith("MM");
  const auto u16 = [big](const QByteArray& bytes, qsizetype at) {
    return big ? qFromBigEndian<quint16>(bytes.constData() + at)
               : qFromLittleEndian<quint16>(bytes.constData() + at);
  };
  const auto u32 = [big](const QByteArray& bytes, qsizetype at) {
    return big ? qFromBigEndian<quint32>(bytes.constData() + at)
               : qFromLittleEndian<quint32>(bytes.constData() + at);
  };

  auto readIfd = [&](qint64 offset, bool allowExifPointer, quint32* exifIfdOffset) {
    if (offset < 8 || offset > source.size() - 2) return;
    const QByteArray countBytes = source.readExactly(base + offset, 2);
    if (countBytes.isEmpty()) return;
    const int count = u16(countBytes, 0);
    if (count <= 0 || count > kMaximumIfdEntries) return;
    const qint64 tableSize = qint64(count) * 12;
    if (offset + 2 > source.size() - tableSize) return;
    const QByteArray table = source.readExactly(base + offset + 2, tableSize);
    if (table.isEmpty()) return;

    const auto readAscii = [&](qsizetype at) -> QString {
      const quint16 type = u16(table, at + 2);
      const quint32 len = u32(table, at + 4);
      if (type != 2 || len == 0 || len > quint32(kMaximumExifText)) return {};
      QByteArray raw;
      if (len <= 4) {
        raw = table.mid(at + 8, qsizetype(len));
      } else {
        const qint64 valueOffset = qint64(u32(table, at + 8));
        if (valueOffset < 8 || valueOffset > source.size() - qint64(len)) return {};
        raw = source.readExactly(base + valueOffset, qint64(len));
      }
      const qsizetype nul = raw.indexOf('\0');
      if (nul >= 0) raw.truncate(nul);
      return QString::fromUtf8(raw).trimmed();
    };

    for (int i = 0; i < count; ++i) {
      const qsizetype at = qsizetype(i) * 12;
      const quint16 tag = u16(table, at);
      if (tag == 0x010F && exif.make.isEmpty()) {
        exif.make = readAscii(at);
      } else if (tag == 0x0110 && exif.model.isEmpty()) {
        exif.model = readAscii(at);
      } else if (tag == 0x9003 && exif.dateTimeOriginal.isEmpty()) {
        exif.dateTimeOriginal = readAscii(at);
      } else if (tag == 0x9004 && exif.dateTimeDigitized.isEmpty()) {
        exif.dateTimeDigitized = readAscii(at);
      } else if (tag == 0xA434 && exif.lens.isEmpty()) {
        exif.lens = readAscii(at);
      } else if (allowExifPointer && tag == 0x8769 && exifIfdOffset) {
        const quint16 type = u16(table, at + 2);
        const quint32 len = u32(table, at + 4);
        if ((type == 4 || type == 13) && len >= 1) {
          *exifIfdOffset = u32(table, at + 8);
        }
      } else if (packetsOut && (tag == 700 || tag == 33723)) {
        QByteArray& target = tag == 700 ? packetsOut->xmp : packetsOut->iptc;
        if (!target.isEmpty()) continue;
        const quint16 type = u16(table, at + 2);
        int unit = 0;
        if (type == 1 || type == 7 || (tag == 700 && type == 2)) unit = 1;
        else if (tag == 33723 && type == 4) unit = 4;
        if (unit == 0) continue;
        const quint64 length = quint64(u32(table, at + 4)) * quint64(unit);
        if (length == 0 || length > quint64(kMaximumPacketBytes)) continue;
        if (length <= 4) {
          target = table.mid(at + 8, qsizetype(length));
        } else {
          const qint64 valueOffset = qint64(u32(table, at + 8));
          if (valueOffset >= 8 && valueOffset <= source.size() - qint64(length)) {
            target = source.readExactly(base + valueOffset, qint64(length));
          }
        }
      }
    }
  };

  quint32 exifOffset = 0;
  readIfd(qint64(u32(header, 4)), true, &exifOffset);
  if (exifOffset >= 8 && exifOffset < quint64(source.size())) {
    readIfd(qint64(exifOffset), false, nullptr);
  }
}

void parseTiffExifBytes(const QByteArray& tiff, ExifDetails& exif) {
  BytesSource src(tiff);
  parseTiffExifFromSource(src, 0, exif);
}

Fields fieldsFromPackets(const Packets& found) {
  Fields fields = found.xmp.isEmpty() ? Fields{} : parseXmp(found.xmp);
  if (!found.iptc.isEmpty()) {
    const Fields iptc = parseIptc(found.iptc);
    if (fields.description.isEmpty()) fields.description = iptc.description;
    if (!fields.hasXmp) fields.keywords = iptc.keywords;
  }
  return fields;
}

ImageHeader walkImageHeader(Source& source, bool wantEmbedded) {
  ImageHeader result;
  result.head = source.read(0, 16);
  if (result.head.size() < 4) return result;

  if (result.head.startsWith(QByteArrayLiteral("\xFF\xD8\xFF"))) {
    Packets packetsFound;
    bool gotExif = false;
    bool hitLimit = true;
    qint64 at = 2;
    for (int count = 0; count < kMaximumSegments; ++count) {
      const QByteArray header = source.read(at, 4);
      if (header.size() < 2 || quint8(header.at(0)) != 0xFF) {
        hitLimit = false;
        break;
      }
      const quint8 marker = quint8(header.at(1));
      if (marker == 0xFF) {
        ++at;
        continue;
      }
      if (marker == 0xD9 || marker == 0xDA) {
        hitLimit = false;
        break;
      }
      if (marker == 0x01 || marker == 0xD8 || (marker >= 0xD0 && marker <= 0xD7)) {
        at += 2;
        continue;
      }
      if (header.size() < 4) {
        hitLimit = false;
        break;
      }
      const quint16 length = be16(header, 2);
      if (length < 2) {
        hitLimit = false;
        break;
      }
      const qint64 dataLength = length - 2;
      if (marker == 0xE1 && (!gotExif || (wantEmbedded && packetsFound.xmp.isEmpty()))) {
        const QByteArray data = source.readExactly(at + 4, dataLength);
        if (data.isEmpty() && dataLength > 0) {
          hitLimit = false;
          break;
        }
        if (!gotExif && data.startsWith(kJpegExifPrefix)) {
          gotExif = true;
          parseTiffExifBytes(data.mid(kJpegExifPrefix.size()), result.exif);
        } else if (wantEmbedded && packetsFound.xmp.isEmpty() && data.startsWith(kJpegXmpPrefix)) {
          packetsFound.xmp = data.mid(kJpegXmpPrefix.size());
        }
      } else if (wantEmbedded && marker == 0xED && packetsFound.iptc.isEmpty()) {
        const QByteArray data = source.readExactly(at + 4, dataLength);
        if (data.isEmpty() && dataLength > 0) {
          hitLimit = false;
          break;
        }
        if (data.startsWith(kPhotoshopPrefix)) {
          packetsFound.iptc = iptcResource(data.mid(kPhotoshopPrefix.size()));
        }
      }
      at += 2 + length;
      if (gotExif && !wantEmbedded) {
        hitLimit = false;
        break;
      }
    }
    if (!hitLimit || gotExif) {
      result.exif.handled = true;
    }
    if (wantEmbedded) result.embedded = fieldsFromPackets(packetsFound);
    return result;
  }

  if (result.head.size() >= 12 && result.head.startsWith("RIFF") &&
      result.head.mid(8, 4) == "WEBP") {
    Packets packetsFound;
    bool gotExif = false;
    qint64 at = 12;
    for (int count = 0; count < kMaximumSegments; ++count) {
      const QByteArray chunk = source.readExactly(at, 8);
      if (chunk.isEmpty()) break;
      const qint64 length = le32(chunk, 4);
      if (chunk.startsWith("EXIF") && !gotExif) {
        if (length > kMaximumPacketBytes) {
          return result;
        }
        gotExif = true;
        if (length > 0) {
          const QByteArray data = source.readExactly(at + 8, length);
          if (data.isEmpty()) {
            return result;
          }
          const QByteArray tiff =
              data.startsWith(kJpegExifPrefix) ? data.mid(kJpegExifPrefix.size()) : data;
          parseTiffExifBytes(tiff, result.exif);
        }
      } else if (wantEmbedded && chunk.startsWith("XMP ") && packetsFound.xmp.isEmpty()) {
        if (length > 0 && length <= kMaximumPacketBytes) {
          packetsFound.xmp = source.readExactly(at + 8, length);
        }
      }
      const qint64 step = 8 + length + (length & 1);
      if (step <= 0 || at > source.size() - step) break;
      at += step;
      if (gotExif && (!wantEmbedded || !packetsFound.xmp.isEmpty())) break;
    }
    result.exif.handled = true;
    if (wantEmbedded) result.embedded = fieldsFromPackets(packetsFound);
    return result;
  }

  if (classicTiffMagic(result.head)) {
    Packets packetsFound;
    parseTiffExifFromSource(source, 0, result.exif, wantEmbedded ? &packetsFound : nullptr);
    result.exif.handled = true;
    if (wantEmbedded) result.embedded = fieldsFromPackets(packetsFound);
    return result;
  }

  return result;
}

QString formatIsoUtcSeconds(qint64 unixSeconds) {
  // Reject unset or out-of-range container timestamps (before 1970 or past 2100).
  if (unixSeconds <= 0 || unixSeconds > 4102444800LL) return {};
  return QDateTime::fromSecsSinceEpoch(unixSeconds, QTimeZone::utc()).toString(Qt::ISODate);
}

QString readBoxTextData(const QByteArray& ilstItem) {
  // Walk children of an ilst item to find its "data" atom (type 1 = UTF-8).
  qsizetype at = 0;
  for (int i = 0; i < 16 && at + 8 <= ilstItem.size(); ++i) {
    const quint32 size = be32(ilstItem, at);
    if (size < 8 || at + qsizetype(size) > ilstItem.size()) break;
    if (ilstItem.mid(at + 4, 4) == "data" && size >= 16) {
      const quint32 dataType = be32(ilstItem, at + 8) & 0x00FFFFFFu;
      if (dataType == 1 || dataType == 0) {
        const qsizetype textLen = qMin<qsizetype>(qsizetype(size) - 16, kMaximumExifText);
        QByteArray raw = ilstItem.mid(at + 16, textLen);
        const qsizetype nul = raw.indexOf('\0');
        if (nul >= 0) raw.truncate(nul);
        return QString::fromUtf8(raw).trimmed();
      }
    }
    at += qsizetype(size);
  }
  return {};
}

void parseMp4Meta(const QByteArray& metaBytes, VideoDetails& out) {
  // A meta box may be a FullBox (4-byte version/flags header) or a plain box
  // (QuickTime). Check whether offset 4 holds a plausible child box header.
  qsizetype start = 0;
  if (metaBytes.size() >= 12) {
    const QByteArray at4Type = metaBytes.mid(8, 4);
    const QByteArray at0Type = metaBytes.mid(4, 4);
    const auto isMetaChild = [](const QByteArray& t) {
      return t == "hdlr" || t == "keys" || t == "ilst";
    };
    if (isMetaChild(at4Type)) start = 4;
    else if (isMetaChild(at0Type)) start = 0;
    else start = 4;
  }

  QStringList keys;
  QByteArray ilst;
  qsizetype at = start;
  for (int i = 0; i < kMaximumBoxes && at + 8 <= metaBytes.size(); ++i) {
    const quint32 size = be32(metaBytes, at);
    if (size < 8 || at + qsizetype(size) > metaBytes.size()) break;
    const QByteArray type = metaBytes.mid(at + 4, 4);
    if (type == "keys" && size >= 16) {
      const quint32 count = qMin<quint32>(be32(metaBytes, at + 12), 256);
      qsizetype pos = at + 16;
      const qsizetype end = at + qsizetype(size);
      for (quint32 k = 0; k < count && pos + 8 <= end; ++k) {
        const quint32 ksize = be32(metaBytes, pos);
        if (ksize < 8 || pos + qsizetype(ksize) > end) break;
        const qsizetype nameLen = qMin<qsizetype>(qsizetype(ksize) - 8, 128);
        keys.append(QString::fromLatin1(metaBytes.mid(pos + 8, nameLen)));
        pos += qsizetype(ksize);
      }
    } else if (type == "ilst") {
      ilst = metaBytes.mid(at + 8, qsizetype(size) - 8);
    }
    at += qsizetype(size);
  }

  if (ilst.isEmpty()) return;
  qsizetype pos = 0;
  for (int i = 0; i < kMaximumBoxes && pos + 8 <= ilst.size(); ++i) {
    const quint32 size = be32(ilst, pos);
    if (size < 8 || pos + qsizetype(size) > ilst.size()) break;
    const QByteArray tag = ilst.mid(pos + 4, 4);
    const QByteArray payload = ilst.mid(pos + 8, qsizetype(size) - 8);
    const quint32 keyIndex = be32(ilst, pos + 4);
    if (!keys.isEmpty() && keyIndex >= 1 && keyIndex <= quint32(keys.size())) {
      const QString& keyName = keys.at(int(keyIndex - 1));
      if (keyName == u"com.apple.quicktime.creationdate" && out.creationDate.isEmpty()) {
        out.creationDate = readBoxTextData(payload);
      } else if (keyName == u"com.apple.quicktime.make" && out.make.isEmpty()) {
        out.make = readBoxTextData(payload);
      } else if (keyName == u"com.apple.quicktime.model" && out.model.isEmpty()) {
        out.model = readBoxTextData(payload);
      }
    } else if (tag == QByteArrayLiteral("\xA9""mak") && out.make.isEmpty()) {
      out.make = readBoxTextData(payload);
    } else if (tag == QByteArrayLiteral("\xA9""mod") && out.model.isEmpty()) {
      out.model = readBoxTextData(payload);
    }
    pos += qsizetype(size);
  }
}

bool readIsoBoxHeader(Source& source, qint64 offset, qint64 end, QByteArray* typeOut,
                      qint64* payloadStart, qint64* boxEnd) {
  if (offset < 0 || offset > end - 8) return false;
  const QByteArray hdr = source.readExactly(offset, 8);
  if (hdr.isEmpty()) return false;
  quint64 size = be32(hdr, 0);
  qint64 headerLen = 8;
  if (size == 1) {
    if (offset > end - 16) return false;
    const QByteArray ext = source.readExactly(offset + 8, 8);
    if (ext.isEmpty()) return false;
    size = be64(ext, 0);
    headerLen = 16;
  } else if (size == 0) {
    size = quint64(end - offset);
  }
  if (size < quint64(headerLen) || size > quint64(end - offset)) return false;
  *typeOut = hdr.mid(4, 4);
  *payloadStart = offset + headerLen;
  *boxEnd = offset + qint64(size);
  return true;
}

QString readMp4CreationTime(Source& source, qint64 start, qint64 end) {
  // mvhd / mdhd: version(1), flags(3), creation_time (4 bytes for v0, 8 for v1)
  const qint64 len = end - start;
  if (len < 12) return {};
  const QByteArray bytes = source.readExactly(start, qMin<qint64>(len, 16));
  if (bytes.size() < 8) return {};
  const quint8 version = quint8(bytes.at(0));
  constexpr quint64 kMacEpochOffset = 2082844800ULL;
  quint64 raw = 0;
  if (version == 0 && bytes.size() >= 8) {
    raw = be32(bytes, 4);
  } else if (version == 1 && bytes.size() >= 12) {
    raw = be64(bytes, 4);
  } else {
    return {};
  }
  if (raw == 0) return {};
  const quint64 unixSec = raw >= kMacEpochOffset ? raw - kMacEpochOffset : raw;
  if (unixSec == 0 || unixSec > 4102444800ULL) return {};
  return formatIsoUtcSeconds(qint64(unixSec));
}

QString readQuickTimeUdtaText(Source& source, qint64 payload, qint64 end) {
  const qint64 len = end - payload;
  if (len < 4) return {};
  const QByteArray bytes =
      source.readExactly(payload, qMin<qint64>(len, 4 + kMaximumExifText));
  if (bytes.size() < 4) return {};
  // Some writers wrap the text in a child "data" atom; QuickTime international
  // text atoms use a 2-byte big-endian byte length, 2-byte language code, then
  // the string bytes.
  if (bytes.size() >= 16 && bytes.mid(4, 4) == "data") {
    const QString fromData = readBoxTextData(bytes);
    if (!fromData.isEmpty()) return fromData;
  }
  const quint16 textLen = be16(bytes, 0);
  const qsizetype available = bytes.size() - 4;
  const qsizetype count = qMin<qsizetype>(qsizetype(textLen), qMin<qsizetype>(available, kMaximumExifText));
  if (count <= 0) return {};
  QByteArray raw = bytes.mid(4, count);
  const qsizetype nul = raw.indexOf('\0');
  if (nul >= 0) raw.truncate(nul);
  return QString::fromUtf8(raw).trimmed();
}

VideoDetails walkMp4(Source& source) {
  VideoDetails out;
  const qint64 total = source.size();
  QByteArray firstType;
  qint64 firstPayload = 0;
  qint64 firstEnd = 0;
  if (!readIsoBoxHeader(source, 0, total, &firstType, &firstPayload, &firstEnd) ||
      firstType != "ftyp") {
    return out;
  }

  qint64 at = firstEnd;
  qint64 moovStart = -1;
  qint64 moovEnd = -1;
  for (int i = 0; i < kMaximumBoxes && at < total; ++i) {
    QByteArray type;
    qint64 payload = 0;
    qint64 next = 0;
    if (!readIsoBoxHeader(source, at, total, &type, &payload, &next)) break;
    if (type == "moov") {
      moovStart = payload;
      moovEnd = next;
      break;
    }
    at = next;
  }
  if (moovStart < 0) return out;

  QString streamCreation;
  qint64 pos = moovStart;
  int moovBoxes = 0;
  for (; moovBoxes < kMaximumBoxes && pos < moovEnd; ++moovBoxes) {
    QByteArray type;
    qint64 payload = 0;
    qint64 next = 0;
    if (!readIsoBoxHeader(source, pos, moovEnd, &type, &payload, &next)) break;
    if (type == "mvhd") {
      const QString ts = readMp4CreationTime(source, payload, next);
      if (!ts.isEmpty() && out.creationTime.isEmpty()) out.creationTime = ts;
    } else if (type == "meta") {
      const qint64 len = next - payload;
      if (len > 256 * 1024) return {};
      if (len > 0) {
        const QByteArray metaBytes = source.readExactly(payload, len);
        if (metaBytes.isEmpty()) return {};
        parseMp4Meta(metaBytes, out);
      }
    } else if (type == "udta") {
      qint64 u = payload;
      int udtaBoxes = 0;
      for (; udtaBoxes < 32 && u < next; ++udtaBoxes) {
        QByteArray utype;
        qint64 upayload = 0;
        qint64 unext = 0;
        if (!readIsoBoxHeader(source, u, next, &utype, &upayload, &unext)) break;
        if (utype == "meta") {
          const qint64 len = unext - upayload;
          if (len > 256 * 1024) return {};
          if (len > 0) {
            const QByteArray metaBytes = source.readExactly(upayload, len);
            if (metaBytes.isEmpty()) return {};
            parseMp4Meta(metaBytes, out);
          }
        } else if (utype == QByteArrayLiteral("\xA9""mak") && out.make.isEmpty()) {
          out.make = readQuickTimeUdtaText(source, upayload, unext);
        } else if (utype == QByteArrayLiteral("\xA9""mod") && out.model.isEmpty()) {
          out.model = readQuickTimeUdtaText(source, upayload, unext);
        }
        u = unext;
      }
      if (udtaBoxes == 32 && u < next) return {};
    } else if (type == "trak" && streamCreation.isEmpty()) {
      qint64 t = payload;
      for (int j = 0; j < 32 && t < next; ++j) {
        QByteArray ttype;
        qint64 tpayload = 0;
        qint64 tnext = 0;
        if (!readIsoBoxHeader(source, t, next, &ttype, &tpayload, &tnext)) break;
        if (ttype == "mdia") {
          qint64 m = tpayload;
          for (int k = 0; k < 32 && m < tnext; ++k) {
            QByteArray mtype;
            qint64 mpayload = 0;
            qint64 mnext = 0;
            if (!readIsoBoxHeader(source, m, tnext, &mtype, &mpayload, &mnext)) break;
            if (mtype == "mdhd") {
              streamCreation = readMp4CreationTime(source, mpayload, mnext);
              break;
            }
            m = mnext;
          }
          break;
        }
        t = tnext;
      }
    }
    pos = next;
  }
  if (moovBoxes == kMaximumBoxes && pos < moovEnd) return {};

  if (out.creationTime.isEmpty() && !streamCreation.isEmpty()) {
    out.creationTime = streamCreation;
  }
  out.handled = true;
  return out;
}

bool readEbmlVint(const QByteArray& bytes, qsizetype& at, quint64& value, bool keepMarker,
                  bool* unknown = nullptr) {
  if (at < 0 || at >= bytes.size()) return false;
  const auto first = static_cast<unsigned char>(bytes.at(at));
  int width = 1;
  while (width <= 8 && !(first & (0x80 >> (width - 1)))) ++width;
  if (width > 8 || at + width > bytes.size()) return false;
  const unsigned char mask = static_cast<unsigned char>(0xFF >> width);
  quint64 result = keepMarker ? first : (first & mask);
  bool allOnes = (first & mask) == mask;
  for (int i = 1; i < width; ++i) {
    const auto b = static_cast<unsigned char>(bytes.at(at + i));
    result = (result << 8) | b;
    allOnes = allOnes && b == 0xFF;
  }
  at += width;
  value = result;
  if (unknown) *unknown = !keepMarker && allOnes;
  return true;
}

bool readEbmlHeaderAt(Source& source, qint64 offset, qint64 end, quint64* idOut,
                      qint64* payloadStart, qint64* elemEnd, bool* unknownOut = nullptr) {
  if (offset < 0 || offset >= end) return false;
  const QByteArray head = source.read(offset, qMin<qint64>(16, end - offset));
  if (head.isEmpty()) return false;
  qsizetype pos = 0;
  quint64 id = 0;
  quint64 size = 0;
  bool unknown = false;
  if (!readEbmlVint(head, pos, id, true) || !readEbmlVint(head, pos, size, false, &unknown)) {
    return false;
  }
  const qint64 start = offset + pos;
  if (start > end) return false;
  const qint64 stop =
      unknown || size > quint64(end - start) ? end : start + qint64(size);
  *idOut = id;
  *payloadStart = start;
  *elemEnd = stop;
  if (unknownOut) *unknownOut = unknown;
  return true;
}

void parseMkvInfo(const QByteArray& bytes, VideoDetails& out) {
  qsizetype at = 0;
  for (int i = 0; i < kMaximumEbmlElements && at < bytes.size(); ++i) {
    quint64 id = 0;
    quint64 size = 0;
    bool unknown = false;
    if (!readEbmlVint(bytes, at, id, true) || !readEbmlVint(bytes, at, size, false, &unknown)) {
      break;
    }
    if (unknown || size > quint64(bytes.size() - at)) break;
    if (id == 0x4461 && size == 8 && out.creationTime.isEmpty()) {
      // DateUTC: signed 64-bit nanoseconds since 2001-01-01T00:00:00Z.
      const qint64 nanos = qFromBigEndian<qint64>(bytes.constData() + at);
      constexpr qint64 kMkvEpochUnixSec = 978307200LL;
      const qint64 secs = nanos / 1'000'000'000LL;
      if (secs >= -kMkvEpochUnixSec && secs <= 4102444800LL - kMkvEpochUnixSec) {
        out.creationTime = formatIsoUtcSeconds(kMkvEpochUnixSec + secs);
      }
    }
    at += qsizetype(size);
  }
}

void parseMkvSimpleTag(const QByteArray& bytes, VideoDetails& out) {
  QString name;
  QString value;
  qsizetype at = 0;
  for (int i = 0; i < 32 && at < bytes.size(); ++i) {
    quint64 id = 0;
    quint64 size = 0;
    bool unknown = false;
    if (!readEbmlVint(bytes, at, id, true) || !readEbmlVint(bytes, at, size, false, &unknown)) {
      break;
    }
    if (unknown || size > quint64(bytes.size() - at)) break;
    if (id == 0x45A3 && size <= 128) {
      name = QString::fromUtf8(bytes.constData() + at, int(size)).trimmed();
    } else if (id == 0x4487 && size <= quint64(kMaximumExifText)) {
      value = QString::fromUtf8(bytes.constData() + at, int(size)).trimmed();
    }
    at += qsizetype(size);
  }
  if (name.isEmpty() || value.isEmpty()) return;
  if (name.compare(u"creation_time", Qt::CaseInsensitive) == 0 && out.creationTime.isEmpty()) {
    out.creationTime = value;
  } else if (name.compare(u"make", Qt::CaseInsensitive) == 0 && out.make.isEmpty()) {
    out.make = value;
  } else if (name.compare(u"model", Qt::CaseInsensitive) == 0 && out.model.isEmpty()) {
    out.model = value;
  }
}

void parseMkvTags(const QByteArray& bytes, VideoDetails& out) {
  qsizetype at = 0;
  for (int i = 0; i < kMaximumEbmlElements && at < bytes.size(); ++i) {
    quint64 id = 0;
    quint64 size = 0;
    bool unknown = false;
    if (!readEbmlVint(bytes, at, id, true) || !readEbmlVint(bytes, at, size, false, &unknown)) {
      break;
    }
    if (unknown || size > quint64(bytes.size() - at)) break;
    if (id == 0x7373) { // Tag
      const QByteArray tagBytes = bytes.mid(at, qsizetype(size));
      qsizetype pos = 0;
      for (int j = 0; j < 64 && pos < tagBytes.size(); ++j) {
        quint64 tid = 0;
        quint64 tsize = 0;
        bool tunk = false;
        if (!readEbmlVint(tagBytes, pos, tid, true) ||
            !readEbmlVint(tagBytes, pos, tsize, false, &tunk)) {
          break;
        }
        if (tunk || tsize > quint64(tagBytes.size() - pos)) break;
        if (tid == 0x67C8) { // SimpleTag
          parseMkvSimpleTag(tagBytes.mid(pos, qsizetype(tsize)), out);
        }
        pos += qsizetype(tsize);
      }
    }
    at += qsizetype(size);
  }
}

void parseMkvSeekHead(const QByteArray& bytes, qint64 segmentStart, QList<qint64>& infoOffsets,
                      QList<qint64>& tagsOffsets) {
  qsizetype at = 0;
  for (int i = 0; i < 64 && at < bytes.size(); ++i) {
    quint64 id = 0;
    quint64 size = 0;
    bool unknown = false;
    if (!readEbmlVint(bytes, at, id, true) || !readEbmlVint(bytes, at, size, false, &unknown)) {
      break;
    }
    if (unknown || size > quint64(bytes.size() - at)) break;
    if (id == 0x4DBB) { // Seek
      const QByteArray entry = bytes.mid(at, qsizetype(size));
      qsizetype pos = 0;
      quint64 targetId = 0;
      qint64 relPos = -1;
      for (int j = 0; j < 8 && pos < entry.size(); ++j) {
        quint64 sid = 0;
        quint64 ssize = 0;
        bool sunk = false;
        if (!readEbmlVint(entry, pos, sid, true) ||
            !readEbmlVint(entry, pos, ssize, false, &sunk)) {
          break;
        }
        if (sunk || ssize > quint64(entry.size() - pos)) break;
        if (sid == 0x53AB && ssize >= 1 && ssize <= 4) {
          targetId = 0;
          for (quint64 b = 0; b < ssize; ++b) {
            targetId = (targetId << 8) | quint8(entry.at(pos + qsizetype(b)));
          }
        } else if (sid == 0x53AC && ssize >= 1 && ssize <= 8) {
          quint64 uval = 0;
          for (quint64 b = 0; b < ssize; ++b) {
            uval = (uval << 8) | quint8(entry.at(pos + qsizetype(b)));
          }
          if (uval <= quint64(std::numeric_limits<qint64>::max() - segmentStart)) {
            relPos = qint64(uval);
          }
        }
        pos += qsizetype(ssize);
      }
      if (relPos >= 0) {
        if (targetId == 0x1549A966) infoOffsets.append(segmentStart + relPos);
        else if (targetId == 0x1254C367) tagsOffsets.append(segmentStart + relPos);
      }
    }
    at += qsizetype(size);
  }
}

VideoDetails walkMkv(Source& source) {
  VideoDetails out;
  const qint64 total = source.size();
  quint64 ebmlId = 0;
  qint64 ebmlPayload = 0;
  qint64 ebmlEnd = 0;
  if (!readEbmlHeaderAt(source, 0, total, &ebmlId, &ebmlPayload, &ebmlEnd) ||
      ebmlId != 0x1A45DFA3) {
    return out;
  }

  quint64 segId = 0;
  qint64 segStart = 0;
  qint64 segEnd = 0;
  if (!readEbmlHeaderAt(source, ebmlEnd, total, &segId, &segStart, &segEnd) ||
      segId != 0x18538067) {
    return out;
  }

  bool sawInfo = false;
  bool sawTags = false;
  QList<qint64> seekInfoOffsets;
  QList<qint64> seekTagsOffsets;
  qint64 pos = segStart;
  for (int i = 0; i < 64 && pos < segEnd; ++i) {
    quint64 id = 0;
    qint64 payload = 0;
    qint64 next = 0;
    bool unknown = false;
    if (!readEbmlHeaderAt(source, pos, segEnd, &id, &payload, &next, &unknown)) break;
    if (id == 0x1F43B675) { // Cluster: stop linear scan and rely on SeekHead.
      break;
    }
    const qint64 len = next - payload;
    if (id == 0x114D9B74) {
      if (len > 64 * 1024) return {};
      if (len > 0) {
        const QByteArray seekBytes = source.readExactly(payload, len);
        if (seekBytes.isEmpty()) return {};
        parseMkvSeekHead(seekBytes, segStart, seekInfoOffsets, seekTagsOffsets);
      }
    } else if (id == 0x1549A966) {
      if (len > 64 * 1024) return {};
      if (len > 0) {
        const QByteArray infoBytes = source.readExactly(payload, len);
        if (infoBytes.isEmpty()) return {};
        parseMkvInfo(infoBytes, out);
        sawInfo = true;
      }
    } else if (id == 0x1254C367) {
      if (len > 256 * 1024) return {};
      if (len > 0) {
        const QByteArray tagsBytes = source.readExactly(payload, len);
        if (tagsBytes.isEmpty()) return {};
        parseMkvTags(tagsBytes, out);
        sawTags = true;
      }
    }
    if (unknown || next <= pos) break;
    pos = next;
  }

  if (!sawInfo) {
    for (qint64 offset : std::as_const(seekInfoOffsets)) {
      quint64 id = 0;
      qint64 payload = 0;
      qint64 next = 0;
      if (readEbmlHeaderAt(source, offset, segEnd, &id, &payload, &next) && id == 0x1549A966) {
        const qint64 len = next - payload;
        if (len > 64 * 1024) return {};
        if (len > 0) {
          const QByteArray infoBytes = source.readExactly(payload, len);
          if (infoBytes.isEmpty()) return {};
          parseMkvInfo(infoBytes, out);
          sawInfo = true;
          break;
        }
      }
    }
  }
  if (!sawTags) {
    for (qint64 offset : std::as_const(seekTagsOffsets)) {
      quint64 id = 0;
      qint64 payload = 0;
      qint64 next = 0;
      if (readEbmlHeaderAt(source, offset, segEnd, &id, &payload, &next) && id == 0x1254C367) {
        const qint64 len = next - payload;
        if (len > 256 * 1024) return {};
        if (len > 0) {
          const QByteArray tagsBytes = source.readExactly(payload, len);
          if (tagsBytes.isEmpty()) return {};
          parseMkvTags(tagsBytes, out);
          break;
        }
      }
    }
  }

  out.handled = sawInfo;
  return out;
}

VideoDetails walkVideoDetails(Source& source) {
  const QByteArray head = source.read(0, 12);
  if (head.size() >= 8 && head.mid(4, 4) == "ftyp") {
    return walkMp4(source);
  }
  if (head.startsWith(QByteArrayLiteral("\x1A\x45\xDF\xA3"))) {
    return walkMkv(source);
  }
  return {};
}

} // namespace

ImageHeader parseImageHeader(const QByteArray& bytes, bool wantEmbedded) {
  BytesSource source(bytes);
  return walkImageHeader(source, wantEmbedded);
}

VideoDetails parseVideoDetails(const QByteArray& bytes) {
  BytesSource source(bytes);
  return walkVideoDetails(source);
}

ImageHeader readImageHeader(const QString& path, const QString& sidecar, bool wantEmbedded) {
  ImageHeader result;
  Fields side;
  if (wantEmbedded && !sidecar.isEmpty()) {
    QFile file(sidecar);
    if (file.open(QIODevice::ReadOnly) && file.size() <= kMaximumPacketBytes) {
      side = parseXmp(file.read(kMaximumPacketBytes + 1));
    }
  }
  const bool sidecarComplete =
      side.hasXmp && side.rating != 0 && !side.description.isEmpty() && !side.keywords.isEmpty();

  const int fd =
      ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
  if (fd < 0) {
    result.embedded = side;
    return result;
  }
  const auto closeFd = qScopeGuard([fd] { ::close(fd); });
  struct stat info {};
  if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) {
    result.embedded = side;
    return result;
  }

  FdSource source(fd, static_cast<qint64>(info.st_size));
  result = walkImageHeader(source, wantEmbedded && !sidecarComplete);
  result.openedRegular = true;

  if (wantEmbedded) {
    if (sidecarComplete) {
      result.embedded = side;
    } else if (!sidecar.isEmpty()) {
      const Fields own = result.embedded;
      Fields merged;
      merged.hasXmp = side.hasXmp || own.hasXmp;
      merged.rating = side.rating != 0 ? side.rating : own.rating;
      merged.description = !side.description.isEmpty() ? side.description : own.description;
      if (!side.keywords.isEmpty()) merged.keywords = side.keywords;
      else if (own.hasXmp || !side.hasXmp) merged.keywords = own.keywords;
      result.embedded = merged;
    }
  }
  return result;
}

VideoDetails readVideoDetails(const QString& path) {
  const int fd =
      ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
  if (fd < 0) return {};
  const auto closeFd = qScopeGuard([fd] { ::close(fd); });
  struct stat info {};
  if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) return {};
  FdSource source(fd, static_cast<qint64>(info.st_size));
  return walkVideoDetails(source);
}

} // namespace EmbeddedMetadata
