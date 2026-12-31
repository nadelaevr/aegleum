#include "update_check.hpp"

#include <cstdio>
#include <string>

namespace {

int failures = 0;

void check(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++failures;
  }
}

using aegleum::update::isNewerVersion;
using aegleum::update::parseGithubLatestReleaseJson;
using aegleum::update::parseSemVer;

void testParseSemVer() {
  auto v = parseSemVer("1.4.0");
  check(v.valid && v.major == 1 && v.minor == 4 && v.patch == 0 && v.pre.empty(), "parse 1.4.0");
  v = parseSemVer("v1.3.3");
  check(v.valid && v.major == 1 && v.minor == 3 && v.patch == 3, "parse v1.3.3");
  v = parseSemVer("V2.0");
  check(v.valid && v.major == 2 && v.minor == 0 && v.patch == 0, "parse V2.0 (missing patch)");
  v = parseSemVer(" 1.4.1 \n");
  check(v.valid && v.patch == 1, "parse with surrounding whitespace");
  v = parseSemVer("v1.5.0-rc.2+build.7");
  check(v.valid && v.minor == 5 && v.pre.size() == 2 && v.pre[0] == "rc" && v.pre[1] == "2",
        "parse pre-release and build metadata");
  check(!parseSemVer("").valid, "empty is invalid");
  check(!parseSemVer("latest").valid, "text is invalid");
  check(!parseSemVer("1..2").valid, "empty component is invalid");
  check(!parseSemVer("1.2.3.4").valid, "four components are invalid");
  check(!parseSemVer("1.2.3-").valid, "empty pre-release is invalid");
  check(!parseSemVer("1.2.x").valid, "non-numeric component is invalid");
}

void testIsNewerVersion() {
  check(isNewerVersion("1.3.3", "v1.4.0"), "1.4.0 is newer than 1.3.3");
  check(isNewerVersion("v1.3.3", "1.3.4"), "1.3.4 is newer than 1.3.3");
  check(isNewerVersion("1.9.9", "1.10.0"), "numeric compare, not lexicographic");
  check(isNewerVersion("1.4.0", "2.0.0"), "major bump is newer");
  check(!isNewerVersion("1.4.0", "v1.4.0"), "same version is not newer");
  check(!isNewerVersion("1.4.0", "1.3.9"), "older release is not newer");
  check(!isNewerVersion("1.4.0", "garbage"), "invalid latest is not newer");
  check(!isNewerVersion("", "1.4.0"), "invalid current is not newer");
  check(isNewerVersion("1.4.0-rc.1", "1.4.0"), "release is newer than its pre-release");
  check(!isNewerVersion("1.4.0", "1.4.0-rc.1"), "pre-release is not newer than the release");
  check(isNewerVersion("1.4.0-rc.1", "1.4.0-rc.2"), "rc.2 is newer than rc.1");
  check(isNewerVersion("1.4.0-alpha", "1.4.0-beta"), "beta is newer than alpha");
  check(isNewerVersion("1.4.0-rc.2", "1.4.0-rc.10"), "numeric pre-release identifiers compare numerically");
  check(!isNewerVersion("1.4.0+aaa", "1.4.0+bbb"), "build metadata is ignored");
  check(isNewerVersion("1.4.0-rc.1", "v1.4.1-beta"), "newer core with pre-release is still newer");
}

const char* kValid = R"json({
  "url": "https://api.github.com/repos/nadelaevr/aegleum/releases/1",
  "html_url": "https://github.com/nadelaevr/aegleum/releases/tag/v1.4.0",
  "assets_url": "https://api.github.com/repos/nadelaevr/aegleum/releases/1/assets",
  "tag_name": "v1.4.0",
  "draft": false,
  "prerelease": false,
  "author": {"login": "nadelaevr", "id": 1, "html_url": "https://github.com/nadelaevr"},
  "name": "Aegleum v1.4.0",
  "body": "Notes with \"quotes\", \\ backslash, \n newline and unicode \u0410\ud83d\ude00",
  "assets": [
    {"name": "aegleum-1.4.0-windows-x64.exe", "html_url": "https://example.invalid/x", "size": 123, "ratio": 1.5e-3}
  ]
})json";

void testJson() {
  auto r = parseGithubLatestReleaseJson(kValid);
  check(r.ok, "valid payload is accepted");
  check(r.tag == "v1.4.0", "tag_name extracted");
  check(r.version == "1.4.0", "version without leading v");
  check(r.htmlUrl == "https://github.com/nadelaevr/aegleum/releases/tag/v1.4.0", "html_url extracted");
  check(isNewerVersion("1.3.3", r.version), "parsed release is newer than 1.3.3");

  // Вложенный html_url автора не должен подменять html_url релиза.
  const std::string nestedFirst =
      R"({"author":{"html_url":"https://github.com/nadelaevr"},"tag_name":"v1.5.0",)"
      R"("html_url":"https:\/\/github.com\/nadelaevr\/aegleum\/releases\/tag\/v1.5.0"})";
  r = parseGithubLatestReleaseJson(nestedFirst);
  check(r.ok && r.tag == "v1.5.0" &&
            r.htmlUrl == "https://github.com/nadelaevr/aegleum/releases/tag/v1.5.0",
        "escaped slashes decoded, nested html_url ignored");

  r = parseGithubLatestReleaseJson(
      R"({"tag_name":"v9.9.9","html_url":"https://github.com/evil/aegleum/releases/tag/v9.9.9"})");
  check(!r.ok, "non-matching html_url rejected");
  r = parseGithubLatestReleaseJson(
      R"({"tag_name":"v9.9.9","html_url":"http://github.com/nadelaevr/aegleum/releases/tag/v9.9.9"})");
  check(!r.ok, "non-https html_url rejected");
  r = parseGithubLatestReleaseJson(
      R"({"tag_name":"v9.9.9","html_url":"https://github.com/nadelaevr/aegleum/releases/\"x"})");
  check(!r.ok, "html_url with a quote rejected");

  check(!parseGithubLatestReleaseJson("").ok, "empty body rejected");
  check(!parseGithubLatestReleaseJson("not json").ok, "non-JSON rejected");
  check(!parseGithubLatestReleaseJson(R"({"tag_name":"v1.4.0",)").ok, "truncated JSON rejected");
  check(!parseGithubLatestReleaseJson(
             R"({"tag_name":"v1.4.0","html_url":"https://github.com/nadelaevr/aegleum/releases/tag/v1.4.0"} trailing)")
             .ok,
        "trailing garbage rejected");
  check(!parseGithubLatestReleaseJson(R"({"message":"API rate limit exceeded"})").ok,
        "rate-limit response rejected");
  check(!parseGithubLatestReleaseJson(
             R"({"tag_name":"nightly","html_url":"https://github.com/nadelaevr/aegleum/releases/tag/nightly"})")
             .ok,
        "non-version tag rejected");
  check(!parseGithubLatestReleaseJson(R"({"tag_name": 140, "html_url": "x"})").ok,
        "non-string tag rejected");
  check(!parseGithubLatestReleaseJson(R"([{"tag_name":"v1.4.0"}])").ok, "array root rejected");
}

}  // namespace

int main() {
  testParseSemVer();
  testIsNewerVersion();
  testJson();
  if (failures == 0) std::printf("update_check_test: OK\n");
  return failures == 0 ? 0 : 1;
}
