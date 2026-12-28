#include "module_pyenv.hpp"

#include <iostream>
#include <string>
#include <vector>

namespace {
int failures = 0;
#define CHECK(condition)                                                       \
  do {                                                                         \
    if (!(condition)) {                                                        \
      std::cerr << "check failed: " #condition " (line " << __LINE__ << ")\n"; \
      ++failures;                                                              \
    }                                                                          \
  } while (false)
}  // namespace

int main() {
  using namespace pet::pyenv;

  CHECK(normalizeDistName("TotalSegmentator") == "totalsegmentator");
  CHECK(normalizeDistName("anti_spy.x") == "anti-spy-x");
  CHECK(requirementName("numpy>=1.20") == "numpy");
  CHECK(requirementName("foo[extra]==1.0 ; python_version<'3.12'") == "foo");
  CHECK(requirementName("# comment").empty());
  CHECK(requirementName("-r other.txt").empty());
  CHECK(requirementName("git+https://x").empty());

  const auto req = parseRequirementsTxt(
      "# deps\nnumpy>=1.20\nantspyx\n-r extras.txt\nscipy\n");
  CHECK(req.size() == 3);
  CHECK(req[0] == "numpy" && req[1] == "antspyx" && req[2] == "scipy");
  const auto incs = parseRequirementIncludes("-r extras.txt\n--requirement more.txt\n");
  CHECK(incs.size() == 2);

  const auto poetry = parsePyprojectDeps(
      "[tool.poetry.dependencies]\npython = \"^3.10\"\nnibabel = \"*\"\nants = \"^0.4\"\n");
  CHECK(containsName(poetry, "nibabel"));
  CHECK(containsName(poetry, "ants"));
  CHECK(!containsName(poetry, "python"));

  const auto proj = parsePyprojectDeps(
      "[project]\nname = \"x\"\ndependencies = [\n  \"numpy>=1\",\n  'scipy',\n]\n");
  CHECK(containsName(proj, "numpy"));
  CHECK(containsName(proj, "scipy"));

  const auto reqField = parseRequiresField("numpy, scipy, TotalSegmentator, torch");
  CHECK(reqField.size() == 4);
  CHECK(containsName(reqField, "TotalSegmentator"));

  CHECK(requiresFieldFromManifest("requires = numpy, cupy\n") == "numpy, cupy");
  CHECK(parseMissingReport("MISSING antspyx\nok\nMISSING cupy\nCHECK_DONE\n").size() == 2);
  CHECK(pythonProbeOk("PYOK 3 11 C:\\\\Python\\\\python.exe\n", 0));
  CHECK(!pythonProbeOk("PYOK 2 7\n", 0));
  CHECK(!pythonProbeOk("hello", 0));
  CHECK(std::string(missingCheckCode()).find("MISSING") != std::string::npos);

  // Версия Python: спецификация, выбор интерпретатора, маркеры требований.
  CHECK(pythonVersionMatches(3, 12, ">=3.10,<3.13"));
  CHECK(!pythonVersionMatches(3, 14, ">=3.10,<3.13"));
  CHECK(pythonVersionMatches(3, 11, "==3.11.*"));
  CHECK(!pythonVersionMatches(3, 12, "==3.11.*"));
  CHECK(pythonVersionMatches(3, 12, "~=3.10"));
  CHECK(!pythonVersionMatches(3, 9, "~=3.10"));
  CHECK(pythonVersionMatches(3, 14, ""));
  CHECK(pythonVersionMatches(3, 12, "!=3.14"));
  CHECK(pythonVersionMatches(3, 12, "3.12"));
  CHECK(!pythonVersionMatches(3, 12, "3.11"));
  CHECK(!pythonVersionMatches(3, 12, ">=3.11,<3.12"));
  CHECK(pythonWheelScore(3, 12) > pythonWheelScore(3, 14));
  CHECK(pythonWheelScore(3, 11) > pythonWheelScore(3, 14));
  CHECK(pythonWheelScore(3, 14) < pythonWheelScore(3, 10));
  CHECK(pythonSpecFromManifest("[module]\npython = 3.11\n") == "3.11");
  CHECK(pythonSpecFromManifest("python = \">=3.10,<3.13\"\n") == ">=3.10,<3.13");
  CHECK(pythonSpecFromManifest("requires = numpy\n").empty());
  CHECK(requiresPythonFromPyproject("[project]\nrequires-python = \">=3.10,<3.13\"\n") ==
        ">=3.10,<3.13");
  CHECK(requirementAppliesToPython("antspyx ; python_version < \"3.12\"", 3, 11));
  CHECK(!requirementAppliesToPython("antspyx ; python_version < \"3.12\"", 3, 12));
  CHECK(requirementAppliesToPython("numpy>=1", 3, 12));
  const auto req312 = parseRequirementsTxt("numpy\nants ; python_version < \"3.12\"\n", 3, 12);
  CHECK(req312.size() == 1 && req312[0] == "numpy");
  const auto req311 = parseRequirementsTxt("numpy\nants ; python_version < \"3.12\"\n", 3, 11);
  CHECK(req311.size() == 2);

  if (failures) {
    std::cerr << failures << " checks failed\n";
    return 1;
  }
  std::cout << "module_pyenv_test: ok\n";
  return 0;
}
