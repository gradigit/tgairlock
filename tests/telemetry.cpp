// Diagnostic event log: JSON lines with timestamps, rotation, and refusing a
// folder others could write to.
#include "fixtures.hpp"
#include "telemetry.hpp"
#include <filesystem>
#include <fstream>
#include <vector>
namespace fs = std::filesystem;
static std::vector<std::string> lines(const std::string &path) {
  std::ifstream in(path);
  std::vector<std::string> out;
  for (std::string l; std::getline(in, l);)
    out.push_back(l);
  return out;
}
int main() {
  char dir[] = TG_TMP "/telemetry-XXXXXX";
  CHECK(mkdtemp(dir));
  std::string folder = dir;

  // Off until opened: events cost nothing and write nothing.
  CHECK(!telemetry::enabled());
  telemetry::Event("ignored").num("n", 1);

  // Refused: a folder others may write to.
  chmod(dir, 0777);
  CHECK(!telemetry::open(folder) && !telemetry::enabled());
  chmod(dir, 0750);
  CHECK(telemetry::open(folder) && telemetry::enabled());

  telemetry::Event("tool")
      .str("name", "search")
      .str("chat", "a \"quoted\"\nalias")
      .num("ms", 12)
      .flag("ok", true);
  auto got = lines(folder + "/events.jsonl");
  CHECK(got.size() == 1);
  auto &l = got[0];
  // {"t":"2026-01-01T00:00:00.000Z","ev":"tool",...}
  CHECK(l.starts_with("{\"t\":\"") && l.ends_with("}") && l.size() > 40);
  CHECK(l[10] == '-' && l[16] == 'T' && l[29] == 'Z');
  CHECK(l.find("\"ev\":\"tool\"") != std::string::npos);
  CHECK(l.find("\"chat\":\"a \\\"quoted\\\"\\u000aalias\"") != std::string::npos);
  CHECK(l.find("\"ms\":12,\"ok\":true}") != std::string::npos);
  struct stat st{};
  CHECK(!stat((folder + "/events.jsonl").c_str(), &st) &&
        (st.st_mode & 0777) == 0640);

  // Fingerprints: stable within the process, never the text itself.
  auto a = telemetry::fingerprint("secret message"),
       b = telemetry::fingerprint("secret message"),
       c = telemetry::fingerprint("other message");
  CHECK(a == b && a != c && a.size() == 16 &&
        a.find("secret") == std::string::npos);

  // Rotation at 32 MiB keeps four older files.
  std::string pad(1000, 'x');
  for (int i = 0; i < 5 * 34000; ++i)
    telemetry::Event("fill").str("pad", pad);
  CHECK(fs::exists(folder + "/events.1.jsonl") &&
        fs::exists(folder + "/events.4.jsonl") &&
        !fs::exists(folder + "/events.5.jsonl"));
  CHECK(fs::file_size(folder + "/events.jsonl") < telemetry::rotateAt);
  CHECK(fs::file_size(folder + "/events.1.jsonl") <= telemetry::rotateAt);
  for (auto &line : lines(folder + "/events.1.jsonl"))
    CHECK(line.starts_with("{\"t\":") && line.ends_with("}"));

  // Process health has real values.
  auto h = telemetry::health();
  CHECK(h.rssKb > 0 && h.threads > 0 && h.fds > 0 && h.cpuUserMs >= 0);

  fs::remove_all(folder);
  std::cout << "Telemetry: JSON lines with timestamps and escaping, 0640 "
               "files, unsafe folder refused, salted fingerprints, rotation "
               "and process health passed"
            << std::endl;
}
