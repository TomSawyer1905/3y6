#include <HalStorage.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>

#include "Epub/BookMetadataCache.h"
#include "Epub/Fb2.h"
#include "test/ScopedTempDir.h"

namespace {
class Fb2Test : public testing::Test {
 protected:
  ScopedTempDir tempDir;
  const std::string source = (tempDir.path() / "book.fb2").string();
  const std::string cachePath = (tempDir.path() / "cache").string();

  void save(const std::string& content) {
    std::ofstream out(source, std::ios::binary);
    out << content;
  }

  std::string html(int chapter) {
    std::ifstream in(cachePath + "/html/" + std::to_string(chapter) + ".html", std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
  }
};

TEST_F(Fb2Test, CachesChaptersAndNestedHeadings) {
  save(R"(<fb:FictionBook xmlns:fb="urn:fictionbook">
    <fb:description><fb:title-info><fb:author><fb:first-name>Лев</fb:first-name><fb:last-name>Толстой</fb:last-name>
    </fb:author><fb:book-title>Книга</fb:book-title><fb:lang>ru</fb:lang></fb:title-info></fb:description>
    <fb:body><fb:section><fb:title><fb:p>Первая</fb:p></fb:title><fb:p>Текст &amp; &lt; <fb:emphasis>курсив</fb:emphasis></fb:p>
    <fb:section><fb:title><fb:p>Подраздел</fb:p></fb:title><fb:p>Вложенный текст</fb:p></fb:section></fb:section>
    <fb:section><fb:title><fb:p>Вторая</fb:p></fb:title><fb:p>Конец.</fb:p></fb:section></fb:body>
    <fb:body name="notes"><fb:section><fb:p>Примечание</fb:p></fb:section></fb:body>
    <fb:body><fb:section><fb:title><fb:p>Приложение</fb:p></fb:title><fb:p>Второй текст.</fb:p></fb:section></fb:body>
    </fb:FictionBook>)");

  std::string title, author;
  ASSERT_TRUE(Fb2::readMetadata(source, title, author));
  EXPECT_EQ(title, "Книга");
  EXPECT_EQ(author, "Лев Толстой");
  EXPECT_FALSE(Fb2::hasCompleteCache(cachePath));

  BookMetadataCache cache(cachePath);
  ASSERT_TRUE(Fb2::buildCache(source, cachePath, cache));
  ASSERT_TRUE(Fb2::hasCompleteCache(cachePath));
  EXPECT_EQ(cache.getSpineCount(), 3);
  EXPECT_EQ(cache.getTocCount(), 4);
  EXPECT_EQ(cache.coreMetadata.language, "ru");
  EXPECT_EQ(cache.getTocEntry(1).title, "Подраздел");
  EXPECT_EQ(cache.getTocEntry(1).spineIndex, 0);
  EXPECT_EQ(cache.getTocEntry(1).level, 2);
  EXPECT_EQ(cache.getTocEntry(2).spineIndex, 1);
  EXPECT_NE(html(0).find("Текст &amp; &lt; <em>курсив</em>"), std::string::npos);
  EXPECT_NE(html(0).find("id=\"" + cache.getTocEntry(1).anchor + "\""), std::string::npos);
  EXPECT_NE(html(2).find("Второй текст"), std::string::npos);
  for (int chapter = 0; chapter < 3; ++chapter) EXPECT_EQ(html(chapter).find("Примечание"), std::string::npos);

  BookMetadataCache reopened(cachePath);
  ASSERT_TRUE(reopened.load());
  EXPECT_EQ(reopened.getCumulativeSize(0), html(0).size());
  EXPECT_EQ(reopened.getCumulativeSize(1), html(0).size() + html(1).size());
}

TEST_F(Fb2Test, DecodesWindows1251AndStreamsLongBody) {
  const std::string russian = "\xCF\xF0\xE8\xE2\xE5\xF2";
  save("<?xml version=\"1.0\" encoding=\"windows-1251\"?><FictionBook><description><title-info><book-title>" + russian +
       "</book-title></title-info></description><body><section><p>" + std::string(120000, 'a') + russian +
       "</p></section></body></FictionBook>");
  BookMetadataCache cache(cachePath);
  ASSERT_TRUE(Fb2::buildCache(source, cachePath, cache));
  EXPECT_EQ(cache.coreMetadata.title, "Привет");
  EXPECT_NE(html(0).find(std::string(120000, 'a') + "Привет"), std::string::npos);
}

TEST_F(Fb2Test, RejectsIncompleteSourceAndRetries) {
  save("<FictionBook><body><section><p>Incomplete");
  BookMetadataCache first(cachePath);
  EXPECT_FALSE(Fb2::buildCache(source, cachePath, first));
  EXPECT_FALSE(Fb2::hasCompleteCache(cachePath));
  EXPECT_FALSE(std::filesystem::exists(cachePath + "/html"));

  save("<FictionBook><body><section><p>Complete</p></section></body></FictionBook>");
  BookMetadataCache retry(cachePath);
  ASSERT_TRUE(Fb2::buildCache(source, cachePath, retry));
  EXPECT_EQ(retry.coreMetadata.title, "book");
  EXPECT_NE(html(0).find("Complete"), std::string::npos);
}

TEST_F(Fb2Test, DoesNotPublishCacheAfterShortWrite) {
  save("<FictionBook><body><section><p>Complete</p></section></body></FictionBook>");
  HalFileTest::failNextWrite = true;
  BookMetadataCache cache(cachePath);
  EXPECT_FALSE(Fb2::buildCache(source, cachePath, cache));
  EXPECT_FALSE(Fb2::hasCompleteCache(cachePath));
}
}  // namespace
