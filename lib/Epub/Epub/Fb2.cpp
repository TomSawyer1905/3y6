#include "Fb2.h"

#include <Arduino.h>
#include <BufferedFile.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Utf8.h>
#include <expat.h>
#include <strings.h>

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <string_view>
#include <type_traits>

#include "BookMetadataCache.h"

namespace {
constexpr char MODULE[] = "FB2";
constexpr char CACHE_MARKER[] = "/fb2-cache-v1";
constexpr char TOC_TEMP[] = "/fb2-toc.tmp";
constexpr size_t IO_SIZE = 2048;
constexpr size_t MAX_LABEL = 384;
constexpr int MAX_DEPTH = 64;
constexpr int MAX_CHAPTERS = 2048;
constexpr uint16_t MAX_TOC_ENTRIES = 8192;

std::string chapterHref(int chapter) { return std::to_string(chapter) + ".html"; }
std::string headingAnchor(uint16_t index) { return "fb2-title-" + std::to_string(index); }

constexpr int WINDOWS_1251_HIGH[] = {
    0x402, 0x403, 0x201a, 0x453,  0x201e, 0x2026, 0x2020, 0x2021, 0x20ac, 0x2030, 0x409,  0x2039, 0x40a,  0x40c, 0x40b,
    0x40f, 0x452, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014, -1,     0x2122, 0x459,  0x203a, 0x45a, 0x45c,
    0x45b, 0x45f, 0xa0,   0x40e,  0x45e,  0x408,  0xa4,   0x490,  0xa6,   0xa7,   0x401,  0xa9,   0x404,  0xab,  0xac,
    0xad,  0xae,  0x407,  0xb0,   0xb1,   0x406,  0x456,  0x491,  0xb5,   0xb6,   0xb7,   0x451,  0x2116, 0x454, 0xbb,
    0x458, 0x405, 0x455,  0x457,  0x410,  0x411,  0x412,  0x413,  0x414,  0x415,  0x416,  0x417,  0x418,  0x419, 0x41a,
    0x41b, 0x41c, 0x41d,  0x41e,  0x41f,  0x420,  0x421,  0x422,  0x423,  0x424,  0x425,  0x426,  0x427,  0x428, 0x429,
    0x42a, 0x42b, 0x42c,  0x42d,  0x42e,  0x42f,  0x430,  0x431,  0x432,  0x433,  0x434,  0x435,  0x436,  0x437, 0x438,
    0x439, 0x43a, 0x43b,  0x43c,  0x43d,  0x43e,  0x43f,  0x440,  0x441,  0x442,  0x443,  0x444,  0x445,  0x446, 0x447,
    0x448, 0x449, 0x44a,  0x44b,  0x44c,  0x44d,  0x44e,  0x44f,
};

int XMLCALL readEncoding(void*, const XML_Char* name, XML_Encoding* encoding) {
  if (strcasecmp(name, "windows-1251") != 0 && strcasecmp(name, "cp1251") != 0) return XML_STATUS_ERROR;
  for (int i = 0; i < 128; ++i) {
    encoding->map[i] = i;
    encoding->map[128 + i] = WINDOWS_1251_HIGH[i];
  }
  encoding->data = nullptr;
  encoding->convert = nullptr;
  encoding->release = nullptr;
  return XML_STATUS_OK;
}

void appendLabel(std::string& label, std::string_view text) {
  size_t count = std::min(text.size(), MAX_LABEL - label.size());
  while (count > 0 && count < text.size() && (static_cast<unsigned char>(text[count]) & 0xC0) == 0x80) --count;
  label.append(text.substr(0, count));
}

void trimLabel(std::string& label) {
  const size_t first = label.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) {
    label.clear();
    return;
  }
  label.erase(label.find_last_not_of(" \t\r\n") + 1);
  label.erase(0, first);
}

std::string_view localName(std::string_view name) {
  const size_t separator = name.rfind(':');
  return separator == std::string_view::npos ? name : name.substr(separator + 1);
}

struct HtmlTag {
  std::string_view fb2;
  std::string_view open;
  std::string_view close;
};

constexpr HtmlTag HTML_TAGS[] = {
    {"p", "<p>", "</p>"},
    {"subtitle", "<h3>", "</h3>"},
    {"strong", "<strong>", "</strong>"},
    {"emphasis", "<em>", "</em>"},
    {"strikethrough", "<s>", "</s>"},
    {"sub", "<sub>", "</sub>"},
    {"sup", "<sup>", "</sup>"},
    {"code", "<code>", "</code>"},
    {"cite", "<blockquote>", "</blockquote>"},
    {"epigraph", "<blockquote>", "</blockquote>"},
    {"v", "<div>", "</div>"},
    {"text-author", "<p>", "</p>"},
    {"empty-line", "<br/>", ""},
};

const HtmlTag* findHtmlTag(std::string_view name) {
  for (const auto& tag : HTML_TAGS) {
    if (tag.fb2 == name) return &tag;
  }
  return nullptr;
}

class Parser {
 public:
  Parser(const std::string& htmlDir, serialization::BufferedFileWriter* toc) : chapterDir(htmlDir), tocWriter(toc) {}

  bool parse(HalFile& source);

  BookMetadataCache::BookMetadata metadata;
  int chapters = 0;
  bool hasText = false;
  uint16_t tocEntries = 0;

 private:
  void start(std::string_view name, const XML_Char** attributes);
  void end(std::string_view name);
  void characters(std::string_view text);
  void startMetadata(std::string_view name);
  void endMetadata(std::string_view name);
  void finishChapter();
  bool openChapter();
  void write(std::string_view content);
  void escape(std::string_view content);
  void fail();

  const std::string& chapterDir;
  serialization::BufferedFileWriter* const tocWriter;
  XML_Parser parser = nullptr;
  HalFile html;
  std::optional<serialization::BufferedFileWriter> htmlWriter;
  std::array<bool, MAX_DEPTH + 1> sectionAtDepth{};
  std::string author;
  std::string heading;
  std::string* field = nullptr;
  int depth = 0;
  int descriptionDepth = 0;
  int titleInfoDepth = 0;
  int authorDepth = 0;
  int fieldDepth = 0;
  int headingDepth = 0;
  int blockDepth = 0;
  uint8_t headingLevel = 0;
  bool inMainBody = false;
  bool sawBody = false;
  bool metadataDone = false;
  bool failed = false;
};

void Parser::fail() {
  failed = true;
  XML_StopParser(parser, XML_FALSE);
}

bool Parser::parse(HalFile& source) {
  std::unique_ptr<std::remove_pointer_t<XML_Parser>, decltype(&XML_ParserFree)> owner(XML_ParserCreate(nullptr),
                                                                                      XML_ParserFree);
  if (!owner) return false;
  parser = owner.get();
  XML_SetUserData(parser, this);
  XML_SetUnknownEncodingHandler(parser, readEncoding, nullptr);
  XML_SetStartDoctypeDeclHandler(parser, [](void* self, const XML_Char*, const XML_Char*, const XML_Char*, int) {
    static_cast<Parser*>(self)->fail();
  });
  XML_SetElementHandler(
      parser,
      [](void* self, const XML_Char* name, const XML_Char** attributes) {
        static_cast<Parser*>(self)->start(localName(name), attributes);
      },
      [](void* self, const XML_Char* name) { static_cast<Parser*>(self)->end(localName(name)); });
  XML_SetCharacterDataHandler(parser, [](void* self, const XML_Char* text, int length) {
    static_cast<Parser*>(self)->characters(std::string_view(text, length));
  });

  size_t bytesRead = 0;
  for (;;) {
    void* buffer = XML_GetBuffer(parser, IO_SIZE);
    if (!buffer) return false;
    const int count = source.read(buffer, IO_SIZE);
    if (count < 0) return false;
    bytesRead += count;
    const auto result = XML_ParseBuffer(parser, count, count == 0);
    if (metadataDone && !failed) return true;
    if (result != XML_STATUS_OK || failed) {
      LOG_ERR(MODULE, "Cannot parse FB2 at line %lu", static_cast<unsigned long>(XML_GetCurrentLineNumber(parser)));
      return false;
    }
    if (count == 0) return sawBody && hasText;
    // Keep Expat's retained input bounded even for an unterminated XML token.
    const auto parsedThrough = std::max<XML_Index>(0, XML_GetCurrentByteIndex(parser));
    if (bytesRead - static_cast<size_t>(parsedThrough) > 48 * 1024) return false;
    delay(1);
  }
}

void Parser::startMetadata(std::string_view name) {
  if (depth == 2 && name == "description") descriptionDepth = depth;
  if (descriptionDepth && depth == descriptionDepth + 1 && name == "title-info") titleInfoDepth = depth;
  if (!titleInfoDepth) return;
  if (depth == titleInfoDepth + 1) {
    if (name == "book-title" && metadata.title.empty()) field = &metadata.title;
    if (name == "lang" && metadata.language.empty()) field = &metadata.language;
    if (name == "author") {
      authorDepth = depth;
      author.clear();
    }
  }
  if (authorDepth && depth == authorDepth + 1 &&
      (name == "first-name" || name == "middle-name" || name == "last-name" ||
       (name == "nickname" && author.empty()))) {
    if (!author.empty()) appendLabel(author, " ");
    field = &author;
  }
  if (field && fieldDepth == 0) fieldDepth = depth;
}

void Parser::endMetadata(std::string_view name) {
  if (depth == fieldDepth) {
    trimLabel(*field);
    field = nullptr;
    fieldDepth = 0;
  }
  if (depth == authorDepth) {
    if (!author.empty()) {
      if (!metadata.author.empty()) appendLabel(metadata.author, ", ");
      appendLabel(metadata.author, author);
    }
    authorDepth = 0;
  }
  if (depth == titleInfoDepth && name == "title-info") {
    titleInfoDepth = 0;
    if (!tocWriter) {
      metadataDone = true;
      XML_StopParser(parser, XML_FALSE);
    }
  }
  if (depth == descriptionDepth) descriptionDepth = 0;
}

void Parser::start(std::string_view name, const XML_Char** attributes) {
  if (failed || metadataDone) return;
  ++depth;
  if (depth > MAX_DEPTH || (depth == 1 && name != "FictionBook")) {
    fail();
    return;
  }
  if (depth == 2 && name == "body") {
    sawBody = true;
    if (!tocWriter) {
      metadataDone = true;
      XML_StopParser(parser, XML_FALSE);
      return;
    }
    for (const auto** item = attributes; *item; item += 2) {
      if (std::string_view(item[0]) != "name") continue;
      const std::string_view bodyName(item[1]);
      if (bodyName == "notes" || bodyName == "comments") return;
    }
    inMainBody = true;
    return;
  }
  if (!inMainBody) {
    startMetadata(name);
    return;
  }

  sectionAtDepth[depth] = name == "section";
  if (name == "section" && depth == 3) finishChapter();
  if (failed) return;
  if (name == "title" && headingDepth == 0) {
    if (!openChapter()) return;
    headingDepth = depth;
    headingLevel = tocEntries < MAX_TOC_ENTRIES && (depth == 3 || sectionAtDepth[depth - 1])
                       ? static_cast<uint8_t>(std::max(1, depth - 3))
                       : 0;
    heading.clear();
    write("<h2");
    if (headingLevel) {
      write(" id=\"");
      write(headingAnchor(tocEntries));
      write("\"");
    }
    write(">");
    return;
  }
  if (headingDepth && name == "p") {
    if (!heading.empty()) {
      appendLabel(heading, " ");
      write(" ");
    }
    return;
  }
  if (const auto* tag = findHtmlTag(name); tag && openChapter()) {
    if (name == "p" || name == "v" || name == "subtitle" || name == "text-author") ++blockDepth;
    write(tag->open);
  }
}

void Parser::end(std::string_view name) {
  if (failed || metadataDone) return;
  if (!inMainBody) {
    endMetadata(name);
  } else if (depth == 2 && name == "body") {
    finishChapter();
    inMainBody = false;
  } else if (headingDepth && depth == headingDepth) {
    write("</h2>");
    trimLabel(heading);
    if (headingLevel) {
      serialization::writePod(*tocWriter, static_cast<uint16_t>(chapters - 1));
      serialization::writePod(*tocWriter, headingLevel);
      serialization::writeString(*tocWriter, heading);
      ++tocEntries;
    }
    headingDepth = 0;
  } else if (!(headingDepth && name == "p")) {
    if (const auto* tag = findHtmlTag(name); tag && htmlWriter) {
      write(tag->close);
      if (name == "p" || name == "v" || name == "subtitle" || name == "text-author") --blockDepth;
    }
  }
  --depth;
}

void Parser::characters(std::string_view text) {
  if (failed || metadataDone) return;
  if (field) appendLabel(*field, text);
  if (headingDepth) appendLabel(heading, text);
  if (headingDepth || blockDepth) {
    if (text.find_first_not_of(" \t\r\n") != std::string_view::npos) hasText = true;
    escape(text);
  }
}

bool Parser::openChapter() {
  if (htmlWriter) return true;
  if (chapters == MAX_CHAPTERS || !Storage.openFileForWrite(MODULE, chapterDir + "/" + chapterHref(chapters), html)) {
    fail();
    return false;
  }
  ++chapters;
  htmlWriter.emplace(html, IO_SIZE);
  write("<?xml version=\"1.0\" encoding=\"UTF-8\"?><html xmlns=\"http://www.w3.org/1999/xhtml\"><body>");
  return true;
}

void Parser::finishChapter() {
  if (!htmlWriter) return;
  write("</body></html>");
  const bool written = htmlWriter->flush();
  htmlWriter.reset();
  const bool closed = html.close();
  if (!written || !closed) fail();
}

void Parser::write(std::string_view content) {
  if (!content.empty()) htmlWriter->write(content.data(), content.size());
}

void Parser::escape(std::string_view content) {
  for (size_t pos = content.find_first_of("&<>"); pos != std::string_view::npos; pos = content.find_first_of("&<>")) {
    write(content.substr(0, pos));
    switch (content[pos]) {
      case '&':
        write("&amp;");
        break;
      case '<':
        write("&lt;");
        break;
      case '>':
        write("&gt;");
        break;
    }
    content.remove_prefix(pos + 1);
  }
  write(content);
}

bool convert(const std::string& path, const std::string& cachePath, BookMetadataCache& cache) {
  const std::string htmlDir = cachePath + "/html";
  if (!Storage.mkdir(htmlDir.c_str())) return false;
  const std::string tocPath = cachePath + TOC_TEMP;
  int chapters;
  uint16_t tocEntries;
  BookMetadataCache::BookMetadata metadata;
  {
    HalFile source;
    HalFile tocFile;
    if (!Storage.openFileForRead(MODULE, path, source) || !Storage.openFileForWrite(MODULE, tocPath, tocFile))
      return false;
    bool written;
    {
      serialization::BufferedFileWriter toc(tocFile, IO_SIZE);
      auto converter = makeUniqueNoThrow<Parser>(htmlDir, &toc);
      if (!converter || !converter->parse(source)) return false;
      written = toc.flush();
      chapters = converter->chapters;
      tocEntries = converter->tocEntries;
      metadata = std::move(converter->metadata);
    }
    if (!tocFile.close() || !written) return false;
  }

  if (!cache.beginWrite() || !cache.beginContentOpfPass()) return false;
  for (int chapter = 0; chapter < chapters; ++chapter) cache.createSpineEntry(chapterHref(chapter));
  if (!cache.endContentOpfPass() || !cache.beginTocPass(/*indexHrefs=*/false)) return false;
  if (tocEntries) {
    HalFile tocFile;
    if (!Storage.openFileForRead(MODULE, tocPath, tocFile)) return false;
    serialization::BufferedFileReader toc(tocFile, IO_SIZE);
    for (uint16_t entry = 0; entry < tocEntries; ++entry) {
      uint16_t chapter = 0;
      uint8_t level = 0;
      uint32_t length = 0;
      if (toc.read(&chapter, sizeof(chapter)) != sizeof(chapter) || toc.read(&level, sizeof(level)) != sizeof(level) ||
          toc.read(&length, sizeof(length)) != sizeof(length) || length > MAX_LABEL || chapter >= chapters)
        return false;
      std::string title(length, '\0');
      if (toc.read(title.data(), length) != length) return false;
      if (level && length) cache.createTocEntry(title, chapterHref(chapter), headingAnchor(entry), level, chapter);
    }
  }

  if (metadata.title.empty()) metadata.title = FsHelpers::getFileNameWithoutExtension(path);
  metadata.title = utf8ComposeNfc(metadata.title);
  metadata.author = utf8ComposeNfc(metadata.author);
  if (!cache.endTocPass() || !cache.endWrite() || !cache.buildBookBin(path, metadata, /*cachedChapters=*/true))
    return false;
  return true;
}

bool removeIfPresent(const std::string& path, bool directory = false) {
  if (!Storage.exists(path.c_str())) return true;
  return directory ? Storage.removeDir(path.c_str()) : Storage.remove(path.c_str());
}
}  // namespace

bool Fb2::readMetadata(const std::string& path, std::string& title, std::string& author) {
  HalFile source;
  if (!Storage.openFileForRead(MODULE, path, source)) return false;
  const std::string unused;
  auto parser = makeUniqueNoThrow<Parser>(unused, nullptr);
  if (!parser || !parser->parse(source)) return false;
  title = utf8ComposeNfc(parser->metadata.title);
  author = utf8ComposeNfc(parser->metadata.author);
  return true;
}

bool Fb2::hasCompleteCache(const std::string& cachePath) {
  return Storage.exists((cachePath + CACHE_MARKER).c_str()) && Storage.exists((cachePath + "/html/0.html").c_str());
}

void Fb2::invalidateCache(const std::string& cachePath) { removeIfPresent(cachePath + CACHE_MARKER); }

bool Fb2::chapterSize(const std::string& cachePath, const std::string& href, size_t* size) {
  if (!href.ends_with(".html") || href.size() <= 5 || href.find_first_not_of("0123456789") != href.size() - 5)
    return false;
  HalFile chapter;
  if (!Storage.openFileForRead(MODULE, cachePath + "/html/" + href, chapter)) return false;
  if (size) *size = chapter.size();
  return true;
}

bool Fb2::buildCache(const std::string& path, const std::string& cachePath, BookMetadataCache& cache) {
  const std::string marker = cachePath + CACHE_MARKER;
  if (!removeIfPresent(marker) || !removeIfPresent(cachePath + "/html", true) ||
      !removeIfPresent(cachePath + "/sections", true))
    return false;
  if (!Storage.exists(cachePath.c_str()) && !Storage.mkdir(cachePath.c_str())) return false;
  auto builder = makeUniqueNoThrow<BookMetadataCache>(cachePath);
  if (!builder) return false;
  const bool built = convert(path, cachePath, *builder);
  builder.reset();
  cache.cleanupTmpFiles();
  removeIfPresent(cachePath + TOC_TEMP);
  if (!built) {
    removeIfPresent(cachePath + "/html", true);
    removeIfPresent(cachePath + "/book.bin");
    return false;
  }

  if (!cache.load()) return false;
  HalFile complete;
  return Storage.openFileForWrite(MODULE, marker, complete) && complete.close();
}
